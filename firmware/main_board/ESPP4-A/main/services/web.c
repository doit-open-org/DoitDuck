/*
 * The web page: the files in web/ (embedded), POST /api/<method>, a WebSocket at /ws for JSON-RPC and the
 * status pushed every 100 ms, and a WebSocket at /video carrying the camera's frames as JPEG, one binary
 * message each: video_task encodes while send_task sends the newest frame to every viewer (frames made while
 * one is sent are dropped, so nothing piles up on a slow link).
 */
#include "api.h"
#include "camera.h"
#include "osal.h"
#include "services.h"
#include "board_port.h"
#include "duck.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "lwip/sockets.h"

#define MAX_UPLOAD (2 * 1024 * 1024)
#define MAX_VIEWERS 3
#define VIDEO_MAX (256 * 1024)

static httpd_handle_t server;
static atomic_bool status_pending;
static const char control_client, video_client;

static int viewers[MAX_VIEWERS];
static int nviewers;
static os_mutex_t viewers_lock = OS_MUTEX_INIT; /* held while a frame is sent, so a viewer's socket closes after */

static char *dispatch(const char *method, const cJSON *params, const cJSON *id)
{
    const char *error = "unknown_method";
    cJSON *result = method ? api_call(SRC_WEB, method, params, &error) : NULL;
    cJSON *reply = cJSON_CreateObject();
    if (id) cJSON_AddItemToObject(reply, "id", cJSON_Duplicate(id, 1));
    if (result) cJSON_AddItemToObject(reply, "result", result);
    else {
        cJSON *failure = cJSON_AddObjectToObject(reply, "error");
        cJSON_AddStringToObject(failure, "code", error);
        cJSON_AddStringToObject(failure, "message", api_message(error));
    }
    char *body = cJSON_PrintUnformatted(reply);
    cJSON_Delete(reply);
    return body;
}

static esp_err_t post(httpd_req_t *req)
{
    const size_t total = req->content_len;
    if (total > MAX_UPLOAD) return httpd_resp_send_err(req, HTTPD_413_CONTENT_TOO_LARGE, NULL);
    char *body = malloc(total + 1);
    if (!body) return ESP_FAIL;
    for (size_t got = 0; got < total;) {
        int n = httpd_req_recv(req, body + got, total - got);
        if (n <= 0) {
            free(body);
            return ESP_FAIL;
        }
        got += n;
    }
    body[total] = 0;
    cJSON *params = cJSON_Parse(body);
    free(body);
    if (total && !params) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, NULL);
    char *reply = dispatch(req->uri + sizeof "/api/" - 1, params, NULL);
    cJSON_Delete(params);
    httpd_resp_set_type(req, "application/json");
    const esp_err_t status = reply ? httpd_resp_sendstr(req, reply) : ESP_FAIL;
    free(reply);
    return status;
}

static void keep_context(void *ctx)
{
    (void)ctx;
}

/* httpd calls no handler for a WebSocket handshake: these mark the session once it is done. */
static esp_err_t control_joined(httpd_req_t *req)
{
    httpd_sess_set_ctx(req->handle, httpd_req_to_sockfd(req), (void *)&control_client, keep_context);
    return ESP_OK;
}

static esp_err_t websocket(httpd_req_t *req)
{
    httpd_ws_frame_t frame = {0};
    if (httpd_ws_recv_frame(req, &frame, 0) != ESP_OK || frame.type != HTTPD_WS_TYPE_TEXT || frame.len > 8192) return ESP_FAIL;
    frame.payload = malloc(frame.len + 1);
    if (!frame.payload) return ESP_FAIL;
    const esp_err_t received = httpd_ws_recv_frame(req, &frame, frame.len);
    frame.payload[frame.len] = 0;
    cJSON *call = received == ESP_OK ? cJSON_Parse((char *)frame.payload) : NULL;
    free(frame.payload);
    if (!call) return ESP_FAIL;
    char *body = dispatch(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(call, "method")),
                          cJSON_GetObjectItemCaseSensitive(call, "params"),
                          cJSON_GetObjectItemCaseSensitive(call, "id"));
    cJSON_Delete(call);
    if (!body) return ESP_FAIL;
    frame = (httpd_ws_frame_t){.payload = (uint8_t *)body, .len = strlen(body), .type = HTTPD_WS_TYPE_TEXT};
    const esp_err_t sent = httpd_ws_send_frame(req, &frame);
    free(body);
    return sent;
}

/* /video: a viewer from the handshake on. */
static esp_err_t viewer_joined(httpd_req_t *req)
{
    const int fd = httpd_req_to_sockfd(req);
    os_lock(&viewers_lock);
    const bool ok = nviewers < MAX_VIEWERS;
    if (ok) viewers[nviewers++] = fd;
    os_unlock(&viewers_lock);
    if (!ok) return ESP_FAIL;
    httpd_sess_set_ctx(req->handle, fd, (void *)&video_client, keep_context);
    const int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one); /* each frame out at once */
    return ESP_OK;
}

/* What the page sends on /video is not used. */
static esp_err_t video(httpd_req_t *req)
{
    httpd_ws_frame_t frame = {0};
    return httpd_ws_recv_frame(req, &frame, 0) == ESP_OK && frame.len == 0 ? ESP_OK : ESP_FAIL;
}

/* The frames: video_task encodes into spare, then swaps it with ready; send_task swaps ready with sending and
 * sends that, so a frame is encoded while the last goes out, and a viewer always gets the newest. */
static uint8_t *spare, *ready, *sending;
static int ready_size;
static os_mutex_t frame_lock = OS_MUTEX_INIT;

static int watching(void)
{
    os_lock(&viewers_lock);
    const int n = nviewers;
    os_unlock(&viewers_lock);
    return n;
}

/* Reads the camera while anyone watches. */
static void video_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (!watching()) {
            os_sleep(0.1);
            continue;
        }
        const int n = camera_video(spare, VIDEO_MAX);
        if (n <= 0) {
            os_sleep(n < 0 ? 1 : 0.01);
            continue;
        }
        os_lock(&frame_lock);
        uint8_t *const done = spare;
        spare = ready;
        ready = done;
        ready_size = n;
        os_unlock(&frame_lock);
    }
}

/* Sends each new frame to every viewer. */
static void send_task(void *arg)
{
    (void)arg;
    for (;;) {
        os_lock(&frame_lock);
        const int n = ready_size;
        if (n) {
            uint8_t *const next = ready;
            ready = sending;
            sending = next;
            ready_size = 0;
        }
        os_unlock(&frame_lock);
        if (!n) {
            os_sleep(0.005);
            continue;
        }
        os_lock(&viewers_lock);
        for (int i = 0; i < nviewers; i++) {
            httpd_ws_frame_t frame = {.payload = sending, .len = (size_t)n, .type = HTTPD_WS_TYPE_BINARY};
            if (httpd_ws_send_frame_async(server, viewers[i], &frame) != ESP_OK)
                httpd_sess_trigger_close(server, viewers[i]);
        }
        os_unlock(&viewers_lock);
    }
}

static void close_client(httpd_handle_t handle, int socket)
{
    const void *ctx = httpd_sess_get_ctx(handle, socket);
    if (ctx == &control_client) api_web_closed();
    if (ctx == &video_client) {
        os_lock(&viewers_lock);
        for (int i = 0; i < nviewers; i++) {
            if (viewers[i] == socket) {
                viewers[i] = viewers[--nviewers];
                break;
            }
        }
        os_unlock(&viewers_lock);
    }
    close(socket);
}

static void publish_status(void *arg)
{
    (void)arg;
    int sockets[CONFIG_LWIP_MAX_SOCKETS];
    size_t count = sizeof sockets / sizeof sockets[0];
    if (httpd_get_client_list(server, &count, sockets) == ESP_OK) {
        char *body = NULL;
        for (size_t i = 0; i < count; i++) {
            if (httpd_ws_get_fd_info(server, sockets[i]) != HTTPD_WS_CLIENT_WEBSOCKET ||
                httpd_sess_get_ctx(server, sockets[i]) == &video_client) continue;
            if (!body) {
                const char *err = NULL;
                cJSON *status = api_call(SRC_WEB, "robot.status", NULL, &err);
                if (!status) break;
                cJSON *msg = cJSON_CreateObject();
                cJSON_AddStringToObject(msg, "type", "status");
                cJSON_AddItemToObject(msg, "data", status);
                body = cJSON_PrintUnformatted(msg);
                cJSON_Delete(msg);
                if (!body) break;
            }
            httpd_ws_frame_t frame = {.payload = (uint8_t *)body, .len = strlen(body), .type = HTTPD_WS_TYPE_TEXT};
            if (httpd_ws_send_frame_async(server, sockets[i], &frame) != ESP_OK)
                httpd_sess_trigger_close(server, sockets[i]);
        }
        free(body);
    }
    atomic_store(&status_pending, false);
}

static void queue_status(void *arg)
{
    (void)arg;
    if (!atomic_exchange(&status_pending, true) && httpd_queue_work(server, publish_status, NULL) != ESP_OK)
        atomic_store(&status_pending, false);
}

/* A web server that stops serving (a handler that never returns) restarts the duck: a timer asks the server for
 * a beat every second, and with none for HANG_S seconds (not during an OTA upload) it restarts. */
#define HANG_S 15
static atomic_llong last_beat;

static void beat(void *arg)
{
    (void)arg;
    atomic_store(&last_beat, esp_timer_get_time());
}

static void watch_server(void *arg)
{
    (void)arg;
    const long long now = esp_timer_get_time();
    os_lock(&d.lock);
    const int maintenance = d.maintenance; /* an OTA upload keeps the server busy */
    os_unlock(&d.lock);
    if (maintenance) atomic_store(&last_beat, now);
    if (now - atomic_load(&last_beat) > HANG_S * 1000000LL) {
        printf("DoitDuck: the web server stopped answering, restarting\n");
        esp_restart();
    }
    httpd_queue_work(server, beat, NULL);
}

static esp_err_t snapshot(httpd_req_t *req)
{
    uint8_t *jpeg;
    int size;
    if (camera_snapshot(&jpeg, &size) != 0) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, camera_error());
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_type(req, "image/jpeg");
    const esp_err_t rc = httpd_resp_send(req, (const char *)jpeg, size);
    free(jpeg);
    return rc;
}

/* The captive portal: while the hotspot is up, a request for any other name (a phone checking for the
 * internet, a page it had open) goes to the page. */
static bool to_portal(httpd_req_t *req)
{
    char host[64] = "";
    if (!wifi_hotspot_up()) return false;
    if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof host) == ESP_OK) host[strcspn(host, ":")] = 0;
    return strcmp(host, "192.168.4.1") != 0;
}

static esp_err_t asset(httpd_req_t *req)
{
    if (to_portal(req)) {
        httpd_resp_set_status(req, "302 Found");
        httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        /* iOS needs a body to see the portal. */
        return httpd_resp_sendstr(req, "<a href=\"http://192.168.4.1/\">DoitDuck</a>");
    }
    const char *name = !strcmp(req->uri, "/") ? "/index.html" : req->uri;
    size_t len = 0;
    const void *data = embedded_web_find(name, &len);
    if (!data) return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, NULL);
    const char *ext = strrchr(name, '.');
    if (ext) {
        if (!strcmp(ext, ".html")) httpd_resp_set_type(req, "text/html; charset=utf-8");
        if (!strcmp(ext, ".js")) httpd_resp_set_type(req, "text/javascript");
        if (!strcmp(ext, ".css")) httpd_resp_set_type(req, "text/css");
        if (!strcmp(ext, ".json")) httpd_resp_set_type(req, "application/json");
        if (!strcmp(ext, ".txt")) httpd_resp_set_type(req, "text/plain; charset=utf-8");
    }
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    return httpd_resp_send(req, (const char *)data, len);
}

int web_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;
    cfg.task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT; /* flash.c lets an OTA upload write from it */
    cfg.max_open_sockets = 8;
    cfg.lru_purge_enable = true;
    cfg.send_wait_timeout = 2;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    cfg.close_fn = close_client;
    if (httpd_start(&server, &cfg) != ESP_OK) return -1;

    static const httpd_uri_t routes[] = {
        {.uri = "/ws", .method = HTTP_GET, .handler = websocket, .is_websocket = true,
         .ws_post_handshake_cb = control_joined},
        {.uri = "/video", .method = HTTP_GET, .handler = video, .is_websocket = true,
         .ws_post_handshake_cb = viewer_joined},
        {.uri = "/api/system.ota", .method = HTTP_POST, .handler = system_ota},
        {.uri = "/api/system.ota_models", .method = HTTP_POST, .handler = system_ota_models},
        {.uri = "/api/*", .method = HTTP_POST, .handler = post},
        {.uri = "/camera.jpg", .method = HTTP_GET, .handler = snapshot},
        {.uri = "/*", .method = HTTP_GET, .handler = asset},
    };
    for (size_t i = 0; i < sizeof routes / sizeof routes[0]; i++) {
        if (httpd_register_uri_handler(server, &routes[i]) != ESP_OK) {
            httpd_stop(server);
            return -1;
        }
    }
    esp_timer_handle_t timer;
    const esp_timer_create_args_t args = {.callback = queue_status, .name = "robot_status"};
    if (esp_timer_create(&args, &timer) == ESP_OK) esp_timer_start_periodic(timer, 100000);
    atomic_store(&last_beat, esp_timer_get_time());
    esp_timer_handle_t watchdog;
    const esp_timer_create_args_t watch_args = {.callback = watch_server, .name = "web_watch"};
    if (esp_timer_create(&watch_args, &watchdog) == ESP_OK) esp_timer_start_periodic(watchdog, 1000000);
    spare = heap_caps_malloc(VIDEO_MAX, MALLOC_CAP_SPIRAM);
    ready = heap_caps_malloc(VIDEO_MAX, MALLOC_CAP_SPIRAM);
    sending = heap_caps_malloc(VIDEO_MAX, MALLOC_CAP_SPIRAM);
    if (!spare || !ready || !sending || os_thread(video_task, NULL, 0, -1) != 0 || os_thread(send_task, NULL, 0, -1) != 0)
        printf("DoitDuck: no video\n");
    return 0;
}
