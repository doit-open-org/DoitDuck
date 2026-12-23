#include "net.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_websocket_client.h"
#include "mqtt_client.h"
#include "osal.h"

#define CONNECT_TIMEOUT 5000
#define MESSAGE_MAX (256 * 1024)

struct message {
    char *data;
    size_t size;
};

struct response {
    char *data;
    size_t used, size;
};

static const struct net_ws_handler *ws_handler;
static const struct net_mqtt_handler *mqtt_handler;
static esp_websocket_client_handle_t ws;
static esp_mqtt_client_handle_t mqtt;
static atomic_int ws_state, mqtt_state;
static os_mutex_t ws_lock = OS_MUTEX_INIT, mqtt_lock = OS_MUTEX_INIT, lifecycle = OS_MUTEX_INIT;
static atomic_int ws_senders, mqtt_senders;
static void close_ws(void);
static void close_mqtt(void);
static struct message ws_rx, mqtt_rx;
static int ws_opcode;

const char *net_unavailable(void)
{
    return NULL;
}

static esp_err_t http_event(esp_http_client_event_t *event)
{
    struct response *r = event->user_data;
    if (event->event_id == HTTP_EVENT_ON_DATA) {
        if ((size_t)event->data_len >= r->size - r->used) return ESP_FAIL;
        memcpy(r->data + r->used, event->data, event->data_len);
        r->used += event->data_len;
        r->data[r->used] = 0;
    }
    return ESP_OK;
}

int net_https_post(const char *url, const char *const *headers, const void *body, size_t len, char *resp, size_t size)
{
    if (!size) return -1;
    resp[0] = 0;
    struct response response = {.data = resp, .size = size};
    const esp_http_client_config_t cfg = {
        .url = url, .method = HTTP_METHOD_POST, .timeout_ms = CONNECT_TIMEOUT,
        .crt_bundle_attach = esp_crt_bundle_attach, .event_handler = http_event, .user_data = &response,
        .disable_auto_redirect = true,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return -1;
    esp_err_t rc = ESP_OK;
    for (int i = 0; headers && headers[i] && rc == ESP_OK; i++) {
        const char *sep = strstr(headers[i], ": ");
        char name[64];
        if (!sep || (size_t)(sep - headers[i]) >= sizeof name) {
            rc = ESP_ERR_INVALID_ARG;
            break;
        }
        snprintf(name, sizeof name, "%.*s", (int)(sep - headers[i]), headers[i]);
        rc = esp_http_client_set_header(client, name, sep + 2);
    }
    if (rc == ESP_OK) rc = esp_http_client_set_post_field(client, body, len);
    if (rc == ESP_OK) rc = esp_http_client_perform(client);
    const int status = rc == ESP_OK ? esp_http_client_get_status_code(client) : -1;
    if (rc != ESP_OK) printf("xiaozhi: HTTP %s\n", esp_err_to_name(rc));
    esp_http_client_cleanup(client);
    return status;
}

static void reset_message(struct message *msg)
{
    free(msg->data);
    *msg = (struct message){0};
}

static bool append_message(struct message *msg, const char *data, size_t len)
{
    if (len > MESSAGE_MAX - msg->size) return false;
    char *buf = realloc(msg->data, msg->size + len + 1);
    if (!buf) return false;
    if (len) memcpy(buf + msg->size, data, len);
    msg->size += len;
    buf[msg->size] = 0;
    msg->data = buf;
    return true;
}

static bool wait_connected(atomic_int *state)
{
    const double deadline = os_now() + CONNECT_TIMEOUT / 1000.0;
    while (!atomic_load(state) && os_now() < deadline) os_sleep(0.02);
    return atomic_load(state) == 1;
}

static void ws_event(void *arg, esp_event_base_t base, int32_t id, void *event)
{
    (void)arg;
    (void)base;
    const esp_websocket_event_data_t *data = event;
    if (id == WEBSOCKET_EVENT_CONNECTED) {
        atomic_store(&ws_state, 1);
    } else if (id == WEBSOCKET_EVENT_DISCONNECTED || id == WEBSOCKET_EVENT_FINISH || id == WEBSOCKET_EVENT_CLOSED) {
        if (atomic_exchange(&ws_state, -1) == 1) ws_handler->closed();
    } else if (id == WEBSOCKET_EVENT_DATA && data->op_code <= 2) {
        if (data->op_code && !data->payload_offset) {
            reset_message(&ws_rx);
            ws_opcode = data->op_code;
        }
        if (!ws_opcode) return;
        if (!append_message(&ws_rx, data->data_ptr, data->data_len)) {
            reset_message(&ws_rx);
            ws_opcode = 0;
        } else if (data->fin && data->payload_offset + data->data_len == data->payload_len) {
            if (ws_opcode == 1) ws_handler->text(ws_rx.data);
            else ws_handler->binary((const uint8_t *)ws_rx.data, ws_rx.size);
            reset_message(&ws_rx);
            ws_opcode = 0;
        }
    }
}

int net_ws_connect(const char *url, const char *const *headers, const struct net_ws_handler *handler)
{
    char extra[512];
    size_t used = 0;
    extra[0] = 0;
    for (int i = 0; headers && headers[i]; i++) {
        const int n = snprintf(extra + used, sizeof extra - used, "%s\r\n", headers[i]);
        if (n < 0 || (size_t)n >= sizeof extra - used) return -1;
        used += n;
    }
    os_lock(&lifecycle);
    close_ws();
    os_lock(&ws_lock);
    ws_handler = handler;
    atomic_store(&ws_state, 0);
    const esp_websocket_client_config_t cfg = {
        .uri = url, .headers = extra, .crt_bundle_attach = esp_crt_bundle_attach,
        .disable_auto_reconnect = true, .network_timeout_ms = CONNECT_TIMEOUT, .task_stack = 16384,
    };
    ws = esp_websocket_client_init(&cfg);
    const bool ok = ws && esp_websocket_register_events(ws, WEBSOCKET_EVENT_ANY, ws_event, NULL) == ESP_OK &&
                    esp_websocket_client_start(ws) == ESP_OK && wait_connected(&ws_state);
    os_unlock(&ws_lock);
    if (!ok) close_ws();
    os_unlock(&lifecycle);
    return ok ? 0 : -1;
}

int net_ws_send_text(const char *text)
{
    const int len = strlen(text);
    os_lock(&ws_lock);
    esp_websocket_client_handle_t client = atomic_load(&ws_state) == 1 ? ws : NULL;
    if (client) atomic_fetch_add(&ws_senders, 1);
    os_unlock(&ws_lock);
    if (!client) return -1;
    const int sent = esp_websocket_client_send_text(client, text, len, pdMS_TO_TICKS(500));
    atomic_fetch_sub(&ws_senders, 1);
    return sent == len ? 0 : -1;
}

int net_ws_send_binary(const uint8_t *data, size_t len)
{
    os_lock(&ws_lock);
    esp_websocket_client_handle_t client = atomic_load(&ws_state) == 1 ? ws : NULL;
    if (client) atomic_fetch_add(&ws_senders, 1);
    os_unlock(&ws_lock);
    if (!client) return -1;
    const int sent = esp_websocket_client_send_bin(client, (const char *)data, len, pdMS_TO_TICKS(500));
    atomic_fetch_sub(&ws_senders, 1);
    return sent >= 0 && (size_t)sent == len ? 0 : -1;
}

static void close_ws(void)
{
    os_lock(&ws_lock);
    esp_websocket_client_handle_t client = ws;
    ws = NULL;
    os_unlock(&ws_lock);
    if (!client) return;
    while (atomic_load(&ws_senders)) os_sleep(0.01);
    esp_websocket_client_destroy(client);
    reset_message(&ws_rx);
    ws_opcode = 0;
    if (atomic_exchange(&ws_state, -1) == 1) ws_handler->closed();
}

static void mqtt_event(void *arg, esp_event_base_t base, int32_t id, void *event)
{
    (void)base;
    const esp_mqtt_event_handle_t data = event;
    const char *topic = arg;
    if (id == MQTT_EVENT_CONNECTED) {
        if (*topic && esp_mqtt_client_subscribe_single(data->client, topic, 0) < 0) {
            atomic_store(&mqtt_state, -1);
        } else {
            atomic_store(&mqtt_state, 1);
        }
    } else if (id == MQTT_EVENT_DISCONNECTED || id == MQTT_EVENT_ERROR) {
        if (atomic_exchange(&mqtt_state, -1) == 1) mqtt_handler->closed();
    } else if (id == MQTT_EVENT_DATA) {
        if (!data->current_data_offset) reset_message(&mqtt_rx);
        if (mqtt_rx.size != (size_t)data->current_data_offset) return;
        if (!append_message(&mqtt_rx, data->data, data->data_len)) {
            reset_message(&mqtt_rx);
        } else if (mqtt_rx.size == (size_t)data->total_data_len) {
            mqtt_handler->message(mqtt_rx.data);
            reset_message(&mqtt_rx);
        }
    }
}

int net_mqtt_connect(const char *host, const char *port, const char *client_id, const char *username,
                     const char *password, int keepalive, const char *subscribe, const struct net_mqtt_handler *handler)
{
    os_lock(&lifecycle);
    close_mqtt();
    os_lock(&mqtt_lock);
    static char topic[128];
    snprintf(topic, sizeof topic, "%s", subscribe);
    mqtt_handler = handler;
    atomic_store(&mqtt_state, 0);
    const bool tls = !strcmp(port, "8883");
    const esp_mqtt_client_config_t cfg = {
        .broker.address = {.hostname = host, .port = atoi(port), .transport = tls ? MQTT_TRANSPORT_OVER_SSL : MQTT_TRANSPORT_OVER_TCP},
        .broker.verification.crt_bundle_attach = tls ? esp_crt_bundle_attach : NULL,
        .credentials = {.client_id = client_id, .username = username, .authentication.password = password},
        .session.keepalive = keepalive, .network = {.disable_auto_reconnect = true, .timeout_ms = CONNECT_TIMEOUT},
        .task.stack_size = 16384,
    };
    mqtt = esp_mqtt_client_init(&cfg);
    const bool ok = mqtt && esp_mqtt_client_register_event(mqtt, MQTT_EVENT_ANY, mqtt_event, topic) == ESP_OK &&
                    esp_mqtt_client_start(mqtt) == ESP_OK && wait_connected(&mqtt_state);
    os_unlock(&mqtt_lock);
    if (!ok) close_mqtt();
    os_unlock(&lifecycle);
    return ok ? 0 : -1;
}

int net_mqtt_publish(const char *topic, const char *text)
{
    os_lock(&mqtt_lock);
    esp_mqtt_client_handle_t client = atomic_load(&mqtt_state) == 1 ? mqtt : NULL;
    if (client) atomic_fetch_add(&mqtt_senders, 1);
    os_unlock(&mqtt_lock);
    if (!client) return -1;
    const int sent = esp_mqtt_client_publish(client, topic, text, 0, 0, 0);
    atomic_fetch_sub(&mqtt_senders, 1);
    return sent >= 0 ? 0 : -1;
}

static void close_mqtt(void)
{
    os_lock(&mqtt_lock);
    esp_mqtt_client_handle_t client = mqtt;
    mqtt = NULL;
    os_unlock(&mqtt_lock);
    if (!client) return;
    while (atomic_load(&mqtt_senders)) os_sleep(0.01);
    esp_mqtt_client_destroy(client);
    reset_message(&mqtt_rx);
    if (atomic_exchange(&mqtt_state, -1) == 1) mqtt_handler->closed();
}

void net_ws_close(void)
{
    os_lock(&lifecycle);
    close_ws();
    os_unlock(&lifecycle);
}

void net_mqtt_close(void)
{
    os_lock(&lifecycle);
    close_mqtt();
    os_unlock(&lifecycle);
}
