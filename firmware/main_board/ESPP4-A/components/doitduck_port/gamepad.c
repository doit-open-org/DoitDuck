#include "board_port.h"
#include "osal.h"
#include "pad.h"
#include "storage.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_hidh.h"
#include "esp_private/esp_hidh_private.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/ble_hs.h"

#define PAD_FILE "gamepad.bin"

struct field {
    unsigned offset, size;
    int min, max;
};

struct layout {
    struct field axes[6], buttons[15], hat, triggers[2];
    unsigned bits;
    uint8_t map, id;
};

struct peer {
    ble_addr_t addr;
    char name[32];
};

static os_mutex_t lock = OS_MUTEX_INIT;
static struct peer paired, found;
static unsigned scan_reports;
static struct layout layout;
static struct pad_state input;
static esp_hidh_dev_t *device, *open_event;
static bool secured;
static TaskHandle_t pad_worker;
static ble_gap_event_fn *hid_gap_callback;
static bool connecting;
static TaskHandle_t hid_connect_task;
static int (*enable_ble)(void);
static bool ready, scan_done, accept, neutral, forget;
static enum { PAIR_IDLE, PAIR_REQUESTED, PAIR_OK, PAIR_FAILED } pairing;

int __real_ble_gattc_exchange_mtu(uint16_t conn_handle, ble_gatt_mtu_fn *cb, void *arg);
int __real_ble_gattc_disc_all_svcs(uint16_t conn_handle, ble_gatt_disc_svc_fn *cb, void *arg);
int __real_ble_gap_connect(uint8_t own, const ble_addr_t *peer, int32_t duration,
                           const struct ble_gap_conn_params *params, ble_gap_event_fn *cb, void *arg);

/* A controller can disconnect before NimBLE delivers the central CONNECT event.
 * HID Host needs a failed CONNECT result in order to release its waiting task. */
static int connection_event(struct ble_gap_event *event, void *arg)
{
    if (event->type == BLE_GAP_EVENT_DISCONNECT && connecting) {
        struct ble_gap_event failed = {.type = BLE_GAP_EVENT_CONNECT};
        failed.connect.status = event->disconnect.reason;
        failed.connect.conn_handle = BLE_HS_CONN_HANDLE_NONE;
        connecting = false;
        return hid_gap_callback(&failed, arg);
    }
    if (event->type == BLE_GAP_EVENT_CONNECT) {
        connecting = false;
        if (event->connect.status == 0) {
            hid_connect_task = xTaskGetCurrentTaskHandle();
            const int rc = hid_gap_callback(event, arg);
            hid_connect_task = NULL;
            return rc;
        }
    }
    return hid_gap_callback(event, arg);
}

int __wrap_ble_gap_connect(uint8_t own, const ble_addr_t *peer, int32_t duration,
                           const struct ble_gap_conn_params *params, ble_gap_event_fn *cb, void *arg)
{
    if (xTaskGetCurrentTaskHandle() != pad_worker)
        return __real_ble_gap_connect(own, peer, duration, params, cb, arg);
    hid_gap_callback = cb;
    connecting = true;
    return __real_ble_gap_connect(own, peer, duration, params, connection_event, arg);
}

/* HID Host requests MTU before starting SMP. Defer it until the link is encrypted. */
int __wrap_ble_gattc_exchange_mtu(uint16_t conn_handle, ble_gatt_mtu_fn *cb, void *arg)
{
    if (xTaskGetCurrentTaskHandle() == hid_connect_task) return 0;
    return __real_ble_gattc_exchange_mtu(conn_handle, cb, arg);
}

/* ESP HID Host starts discovery while SMP is still restoring encryption. */
int __wrap_ble_gattc_disc_all_svcs(uint16_t conn_handle, ble_gatt_disc_svc_fn *cb, void *arg)
{
    if (xTaskGetCurrentTaskHandle() == pad_worker) {
        const double deadline = os_now() + 5;
        struct ble_gap_conn_desc link;
        for (;;) {
            if (ble_gap_conn_find(conn_handle, &link)) return BLE_HS_ENOTCONN;
            if (link.sec_state.encrypted && link.sec_state.bonded) break;
            if (os_now() >= deadline) return BLE_HS_ETIMEOUT;
            os_sleep(0.02);
        }
        const int rc = __real_ble_gattc_exchange_mtu(conn_handle, NULL, NULL);
        if (rc) printf("gamepad: MTU exchange failed (%d)\n", rc);
    }
    return __real_ble_gattc_disc_all_svcs(conn_handle, cb, arg);
}

/* One HID input report with both sticks. Offsets include the protocol's padding. */
static bool parse_map(struct layout *out, const uint8_t *map, size_t len, unsigned id)
{
    unsigned page = 0, size = 0, count = 0, report = 0, usage[32], n = 0, first = 0, last = 0;
    int min = 0, max = 0;
    for (size_t i = 0; i < len;) {
        unsigned tag = map[i++];
        if (tag == 0xfe) {
            if (len - i < 2 || len - i - 2 < map[i]) return false;
            i += (size_t)map[i] + 2;
            continue;
        }
        unsigned bytes = tag & 3u;
        if (bytes == 3) bytes = 4;
        if (len - i < bytes) return false;
        uint32_t value = 0;
        for (unsigned j = 0; j < bytes; j++) value |= (uint32_t)map[i++] << (8 * j);
        const int signed_value = bytes == 1 ? (int8_t)value : bytes == 2 ? (int16_t)value : (int32_t)value;
        switch (tag & 0xfcu) {
        case 0x04: page = value; break;
        case 0x14: min = signed_value; break;
        case 0x24: max = min < 0 ? signed_value : (int)value; break;
        case 0x74: size = value; break;
        case 0x84: report = value; break;
        case 0x94: count = value; break;
        case 0x08: if (n < sizeof usage / sizeof usage[0]) usage[n++] = value; break;
        case 0x18: first = value; break;
        case 0x28: last = value; break;
        case 0xa4: case 0xb4: return false; /* Global Push/Pop layouts are unsupported. */
        case 0x80:
            if (report != id) break;
            if (size > 32 || count > 512 || out->bits + size * count > 4080) return false;
            if ((value & 7u) == 2 && size && size <= 16) {
                for (unsigned j = 0; j < count; j++) {
                    unsigned u = j < n ? usage[j] : last >= first && j <= last - first ? first + j : 0;
                    const struct field f = {out->bits + j * size, size, min, max};
                    if (page == 1 && u >= 0x30 && u <= 0x35 && min < max)
                        out->axes[u - 0x30] = f;
                    if (page == 1 && u == 0x39 && min < max) out->hat = f;
                    if (page == 2 && u == 0xc4 && min < max) out->triggers[1] = f;
                    if (page == 2 && u == 0xc5 && min < max) out->triggers[0] = f;
                    if (page == 9 && u && u <= 15) out->buttons[u - 1] = f;
                }
            }
            out->bits += size * count;
            break;
        }
        if (!(tag & 0x0cu)) n = first = last = 0;
    }
    return out->buttons[0].size && out->axes[0].size && out->axes[1].size &&
           ((out->axes[2].size && out->axes[5].size) || (out->axes[3].size && out->axes[4].size));
}

static int field_value(const uint8_t *data, struct field f)
{
    unsigned value = 0;
    for (unsigned i = 0; i < f.size; i++) {
        const unsigned bit = f.offset + i;
        value |= ((data[bit / 8] >> (bit % 8)) & 1u) << i;
    }
    if (f.min < 0 && f.size && (value & (1u << (f.size - 1)))) return (int)value - (1 << f.size);
    return (int)value;
}

static float axis(const uint8_t *data, struct field f)
{
    const float v = 2.0f * (field_value(data, f) - f.min) / (f.max - f.min) - 1.0f;
    return fmaxf(-1.0f, fminf(1.0f, v));
}

static struct pad_state decode(const uint8_t *data)
{
    const bool z = layout.axes[2].size && layout.axes[5].size;
    struct pad_state s = {
        .lx = axis(data, layout.axes[0]), .ly = -axis(data, layout.axes[1]),
        .rx = axis(data, layout.axes[z ? 2 : 3]), .ry = -axis(data, layout.axes[z ? 5 : 4]),
    };
    /* USB HID Button usages follow the Linux gamepad mapping used on V610. */
    static const uint32_t buttons[] = {
        PAD_A, PAD_B, 0, PAD_X, PAD_Y, 0, PAD_LB, PAD_RB, PAD_LT, PAD_RT, PAD_SELECT, PAD_START,
    };
    for (unsigned i = 0; i < sizeof buttons / sizeof buttons[0]; i++) {
        if (field_value(data, layout.buttons[i])) s.buttons |= buttons[i];
    }
    if (layout.hat.size) {
        static const uint32_t directions[] = {
            PAD_UP, PAD_UP | PAD_RIGHT, PAD_RIGHT, PAD_RIGHT | PAD_DOWN,
            PAD_DOWN, PAD_DOWN | PAD_LEFT, PAD_LEFT, PAD_LEFT | PAD_UP,
        };
        const int hat = field_value(data, layout.hat) - layout.hat.min;
        if (hat >= 0 && hat < 8) s.buttons |= directions[hat];
    }
    for (unsigned i = 0; i < 2; i++) {
        const struct field f = layout.triggers[i];
        if (f.size && field_value(data, f) > f.min + (f.max - f.min) / 5)
            s.buttons |= i ? PAD_RT : PAD_LT;
    }
    return s;
}

static void hid_event(void *arg, esp_event_base_t base, int32_t event, void *data)
{
    (void)arg;
    (void)base;
    const esp_hidh_event_data_t *e = data;
    if (event == ESP_HIDH_OPEN_EVENT) {
        size_t nmap = 0, nreport = 0;
        esp_hid_raw_report_map_t *maps;
        esp_hid_report_item_t *reports = NULL;
        if (esp_hidh_dev_report_maps_get(e->open.dev, &nmap, &maps) != ESP_OK ||
            esp_hidh_dev_reports_get(e->open.dev, &nreport, &reports) != ESP_OK) {
            os_lock(&lock);
            open_event = e->open.dev;
            os_unlock(&lock);
            return;
        }
        for (size_t i = 0; i < nreport; i++) {
            const esp_hid_report_item_t r = reports[i];
            if (r.report_type != ESP_HID_REPORT_TYPE_INPUT || r.map_index >= nmap ||
                (r.usage != ESP_HID_USAGE_GAMEPAD && r.usage != ESP_HID_USAGE_JOYSTICK)) continue;
            struct layout candidate = {.map = r.map_index, .id = r.report_id};
            if (!parse_map(&candidate, maps[r.map_index].data, maps[r.map_index].len, r.report_id)) continue;
            os_lock(&lock);
            if (accept) {
                device = e->open.dev;
                layout = candidate;
                input = (struct pad_state){0};
                neutral = false;
                secured = false;
                printf("gamepad: HID ready (report %u, %u bits)\n", layout.id, layout.bits);
            }
            os_unlock(&lock);
            break;
        }
        free(reports);
        os_lock(&lock);
        open_event = e->open.dev;
        os_unlock(&lock);
    } else if (event == ESP_HIDH_INPUT_EVENT) {
        os_lock(&lock);
        if (device == e->input.dev && secured && !forget && e->input.map_index == layout.map &&
            e->input.report_id == layout.id && e->input.length * 8u >= layout.bits) {
            const struct pad_state s = decode(e->input.data);
            if (!neutral && !s.buttons && fabsf(s.lx) < 0.1f && fabsf(s.ly) < 0.1f &&
                fabsf(s.rx) < 0.1f && fabsf(s.ry) < 0.1f) neutral = true;
            if (neutral) input = s;
        }
        os_unlock(&lock);
    } else if (event == ESP_HIDH_CLOSE_EVENT) {
        os_lock(&lock);
        if (device == e->close.dev) {
            device = NULL;
            secured = false;
            input = (struct pad_state){0};
            printf("gamepad: disconnected (0x%x)\n", e->close.reason);
        }
        if (open_event == e->close.dev) open_event = NULL;
        os_unlock(&lock);
    }
}

static int discovered(struct ble_gap_event *e, void *arg)
{
    const struct peer *wanted = arg;
    if (e->type == BLE_GAP_EVENT_DISC_COMPLETE) {
        os_lock(&lock);
        scan_done = true;
        os_unlock(&lock);
    }
    if (e->type != BLE_GAP_EVENT_DISC) return 0;
    scan_reports++;
    char name[sizeof found.name] = "";
    bool match;
    if (wanted->name[0]) {
        /* Resolved identity addresses have the same value but a different type. */
        const ble_addr_t *addr = &e->disc.addr;
        match = addr->type <= BLE_ADDR_RANDOM_ID && wanted->addr.type <= BLE_ADDR_RANDOM_ID &&
                (addr->type & 1) == (wanted->addr.type & 1) &&
                !memcmp(addr->val, wanted->addr.val, sizeof addr->val);
    } else {
        /* Some controllers pad legacy advertising data to 31 bytes with zeros. */
        unsigned length = 0;
        while (length < e->disc.length_data && e->disc.data[length]) {
            const unsigned field_len = e->disc.data[length] + 1u;
            if (field_len > e->disc.length_data - length) return 0;
            length += field_len;
        }
        struct ble_hs_adv_fields fields;
        if (ble_hs_adv_parse_fields(&fields, e->disc.data, length)) return 0;
        if (fields.name) snprintf(name, sizeof name, "%.*s", (int)fields.name_len, (const char *)fields.name);
        match = strcasestr(name, "Q34") || strcasestr(name, "ShanWan") ||
                strncasecmp(name, "GamepadSpace-", sizeof "GamepadSpace-" - 1) == 0;
    }
    if (match && ble_gap_disc_cancel() == 0) {
        os_lock(&lock);
        found.addr = e->disc.addr;
        snprintf(found.name, sizeof found.name, "%s", name[0] ? name : wanted->name);
        scan_done = true;
        os_unlock(&lock);
    }
    return 0;
}

static void worker(void *arg)
{
    (void)arg;
    pad_worker = xTaskGetCurrentTaskHandle();
    bool hid_started = false;
    for (;;) {
        os_lock(&lock);
        const bool requested = pairing == PAIR_REQUESTED;
        const bool remove = forget;
        esp_hidh_dev_t *old = device;
        if (remove && !old) forget = false;
        const struct peer saved = paired;
        os_unlock(&lock);

        if (remove && old) esp_hidh_dev_close(old);
        if (remove || (!requested && (old || !saved.name[0]))) {
            os_sleep(0.2);
            continue;
        }

        bool ok = requested && old;
        if (!ok && enable_ble() == 0) {
            const double deadline = os_now() + 5;
            while (!ble_hs_synced() && os_now() < deadline) os_sleep(0.05);
            if (!hid_started && ble_hs_synced()) {
                const esp_hidh_config_t cfg = {.callback = hid_event, .event_stack_size = 4096};
                hid_started = esp_hidh_init(&cfg) == ESP_OK;
                if (hid_started) {
                    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
                    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
                    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
                }
            }
            uint8_t own;
            const struct ble_gap_disc_params scan = {.filter_duplicates = 1};
            struct peer wanted = requested ? (struct peer){0} : saved;
            os_lock(&lock);
            found = (struct peer){0};
            scan_reports = 0;
            scan_done = false;
            os_unlock(&lock);
            if (hid_started && !ble_hs_id_infer_auto(0, &own) &&
                !ble_gap_disc(own, requested ? 25000 : 3000, &scan, discovered, &wanted)) {
                os_lock(&lock);
                while (!scan_done) {
                    os_unlock(&lock);
                    os_sleep(0.05);
                    os_lock(&lock);
                }
                struct peer candidate = found;
                const unsigned reports = scan_reports;
                const bool can_connect = !forget;
                accept = can_connect;
                open_event = NULL;
                os_unlock(&lock);
                if (requested) printf("gamepad: scan received %u advertising reports\n", reports);
                if (candidate.name[0] && can_connect) {
                    printf("gamepad: connecting to %s\n", candidate.name);
                    ble_addr_t addr = candidate.addr;
                    struct ble_store_key_sec key = {.peer_addr = addr};
                    struct ble_store_value_sec bond;
                    if (requested) {
                        /* An explicit pairing request may replace this controller's old bond. */
                        ble_store_util_delete_peer(&addr);
                    }
                    const int stored = ble_store_read_peer_sec(&key, &bond);
                    printf("gamepad: stored bond %s\n", !stored && bond.ltk_present ? "found" : "missing");
                    esp_hidh_dev_t *opened = esp_hidh_dev_open(addr.val, ESP_HID_TRANSPORT_BLE, addr.type);
                    ble_att_set_preferred_mtu(CONFIG_BT_NIMBLE_ATT_PREFERRED_MTU);
                    const double until = os_now() + 3;
                    struct ble_gap_conn_desc link;
                    os_lock(&lock);
                    while (opened && !forget && os_now() < until) {
                        if (open_event == opened && device != opened) break;
                        if (device == opened &&
                            (ble_gap_conn_find(opened->ble.conn_id, &link) ||
                             (link.sec_state.encrypted && link.sec_state.bonded))) break;
                        os_unlock(&lock);
                        os_sleep(0.02);
                        os_lock(&lock);
                    }
                    ok = opened && device == opened && !forget &&
                         !ble_gap_conn_find(opened->ble.conn_id, &link) &&
                         link.sec_state.encrypted && link.sec_state.bonded;
                    if (ok && requested) {
                        candidate.addr = link.peer_id_addr;
                        ok = store_put(PAD_FILE, &candidate, sizeof candidate) == 0;
                        if (ok) paired = candidate;
                    }
                    secured = ok;
                    accept = false;
                    /* IDF can post OPEN after a disconnect during discovery. In
                     * that case conn_id is -1 and there is no CLOSE event to
                     * remove the failed device from the HID host list. */
                    if (!ok && opened && open_event == opened && esp_hidh_dev_exists(opened) &&
                        opened->ble.conn_id < 0) {
                        if (device == opened) device = NULL;
                        open_event = NULL;
                        esp_hidh_dev_free_inner(opened);
                        opened = NULL;
                    }
                    os_unlock(&lock);
                    if (opened && !ok) printf("gamepad: HID connection or bond setup failed: %s\n", candidate.name);
                    if (opened && !ok) esp_hidh_dev_close(opened);
                }
            }
        }
        os_lock(&lock);
        if (requested) pairing = ok ? PAIR_OK : PAIR_FAILED;
        os_unlock(&lock);
        if (!requested) os_sleep(ok ? 1 : 3);
    }
}

void pad_start(int (*ble_start)(void))
{
    size_t length = 0;
    void *saved = store_get(PAD_FILE, &length);
    if (saved && length == sizeof paired) {
        memcpy(&paired, saved, length);
        paired.name[sizeof paired.name - 1] = '\0';
    }
    free(saved);
    enable_ble = ble_start;
    /* Starting BLE and saving the paired pad both write flash. */
    const bool started = os_thread(worker, NULL, 1, -1) == 0;
    os_lock(&lock);
    ready = started;
    os_unlock(&lock);
}

int pad_read(struct pad_state *s)
{
    os_sleep(0.02);
    os_lock(&lock);
    const bool connected = device && secured && !forget;
    if (connected) *s = input;
    os_unlock(&lock);
    return connected;
}

int pad_pair(char *name, size_t size)
{
    os_lock(&lock);
    if (!ready) {
        os_unlock(&lock);
        return -1;
    }
    pairing = PAIR_REQUESTED;
    while (pairing == PAIR_REQUESTED) {
        os_unlock(&lock);
        os_sleep(0.05);
        os_lock(&lock);
    }
    const bool ok = pairing == PAIR_OK;
    if (ok) snprintf(name, size, "%s", paired.name);
    pairing = PAIR_IDLE;
    os_unlock(&lock);
    return ok ? 0 : -1;
}

int pad_paired(char *name, size_t size)
{
    os_lock(&lock);
    snprintf(name, size, "%s", paired.name);
    const bool saved = paired.name[0];
    os_unlock(&lock);
    return saved ? 0 : -1;
}

int pad_unpair(void)
{
    os_lock(&lock);
    const ble_addr_t address = paired.addr;
    const bool saved = paired.name[0];
    const bool removed = !saved || store_remove(PAD_FILE) == 0;
    if (removed) {
        paired = (struct peer){0};
        forget = true;
    }
    os_unlock(&lock);
    if (removed && saved && ble_hs_synced()) ble_store_util_delete_peer(&address);
    return removed ? 0 : -1;
}

const char *pad_missing(void)
{
    return NULL;
}
