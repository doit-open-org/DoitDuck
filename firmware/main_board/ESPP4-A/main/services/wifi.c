/*
 * The Wi-Fi feature on the ESPP4-A (p4_wireless, components/p4_wireless).
 *
 * Pairing (wifi.ap {on: true}, the voice command "开始配网", BOOT held for a second, or no saved network at
 * boot) offers two ways to give the duck a network at once: BluFi over BLE (named DTXZ_<MAC>), and an open
 * hotspot, DoitDuck-<end of the MAC>, with the web page at http://192.168.4.1/. The radio cannot be an access
 * point and a station together (no WIFI_MODE_APSTA), so the networks around are scanned before the hotspot
 * opens (wifi.scan and BluFi give that list while it is up), and a network given while pairing closes the
 * hotspot, after the reply has left, and joins as a station. With no address within JOIN_S seconds the hotspot
 * opens again; on the network, the duck reads its address aloud and pairing ends.
 *
 * The hotspot is a captive portal: its DHCP server gives 192.168.4.1 as the DNS server and as the portal
 * (option 114), the DNS server here answers every name with 192.168.4.1 while it is up, and httpd redirects
 * requests for other names to the page (web.c, wifi_hotspot_up()), so a phone joining it opens the page.
 */
#include "api.h"
#include "board_port.h"
#include "duck.h"
#include "event.h"
#include "services.h"
#include "feature.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "driver/gpio.h"
#include "esp_blufi_api.h"
#include "esp_blufi.h"
#include "blufi_example.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "lwip/sockets.h"
#include "mbedtls/platform_util.h"
#include "nvs_flash.h"
#include "osal.h"
#include "sound.h"

#define MAX_NETWORKS 32 /* hidden networks take places too */
#define BOOT_GPIO GPIO_NUM_35
#define AP_CHANNEL 6
#define AP_CLIENTS 4
#define JOIN_S 30
#define AP_URL "http://192.168.4.1/"

static esp_netif_t *station, *softap;
static nvs_handle_t preferences;
static bool wifi_ready;
static atomic_bool provisioning, ble_connected, ble_joining, announce_ip, has_station;
static atomic_bool reconnect_after_disconnect, ap_up, join_busy, dns_running;
static atomic_int scan_request, blufi_state, join_result;
enum { SCAN_IDLE, SCAN_WEB, SCAN_BLE };
enum { BLUFI_OFF, BLUFI_STARTING, BLUFI_READY };
enum { JOIN_IDLE, JOIN_WAITING, JOIN_OK, JOIN_FAILED };
static char ble_name[sizeof "DTXZ_001122334455"];
static char ap_ssid[sizeof "DoitDuck-ABCD"];
static wifi_config_t ble_config;
static wifi_ap_record_t nearby[MAX_NETWORKS];
static uint16_t network_count;
static os_mutex_t scan_lock = OS_MUTEX_INIT;
static os_mutex_t ble_lock = OS_MUTEX_INIT;
static os_mutex_t mode_lock = OS_MUTEX_INIT; /* the radio's mode: the hotspot opening, closing, a join while pairing */

struct pending {
    wifi_config_t config;
    bool ble;
};

static void announce(void *arg)
{
    sound_say_ip(arg);
    free(arg);
}

static void log_ble_heap(const char *stage)
{
    const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    printf("BluFi: %s, internal heap %zu bytes free, largest block %zu bytes\n",
           stage, heap_caps_get_free_size(caps), heap_caps_get_largest_free_block(caps));
}

static esp_err_t start_scan(int request)
{
    int idle = SCAN_IDLE;
    if (!atomic_compare_exchange_strong(&scan_request, &idle, request))
        return idle == request ? ESP_OK : ESP_ERR_INVALID_STATE;
    const esp_err_t rc = esp_wifi_scan_start(NULL, false);
    if (rc != ESP_OK) atomic_store(&scan_request, SCAN_IDLE);
    return rc;
}

/* A network with a name to show: not hidden (empty, or "[Hidden ssid]" from p4_wireless), not only spaces. */
static bool named(const uint8_t *ssid)
{
    if (!strcmp((const char *)ssid, "[Hidden ssid]")) return false;
    for (; *ssid; ssid++) {
        if (*ssid != ' ') return true;
    }
    return false;
}

/* The records of a scan as the list to show, in place: named networks only, each name once (its strongest
 * access point), strongest first. Its length. */
static uint16_t tidy_networks(wifi_ap_record_t *list, uint16_t count)
{
    uint16_t n = 0;
    for (int i = 0; i < count; i++) {
        if (!named(list[i].ssid)) continue;
        int k = 0;
        while (k < n && strcmp((const char *)list[k].ssid, (const char *)list[i].ssid)) k++;
        if (k == n) list[n++] = list[i];
        else if (list[i].rssi > list[k].rssi) list[k] = list[i];
    }
    for (int i = 1; i < n; i++) {
        const wifi_ap_record_t record = list[i];
        int j = i;
        for (; j > 0 && list[j - 1].rssi < record.rssi; j--) list[j] = list[j - 1];
        list[j] = record;
    }
    return n;
}

/* The networks of the last scan, to the phone over BluFi. */
static void send_ble_list(void)
{
    esp_blufi_ap_record_t records[MAX_NETWORKS] = {0};
    os_lock(&scan_lock);
    const uint16_t n = network_count;
    for (int i = 0; i < n; i++) {
        memcpy(records[i].ssid, nearby[i].ssid, sizeof records[i].ssid - 1);
        records[i].rssi = nearby[i].rssi;
    }
    os_unlock(&scan_lock);
    esp_blufi_send_wifi_list(n, records);
}

/* The network saved by the last join that got an address, as the station's. */
static bool load_saved(void)
{
    wifi_config_t saved;
    size_t len = sizeof saved;
    const bool ok = nvs_get_blob(preferences, "station", &saved, &len) == ESP_OK &&
                    len == sizeof saved && esp_wifi_set_config(WIFI_IF_STA, &saved) == ESP_OK;
    mbedtls_platform_zeroize(&saved, sizeof saved);
    return ok;
}

static esp_err_t connect_requested(void)
{
    const esp_err_t rc = esp_wifi_connect();
    if (rc != ESP_OK) {
        printf("Wi-Fi: %s\n", esp_err_to_name(rc));
        atomic_store(&ble_joining, false);
        atomic_store(&announce_ip, false);
    }
    return rc;
}

static esp_err_t join_now(wifi_config_t *config, bool ble)
{
    const esp_err_t rc = esp_wifi_set_config(WIFI_IF_STA, config);
    if (rc != ESP_OK) return rc;
    atomic_store(&ble_joining, ble);
    atomic_store(&announce_ip, true);
    wifi_ap_record_t link;
    if (esp_wifi_sta_get_ap_info(&link) == ESP_OK) {
        atomic_store(&reconnect_after_disconnect, true);
        if (esp_wifi_disconnect() == ESP_OK) return ESP_OK;
        atomic_store(&reconnect_after_disconnect, false);
    }
    return connect_requested();
}

static void report_wifi(esp_blufi_sta_conn_state_t state, const esp_ip4_addr_t *ip)
{
    if (!atomic_load(&ble_connected)) return;
    wifi_ap_record_t ap;
    esp_blufi_extra_info_t info = {0};
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        memcpy(info.sta_bssid, ap.bssid, sizeof info.sta_bssid);
        info.sta_bssid_set = true;
        info.sta_ssid = ap.ssid;
        info.sta_ssid_len = strnlen((const char *)ap.ssid, sizeof ap.ssid);
    }
    esp_blufi_send_wifi_conn_report(WIFI_MODE_STA, state, 0, &info);
    if (state == ESP_BLUFI_STA_CONN_SUCCESS && ip) {
        uint8_t message[80];
        const int n = snprintf((char *)message, sizeof message,
                               "{\"code\":\"\",\"ip\":\"" IPSTR "\",\"url\":\"http://" IPSTR "\"}",
                               IP2STR(ip), IP2STR(ip));
        const esp_err_t rc = esp_blufi_send_custom_data(message, n);
        printf("BluFi: report IP " IPSTR " (%s)\n", IP2STR(ip), esp_err_to_name(rc));
    }
}

/* ---- the hotspot ---- */

bool wifi_hotspot_up(void)
{
    return atomic_load(&ap_up);
}

/* The captive portal's DNS server, while the hotspot is up: an A question from a client of the hotspot is
 * answered with 192.168.4.1, any other type with no answer. */
static void dns_serve(void)
{
    const int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    const struct sockaddr_in me = {.sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = htonl(INADDR_ANY)};
    const struct timeval wait = {.tv_sec = 1};
    if (sock < 0 || bind(sock, (const struct sockaddr *)&me, sizeof me) != 0 ||
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait) != 0) {
        printf("Wi-Fi: no DNS server for the hotspot (errno %d)\n", errno);
        if (sock >= 0) close(sock);
        os_sleep(1);
        return;
    }
    while (atomic_load(&ap_up)) {
        uint8_t d[512];
        struct sockaddr_in from;
        socklen_t from_len = sizeof from;
        const int n = recvfrom(sock, d, sizeof d - 16, 0, (struct sockaddr *)&from, &from_len);
        if (n <= 12 || (ntohl(from.sin_addr.s_addr) & 0xffffff00) != 0xc0a80400) continue; /* 192.168.4.0/24 */
        size_t end = 12;
        while (end < (size_t)n && d[end]) end += 1u + d[end];
        /* A query (not a reply), one question, the name and its type and class within the packet. */
        if (end + 5 > (size_t)n || (d[2] & 0x80) || (d[2] & 0x78) || d[4] || d[5] != 1) continue;
        const bool is_a = d[end + 1] == 0 && d[end + 2] == 1;
        static const uint8_t answer[16] = {0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 10, 0, 4, 192, 168, 4, 1};
        end += 5;
        d[2] = 0x81; /* reply, recursion desired */
        d[3] = 0x80; /* recursion available, no error */
        memset(d + 6, 0, 6);
        d[7] = is_a;
        memcpy(d + end, answer, sizeof answer);
        sendto(sock, d, end + (is_a ? sizeof answer : 0), 0, (struct sockaddr *)&from, from_len);
    }
    close(sock);
}

static void dns_thread(void *arg)
{
    (void)arg;
    do {
        dns_serve();
        atomic_store(&dns_running, false);
    } while (atomic_load(&ap_up) && !atomic_exchange(&dns_running, true)); /* the hotspot opened again meanwhile */
}

/* The hotspot of a pairing session (on a thread, or the join thread): the networks around scanned first, as
 * the radio cannot scan while it is an access point. */
static void open_hotspot(void *arg)
{
    (void)arg;
    os_lock(&mode_lock);
    if (atomic_load(&provisioning) && !atomic_load(&ap_up)) {
        if (start_scan(SCAN_WEB) == ESP_OK)
            for (int i = 0; i < 60 && atomic_load(&scan_request) != SCAN_IDLE; i++) os_sleep(0.1);
        wifi_config_t ap = {
            .ap = {.channel = AP_CHANNEL, .authmode = WIFI_AUTH_OPEN, .max_connection = AP_CLIENTS},
        };
        ap.ap.ssid_len = (uint8_t)strlen(ap_ssid);
        memcpy(ap.ap.ssid, ap_ssid, ap.ap.ssid_len);
        esp_err_t rc = esp_wifi_stop();
        atomic_store(&scan_request, SCAN_IDLE); /* a scan still running ends with the station */
        if (rc == ESP_OK) rc = esp_wifi_set_mode(WIFI_MODE_AP);
        if (rc == ESP_OK) rc = esp_wifi_set_config(WIFI_IF_AP, &ap);
        if (rc == ESP_OK) rc = esp_wifi_start();
        if (rc == ESP_OK) {
            atomic_store(&ap_up, true);
            printf("Wi-Fi: hotspot %s up, " AP_URL "\n", ap_ssid);
            event_post(EV_HOTSPOT_OPEN, ap_ssid);
            if (!atomic_exchange(&dns_running, true) && os_thread(dns_thread, NULL, 0, -1) != 0)
                atomic_store(&dns_running, false);
        } else {
            printf("Wi-Fi: the hotspot did not start (%s), BluFi only\n", esp_err_to_name(rc));
            esp_wifi_stop();
            if (esp_wifi_set_mode(WIFI_MODE_STA) == ESP_OK) esp_wifi_start();
        }
    }
    os_unlock(&mode_lock);
}

/* Back to a station, with mode_lock held: when not pairing, STA_START joins the saved network again. */
static esp_err_t leave_hotspot(void)
{
    if (!atomic_load(&ap_up)) return ESP_OK;
    esp_err_t rc = esp_wifi_stop();
    if (rc == ESP_OK) rc = esp_wifi_set_mode(WIFI_MODE_STA);
    if (rc != ESP_OK) {
        printf("Wi-Fi: leaving the hotspot: %s\n", esp_err_to_name(rc));
        return rc;
    }
    atomic_store(&ap_up, false);
    printf("Wi-Fi: hotspot %s closed\n", ap_ssid);
    event_post(EV_HOTSPOT_CLOSED, "");
    return esp_wifi_start();
}

/* Pairing ended without a network given: the hotspot closes, after the reply to a page on it has left. */
static void close_hotspot(void *arg)
{
    (void)arg;
    os_sleep(0.5);
    os_lock(&mode_lock);
    if (!atomic_load(&provisioning)) leave_hotspot();
    os_unlock(&mode_lock);
}

/* A network given while pairing (by the page or BluFi): the hotspot closes, after the reply to a page on it
 * has left (httpd has handed it to TCP only), the station joins, and with no address within JOIN_S seconds,
 * the hotspot opens again while pairing goes on, or the saved network is joined again. */
static void join_pending(void *arg)
{
    struct pending *p = arg;
    os_sleep(0.5);
    os_lock(&mode_lock);
    esp_err_t rc = leave_hotspot();
    atomic_store(&join_result, JOIN_WAITING);
    if (rc == ESP_OK) rc = join_now(&p->config, p->ble);
    os_unlock(&mode_lock);
    mbedtls_platform_zeroize(p, sizeof *p);
    free(p);
    for (int i = 0; rc == ESP_OK && i < JOIN_S * 10 && atomic_load(&join_result) == JOIN_WAITING; i++) os_sleep(0.1);
    const int result = atomic_exchange(&join_result, JOIN_IDLE);
    if (result == JOIN_OK) {
        if (atomic_exchange(&provisioning, false) && atomic_load(&blufi_state) == BLUFI_READY) esp_blufi_adv_stop();
    } else {
        printf("Wi-Fi: no address on the new network (%s)\n",
               rc != ESP_OK ? esp_err_to_name(rc) : result == JOIN_FAILED ? "disconnected" : "timed out");
        if (atomic_exchange(&ble_joining, false)) report_wifi(ESP_BLUFI_STA_CONN_FAIL, NULL);
        atomic_store(&announce_ip, false);
        if (atomic_load(&provisioning)) {
            open_hotspot(NULL);
        } else if (atomic_load(&has_station)) {
            esp_wifi_disconnect();
            if (load_saved()) esp_wifi_connect();
        }
    }
    atomic_store(&join_busy, false);
}

/* A network to join: at once on a network, through join_pending while pairing (one at a time). */
static esp_err_t join(wifi_config_t *config, bool ble)
{
    if (!atomic_load(&provisioning)) return join_now(config, ble);
    bool idle = false;
    if (!atomic_compare_exchange_strong(&join_busy, &idle, true)) return ESP_ERR_INVALID_STATE;
    struct pending *p = malloc(sizeof *p);
    if (p) *p = (struct pending){*config, ble};
    if (!p || os_thread(join_pending, p, 0, -1) != 0) {
        if (p) mbedtls_platform_zeroize(p, sizeof *p);
        free(p);
        atomic_store(&join_busy, false);
        return ESP_ERR_NO_MEM;
    }
    atomic_store(&ble_joining, ble); /* BluFi asks the state while the hotspot closes */
    return ESP_OK;
}

static void blufi_event(esp_blufi_cb_event_t event, esp_blufi_cb_param_t *param)
{
    switch (event) {
    case ESP_BLUFI_EVENT_INIT_FINISH:
        if (param->init_finish.state != ESP_BLUFI_INIT_OK) {
            log_ble_heap("profile initialization failed"); /* the hotspot still pairs */
            break;
        }
        atomic_store(&blufi_state, BLUFI_READY);
        log_ble_heap("ready");
        if (atomic_load(&provisioning)) esp_blufi_adv_start_with_name(ble_name);
        break;
    case ESP_BLUFI_EVENT_BLE_CONNECT:
        memset(&ble_config, 0, sizeof ble_config);
        if (!atomic_load(&provisioning) || blufi_security_init() != ESP_OK) {
            log_ble_heap("security initialization failed or pairing closed");
            esp_blufi_disconnect();
            break;
        }
        atomic_store(&ble_connected, true);
        log_ble_heap("phone connected");
        break;
    case ESP_BLUFI_EVENT_BLE_DISCONNECT:
        atomic_store(&ble_connected, false);
        blufi_security_deinit();
        memset(&ble_config, 0, sizeof ble_config);
        if (atomic_load(&provisioning)) esp_blufi_adv_start_with_name(ble_name);
        break;
    case ESP_BLUFI_EVENT_RECV_STA_SSID:
        if (param->sta_ssid.ssid_len <= 0 || (size_t)param->sta_ssid.ssid_len > sizeof ble_config.sta.ssid) {
            memset(ble_config.sta.ssid, 0, sizeof ble_config.sta.ssid);
            esp_blufi_send_error_info(ESP_BLUFI_DATA_FORMAT_ERROR);
            break;
        }
        memset(ble_config.sta.ssid, 0, sizeof ble_config.sta.ssid);
        memcpy(ble_config.sta.ssid, param->sta_ssid.ssid, param->sta_ssid.ssid_len);
        break;
    case ESP_BLUFI_EVENT_RECV_STA_PASSWD:
        memset(ble_config.sta.password, 0, sizeof ble_config.sta.password);
        if (param->sta_passwd.passwd_len < 0 || (size_t)param->sta_passwd.passwd_len > sizeof ble_config.sta.password) {
            esp_blufi_send_error_info(ESP_BLUFI_DATA_FORMAT_ERROR);
            break;
        }
        if (param->sta_passwd.passwd_len)
            memcpy(ble_config.sta.password, param->sta_passwd.passwd, param->sta_passwd.passwd_len);
        break;
    case ESP_BLUFI_EVENT_RECV_STA_BSSID:
        memcpy(ble_config.sta.bssid, param->sta_bssid.bssid, sizeof ble_config.sta.bssid);
        ble_config.sta.bssid_set = true;
        break;
    case ESP_BLUFI_EVENT_REQ_CONNECT_TO_AP:
        if (atomic_load(&provisioning) && atomic_load(&ble_connected) &&
            (!ble_config.sta.ssid[0] || join(&ble_config, true) != ESP_OK))
            report_wifi(ESP_BLUFI_STA_CONN_FAIL, NULL);
        break;
    case ESP_BLUFI_EVENT_REQ_DISCONNECT_FROM_AP:
        if (atomic_load(&provisioning) && !atomic_load(&ap_up)) esp_wifi_disconnect();
        break;
    case ESP_BLUFI_EVENT_GET_WIFI_STATUS: {
        esp_netif_ip_info_t ip = {0};
        wifi_ap_record_t ap;
        esp_netif_get_ip_info(station, &ip);
        esp_blufi_sta_conn_state_t state = atomic_load(&ble_joining) ? ESP_BLUFI_STA_CONNECTING : ESP_BLUFI_STA_CONN_FAIL;
        if (state != ESP_BLUFI_STA_CONNECTING && esp_wifi_sta_get_ap_info(&ap) == ESP_OK)
            state = ip.ip.addr ? ESP_BLUFI_STA_CONN_SUCCESS : ESP_BLUFI_STA_NO_IP;
        report_wifi(state, &ip.ip);
        break;
    }
    case ESP_BLUFI_EVENT_GET_WIFI_LIST:
        if (!atomic_load(&provisioning)) esp_blufi_send_error_info(ESP_BLUFI_WIFI_SCAN_FAIL);
        else if (atomic_load(&ap_up)) send_ble_list(); /* scanned before the hotspot opened */
        else if (start_scan(SCAN_BLE) != ESP_OK) esp_blufi_send_error_info(ESP_BLUFI_WIFI_SCAN_FAIL);
        break;
    case ESP_BLUFI_EVENT_RECV_SLAVE_DISCONNECT_BLE:
        esp_blufi_disconnect();
        break;
    case ESP_BLUFI_EVENT_REPORT_ERROR:
        printf("BluFi: protocol error %d\n", param->report_error.state);
        esp_blufi_send_error_info(param->report_error.state);
        break;
    default:
        break;
    }
}

static int start_ble(void)
{
    esp_err_t rc = ESP_OK;
    os_lock(&ble_lock);
    if (atomic_load(&blufi_state) == BLUFI_OFF) {
        static esp_blufi_callbacks_t callbacks = {
            .event_cb = blufi_event,
            .negotiate_data_handler = blufi_dh_negotiate_data_handler,
            .encrypt_func = blufi_aes_encrypt,
            .decrypt_func = blufi_aes_decrypt,
            .checksum_func = blufi_crc_checksum,
        };
        atomic_store(&blufi_state, BLUFI_STARTING);
        log_ble_heap("starting");
        rc = esp_blufi_host_and_cb_init(&callbacks);
        if (rc != ESP_OK) {
            printf("BluFi: %s\n", esp_err_to_name(rc));
            log_ble_heap("start failed");
            atomic_store(&blufi_state, BLUFI_OFF);
        }
    }
    os_unlock(&ble_lock);
    return rc;
}

/* Pairing: BluFi advertising and the hotspot; either one is enough. */
static esp_err_t start_pairing(void)
{
    if (atomic_exchange(&provisioning, true)) return ESP_OK;
    const int was_ready = atomic_load(&blufi_state) == BLUFI_READY;
    const esp_err_t ble = start_ble();
    if (ble == ESP_OK && was_ready) {
        if (atomic_load(&ble_connected)) esp_blufi_disconnect();
        else esp_blufi_adv_start_with_name(ble_name);
    }
    if (os_thread(open_hotspot, NULL, 0, -1) != 0) {
        printf("Wi-Fi: the hotspot did not start\n");
        if (ble != ESP_OK) {
            atomic_store(&provisioning, false);
            return ESP_ERR_NO_MEM;
        }
    }
    event_post(EV_HOTSPOT_OPENING, "");
    printf("Pairing: BluFi %s, hotspot %s\n", ble == ESP_OK ? ble_name : "unavailable", ap_ssid);
    sound_say_ap(ap_ssid); /* with the end of the name (BluFi's ends the same), so it is found among others */
    return ESP_OK;
}

static void wifi_event(void *arg, esp_event_base_t event, int32_t id, void *data)
{
    (void)arg;
    if (event == IP_EVENT) {
        const ip_event_got_ip_t *got_ip = data;
        wifi_config_t config = {0};
        if (esp_wifi_get_config(WIFI_IF_STA, &config) == ESP_OK &&
            nvs_set_blob(preferences, "station", &config, sizeof config) == ESP_OK) nvs_commit(preferences);
        mbedtls_platform_zeroize(&config, sizeof config);
        atomic_store(&has_station, true);
        const bool ble_success = atomic_exchange(&ble_joining, false);
        const esp_ip4_addr_t *ip = &got_ip->ip_info.ip;
        if (ip->addr) {
            int waiting = JOIN_WAITING;
            atomic_compare_exchange_strong(&join_result, &waiting, JOIN_OK);
            char address[16];
            snprintf(address, sizeof address, IPSTR, IP2STR(ip));
            printf("DoitDuck: http://%s/\n", address);
            if (ble_success) {
                report_wifi(ESP_BLUFI_STA_CONN_SUCCESS, ip);
                atomic_store(&provisioning, false);
                esp_blufi_adv_stop();
            }
            if (atomic_exchange(&announce_ip, false)) {
                char *copy = strdup(address);
                if (copy && os_thread(announce, copy, 0, -1) != 0) free(copy);
            }
        }
        return;
    }
    if (id == WIFI_EVENT_SCAN_DONE && atomic_load(&scan_request) != SCAN_IDLE) {
        os_lock(&scan_lock);
        uint16_t n = MAX_NETWORKS;
        const esp_err_t rc = esp_wifi_scan_get_ap_records(&n, nearby);
        const int request = atomic_exchange(&scan_request, SCAN_IDLE);
        if (rc == ESP_OK) network_count = tidy_networks(nearby, n);
        os_unlock(&scan_lock);
        if (request == SCAN_BLE && atomic_load(&ble_connected)) {
            if (rc == ESP_OK) send_ble_list();
            else esp_blufi_send_error_info(ESP_BLUFI_WIFI_SCAN_FAIL);
        }
    } else if (id == WIFI_EVENT_STA_DISCONNECTED || id == WIFI_EVENT_STA_START) {
        if (id == WIFI_EVENT_STA_DISCONNECTED && atomic_exchange(&reconnect_after_disconnect, false)) {
            const bool ble = atomic_load(&ble_joining);
            if (connect_requested() != ESP_OK && ble) report_wifi(ESP_BLUFI_STA_CONN_FAIL, NULL);
            return;
        }
        if (id == WIFI_EVENT_STA_DISCONNECTED) {
            int waiting = JOIN_WAITING;
            atomic_compare_exchange_strong(&join_result, &waiting, JOIN_FAILED);
        }
        if (id == WIFI_EVENT_STA_DISCONNECTED && atomic_load(&ble_joining)) {
            const wifi_event_sta_disconnected_t *disconnected = data;
            printf("BluFi: Wi-Fi disconnected, reason=%u\n", disconnected->reason);
            atomic_store(&ble_joining, false);
            atomic_store(&announce_ip, false);
            report_wifi(ESP_BLUFI_STA_CONN_FAIL, NULL);
        } else if (!atomic_load(&provisioning) &&
                   (atomic_load(&has_station) || atomic_load(&announce_ip))) {
            esp_wifi_connect();
        }
    }
}

static const char *status(int src, const cJSON *p, cJSON *r)
{
    (void)src;
    (void)p;
    esp_netif_ip_info_t ip = {0};
    esp_netif_get_ip_info(station, &ip);
    wifi_config_t config = {0};
    esp_wifi_get_config(WIFI_IF_STA, &config);
    char ssid[sizeof config.sta.ssid + 1] = {0}, address[16] = "";
    memcpy(ssid, config.sta.ssid, sizeof config.sta.ssid);
    mbedtls_platform_zeroize(&config, sizeof config);
    wifi_ap_record_t link;
    if (esp_wifi_sta_get_ap_info(&link) != ESP_OK) ip.ip.addr = 0;
    else cJSON_AddNumberToObject(r, "rssi", link.rssi);
    if (ip.ip.addr) snprintf(address, sizeof address, IPSTR, IP2STR(&ip.ip));
    const int pairing = atomic_load(&provisioning);
    cJSON_AddStringToObject(r, "state", ip.ip.addr ? "COMPLETED" : atomic_load(&ap_up) ? "off" : "connecting");
    cJSON_AddStringToObject(r, "ssid", ssid);
    cJSON_AddStringToObject(r, "ip", address);
    cJSON_AddBoolToObject(r, "ap", pairing);
    cJSON_AddBoolToObject(r, "ap_always", false);
    cJSON_AddStringToObject(r, "ap_ssid", pairing ? ap_ssid : "");
    cJSON_AddStringToObject(r, "ble_name", pairing ? ble_name : "");
    cJSON_AddBoolToObject(r, "ble_provisioning", true);
    return NULL;
}

static const char *connect_wifi(int src, const cJSON *p, cJSON *r)
{
    (void)src;
    (void)r;
    const char *ssid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "ssid"));
    const char *password = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "password"));
    wifi_config_t config = {0};
    if (!ssid || !*ssid || strlen(ssid) > sizeof config.sta.ssid) return "wifi_ssid";
    if (password && *password && (strlen(password) < 8 || strlen(password) >= sizeof config.sta.password)) return "wifi_password";
    memcpy(config.sta.ssid, ssid, strlen(ssid));
    if (password) memcpy(config.sta.password, password, strlen(password));
    const esp_err_t rc = join(&config, false);
    mbedtls_platform_zeroize(&config, sizeof config);
    return rc == ESP_OK ? NULL : "wifi_write";
}

/* {on}: pairing opens (BluFi and the hotspot) or closes; {always: true} opens it too (it cannot stay open
 * here: the hotspot and a network are not possible together). */
static const char *pairing(int src, const cJSON *p, cJSON *r)
{
    (void)r;
    const cJSON *o = cJSON_GetObjectItemCaseSensitive(p, "on");
    const bool on = cJSON_IsBool(o) ? cJSON_IsTrue(o) : cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(p, "always"));
    if (src != SRC_WEB && !(src == SRC_VOICE && on)) return "web_only";
    if (on) return start_pairing() == ESP_OK ? NULL : "wifi_write";
    if (atomic_exchange(&provisioning, false)) {
        if (atomic_load(&blufi_state) == BLUFI_READY) {
            esp_blufi_adv_stop();
            esp_blufi_disconnect();
        }
        if (os_thread(close_hotspot, NULL, 0, -1) != 0) printf("Wi-Fi: the hotspot stays open\n");
    }
    return NULL;
}

static const char *scan(int src, const cJSON *p, cJSON *r)
{
    (void)src;
    (void)p;
    if (!atomic_load(&provisioning)) start_scan(SCAN_WEB);
    cJSON *list = cJSON_AddArrayToObject(r, "networks");
    os_lock(&scan_lock);
    for (int i = 0; i < network_count; i++) {
        cJSON *entry = cJSON_CreateObject();
        cJSON_AddItemToArray(list, entry);
        cJSON_AddStringToObject(entry, "ssid", (const char *)nearby[i].ssid);
        cJSON_AddNumberToObject(entry, "signal", nearby[i].rssi);
        cJSON_AddBoolToObject(entry, "secure", nearby[i].authmode != WIFI_AUTH_OPEN);
    }
    os_unlock(&scan_lock);
    return NULL;
}

static int configure(const cJSON *section)
{
    (void)section;
    if (nvs_flash_init() != ESP_OK || nvs_open("doitduck_wifi", NVS_READWRITE, &preferences) != ESP_OK ||
        esp_netif_init() != ESP_OK ||
        esp_event_loop_create_default() != ESP_OK) return -1;
    station = esp_netif_create_default_wifi_sta();
    softap = esp_netif_create_default_wifi_ap(); /* 192.168.4.1 with a DHCP server, itself the DNS server */
    static char portal[] = AP_URL;
    const wifi_init_config_t wifi = WIFI_INIT_CONFIG_DEFAULT();
    if (!station || !softap ||
        esp_netif_dhcps_option(softap, ESP_NETIF_OP_SET, ESP_NETIF_CAPTIVEPORTAL_URI, portal, strlen(portal)) != ESP_OK ||
        esp_wifi_init(&wifi) != ESP_OK ||
        esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL) != ESP_OK ||
        esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL) != ESP_OK) return -1;
    return 0;
}

static void start(void)
{
    gpio_set_direction(BOOT_GPIO, GPIO_MODE_INPUT);
    gpio_set_pull_mode(BOOT_GPIO, GPIO_PULLUP_ONLY);
    uint8_t mac[6];
    if (esp_wifi_get_mac(WIFI_IF_STA, mac) != ESP_OK ||
        esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK) return;
    snprintf(ble_name, sizeof ble_name, "DTXZ_%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    snprintf(ap_ssid, sizeof ap_ssid, "DoitDuck-%02X%02X", mac[4], mac[5]);
    const bool saved_ok = load_saved();
    atomic_store(&has_station, saved_ok);
    if (esp_wifi_start() != ESP_OK) return;
    wifi_ready = true;
    pad_start(start_ble);
    if (!saved_ok) start_pairing();
}

int wifi_forget(void)
{
    atomic_store(&provisioning, true); /* Do not reconnect while the driver stops. */
    esp_err_t rc = esp_wifi_restore();
    if (rc == ESP_OK) {
        rc = nvs_erase_key(preferences, "station");
        if (rc == ESP_OK || rc == ESP_ERR_NVS_NOT_FOUND) rc = nvs_commit(preferences);
    }
    if (rc != ESP_OK) {
        atomic_store(&provisioning, false);
        printf("Wi-Fi reset: %s\n", esp_err_to_name(rc));
    }
    return rc == ESP_OK ? 0 : -1;
}

void wifi_poll(void)
{
    static unsigned held;
    if (!wifi_ready) return;
    if (gpio_get_level(BOOT_GPIO)) {
        held = 0;
        return;
    }
    os_lock(&d.lock);
    const int maintenance = d.maintenance;
    os_unlock(&d.lock);
    if (maintenance) held = 5; /* Ignore BOOT presses during OTA. */
    else if (held < 5 && ++held == 5) start_pairing();
}

static const struct api_method methods[] = {
    {"wifi.status", status, 0},
    {"wifi.connect", connect_wifi, 1},
    {"wifi.ap", pairing, 0},
    {"wifi.scan", scan, 1},
};

const struct feature wifi_feature = {
    .name = "wifi", .configure = configure, .start = start,
    .methods = methods, .nmethods = sizeof methods / sizeof methods[0],
};
