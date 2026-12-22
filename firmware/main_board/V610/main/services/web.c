/*
 * The web feature: the page in web/, POST /api/<method> with JSON params, and
 * a WebSocket at /ws carrying JSON-RPC requests from the page plus a status
 * push every 100 ms. A WebSocket at /video carries the camera's H.264 frames,
 * one binary message each: video_task keeps the last ones, and each viewer's
 * thread sends them, so a phone that stops taking them holds up only itself.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "api.h"
#include "camera.h"
#include "board.h"
#include "duck.h"
#include "feature.h"
#include "httpd.h"

#define PUSH_S 0.1
#define MAX_VIEWERS 4
#define VIDEO_MAX (512 * 1024)

#define KEPT_FRAMES 16
/* A viewer with this much still to take (about 0.4 s) gets no more frames until it has nearly caught up. */
#define VIEWER_BEHIND (64 * 1024)
#define VIEWER_CAUGHT_UP (16 * 1024)

/* Frame n, counted from 0, is kept[n % KEPT_FRAMES] while n is one of the last KEPT_FRAMES. */
static struct {
    uint8_t *data;
    size_t len;
    int key;
} kept[KEPT_FRAMES];
static unsigned nframes;
static int nviewers;
static os_mutex_t video_lock = OS_MUTEX_INIT;   /* for the three above */

/* {"result": ...} or {"error": {"code": ..., "message": ...}}, with the request's id when it has one. */
static char *run(const char *method, const cJSON *params, const cJSON *id, int *ok)
{
    const char *err = NULL;
    cJSON *result = api_call(SRC_WEB, method, params, &err);
    cJSON *out = cJSON_CreateObject();
    if (id) cJSON_AddItemToObject(out, "id", cJSON_Duplicate(id, 1));
    if (result) {
        cJSON_AddItemToObject(out, "result", result);
    } else {
        cJSON *e = cJSON_AddObjectToObject(out, "error");
        cJSON_AddStringToObject(e, "code", err);
        cJSON_AddStringToObject(e, "message", api_message(err));
    }
    *ok = result != NULL;
    char *text = cJSON_PrintUnformatted(out);
    cJSON_Delete(out);
    return text;
}

static char *api(const char *method, const char *body, int *ok)
{
    cJSON *params = body[0] ? cJSON_Parse(body) : NULL;
    char *text = run(method, params, NULL, ok);
    cJSON_Delete(params);
    return text;
}

/* {"id":1,"method":"robot.move","params":{...}} -> {"id":1,"result":...} or {"id":1,"error":{...}} */
static void ws_request(int ws, const char *text)
{
    cJSON *req = cJSON_Parse(text);
    const cJSON *method = cJSON_GetObjectItemCaseSensitive(req, "method");
    if (cJSON_IsString(method)) {
        int ok;
        char *s = run(method->valuestring, cJSON_GetObjectItemCaseSensitive(req, "params"),
                      cJSON_GetObjectItemCaseSensitive(req, "id"), &ok);
        httpd_ws_send(ws, 0, s, strlen(s));
        free(s);
    }
    cJSON_Delete(req);
}

static void push_status(int ws)
{
    const char *err = NULL;
    cJSON *status = api_call(SRC_WEB, "robot.status", NULL, &err);
    cJSON *out = cJSON_CreateObject();
    cJSON_AddStringToObject(out, "type", "status");
    cJSON_AddItemToObject(out, "data", status);
    char *s = cJSON_PrintUnformatted(out);
    httpd_ws_send(ws, 0, s, strlen(s));
    free(s);
    cJSON_Delete(out);
}

static void status_session(int ws)
{
    double next_push = os_now();
    for (;;) {
        char *data = NULL;
        size_t len = 0;
        const double wait = next_push - os_now();
        const int op = httpd_ws_recv(ws, &data, &len, wait > 0 ? wait : 0);
        if (op < 0) break;
        if (op == 1) ws_request(ws, data);
        free(data);
        if (os_now() >= next_push) {
            push_status(ws);
            next_push += PUSH_S;
            if (next_push < os_now()) next_push = os_now() + PUSH_S;
        }
    }
    api_web_closed();
}

/* Sends the frames from the next key frame on, until the page goes away. */
static void video_send(int ws, uint8_t *buf)
{
    os_lock(&video_lock);
    unsigned next = nframes;
    os_unlock(&video_lock);
    int need_key = 1, asked = 0; /* decoding can only start from a key frame */
    double wait = 0;
    for (;;) {
        char *data = NULL;
        size_t len = 0;
        if (httpd_ws_recv(ws, &data, &len, wait) < 0) return;
        free(data);
        const int queued = httpd_ws_queued(ws);
        if (queued > VIEWER_BEHIND) need_key = 1, asked = 0;
        if (need_key && !asked && queued <= VIEWER_CAUGHT_UP) {
            camera_key_frame();
            asked = 1;
        }

        len = 0;
        os_lock(&video_lock);
        if (nframes - next > KEPT_FRAMES) { /* its last send took so long that frames are gone */
            next = nframes;
            need_key = 1;
            asked = 0;
        }
        while (next != nframes && !len) {
            const unsigned k = next++ % KEPT_FRAMES;
            if (need_key && !(asked && kept[k].key)) continue;
            memcpy(buf, kept[k].data, kept[k].len);
            len = kept[k].len;
            need_key = 0;
        }
        const int more = next != nframes;
        os_unlock(&video_lock);
        if (len && httpd_ws_send(ws, 1, buf, len) != 0) return;
        wait = more ? 0 : 0.01;
    }
}

static void video_session(int ws)
{
    os_lock(&video_lock);
    const int ok = nviewers < MAX_VIEWERS;
    nviewers += ok;
    os_unlock(&video_lock);
    if (!ok) return;
    uint8_t *buf = malloc(VIDEO_MAX);
    if (buf) video_send(ws, buf);
    free(buf);
    os_lock(&video_lock);
    nviewers--;
    os_unlock(&video_lock);
}

static void ws(int ws, const char *path)
{
    if (!strcmp(path, "/ws")) status_session(ws);
    else if (!strcmp(path, "/video")) video_session(ws);
}

/* Reads the camera all the time and keeps the last frames for the viewers; with no viewer they are dropped. */
static void video_task(void *arg)
{
    (void)arg;
    uint8_t *buf = malloc(VIDEO_MAX);
    for (;;) {
        int key = 0;
        const int n = camera_h264_read(buf, VIDEO_MAX, &key);
        if (n < 0) {
            os_sleep(1); /* no camera, or the audio has not opened media_engine yet */
            continue;
        }
        os_lock(&video_lock);
        if (n > 0 && nviewers) {
            const unsigned k = nframes % KEPT_FRAMES;
            uint8_t *data = realloc(kept[k].data, (size_t)n);
            if (data) {
                memcpy(data, buf, (size_t)n);
                kept[k].data = data;
                kept[k].len = (size_t)n;
                kept[k].key = key;
                nframes++;
            }
        }
        os_unlock(&video_lock);
    }
}

static const struct httpd_routes ROUTES = {"web", api, ws, "192.168.4.1", "http://192.168.4.1/#settings"}; /* the Wi-Fi hotspot's address */

static int configure(const cJSON *section)
{
    (void)section;
    return 0;
}

static void start(void)
{
    if (httpd_start(B.http_port, &ROUTES) != 0) return;
    printf("doitduck: web UI on port %d\n", B.http_port);
    os_thread(video_task, NULL, 0, -1);
}

const struct feature web_feature = {
    .name = "web",
    .configure = configure,
    .start = start,
};
