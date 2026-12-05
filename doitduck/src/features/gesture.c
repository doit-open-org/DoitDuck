/* Gesture results from a recognizer become robot commands and status. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "api.h"
#include "duck.h"
#include "feature.h"
#include "gesture.h"

#define MAX_COMMANDS 8
#define HOLD_S 0.5          /* a gesture counts once seen this long without a break */
#define FOLLOW_GAIN 0.1f    /* head step per frame for the hand at the picture's edge */
#define FOLLOW_DEAD 0.1f    /* no head move while the hand is this near the middle */

static const char *const NAMES[G_COUNT] = {"", "palm", "fist", "ok", "like", "yeah", "one"};

struct command {
    int gesture;
    char method[32];
    cJSON *params;
};

static struct command commands[MAX_COMMANDS];
static int ncommands, control, model_ok;
static enum gesture_kind stable;
static char last_call[32];
static const char *last_result = "";
static os_mutex_t lock = OS_MUTEX_INIT;

void gesture_status(cJSON *r)
{
    os_lock(&lock);
    cJSON_AddBoolToObject(r, "ok", model_ok);
    cJSON_AddStringToObject(r, "gesture", NAMES[stable]);
    cJSON_AddBoolToObject(r, "control", control);
    cJSON_AddStringToObject(r, "last_call", last_call);
    cJSON_AddStringToObject(r, "last_result", last_result);
    os_unlock(&lock);
}

static const char *gesture_control(int src, const cJSON *p, cJSON *r)
{
    (void)src;
    (void)r;
    os_lock(&lock);
    control = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(p, "on"));
    os_unlock(&lock);
    return NULL;
}

static const struct api_method METHODS[] = {
    {"gesture.control", gesture_control, 1},
};

int gesture_configure(const cJSON *section)
{
    const cJSON *e;
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(section, "commands")) {
        const cJSON *g = cJSON_GetObjectItemCaseSensitive(e, "gesture");
        const cJSON *call = cJSON_GetObjectItemCaseSensitive(e, "call");
        if (ncommands == MAX_COMMANDS || !cJSON_IsString(g) || !cJSON_IsString(call)) continue;
        int k = G_COUNT;
        while (--k > G_NONE && strcmp(g->valuestring, NAMES[k])) {}
        if (k == G_NONE) {
            printf("gesture: no gesture \"%s\"\n", g->valuestring);
            continue;
        }
        struct command *c = &commands[ncommands++];
        c->gesture = k;
        snprintf(c->method, sizeof c->method, "%s", call->valuestring);
        c->params = cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(e, "params"), 1);
    }
    api_register(METHODS, sizeof METHODS / sizeof METHODS[0]);
    return 0;
}

static const char *set_head(const float head[4])
{
    cJSON *p = cJSON_CreateObject();
    cJSON_AddItemToObject(p, "head", cJSON_CreateFloatArray(head, 4));
    const char *err = NULL;
    cJSON_Delete(api_call(SRC_GESTURE, "robot.head", p, &err));
    cJSON_Delete(p);
    return err;
}

/* "call": "nod" in the config: the head dips twice and comes back where it was. */
static const char *nod(void)
{
    float head[4], down[4];
    os_lock(&d.lock);
    memcpy(head, d.head, sizeof head);
    os_unlock(&d.lock);
    memcpy(down, head, sizeof down);
    down[1] = head[1] + 0.4f;
    const char *err = NULL;
    for (int k = 0; k < 2 && !err; k++) {
        err = set_head(down);
        os_sleep(0.25);
        if (!err) err = set_head(head);
        os_sleep(0.25);
    }
    return err;
}

static void run(int g)
{
    for (int i = 0; i < ncommands; i++) {
        if (commands[i].gesture != g) continue;
        const char *err = NULL;
        if (!strcmp(commands[i].method, "nod")) err = nod();
        else cJSON_Delete(api_call(SRC_GESTURE, commands[i].method, commands[i].params, &err));
        printf("gesture: %s -> %s: %s\n", NAMES[g], commands[i].method, err ? err : "ok");
        os_lock(&lock);
        snprintf(last_call, sizeof last_call, "%s", commands[i].method);
        last_result = err ? err : "done";
        os_unlock(&lock);
        /* No event, so no quack: the quack opens the mouth and would fight the gesture's own mouth command. */
    }
}

/* Turns the head a step towards the hand, so the hand comes to the middle of the picture. */
static void follow(float x, float y)
{
    const float ex = x - 0.5f, ey = y - 0.5f;
    if (fabsf(ex) < FOLLOW_DEAD && fabsf(ey) < FOLLOW_DEAD) return;
    float head[4];
    os_lock(&d.lock);
    memcpy(head, d.head, sizeof head);
    os_unlock(&d.lock);
    /* Head 2 is yaw (+ left), head 1 pitch (+ down); the hand right of the middle turns the head right. */
    if (fabsf(ex) >= FOLLOW_DEAD) head[2] -= FOLLOW_GAIN * 2 * ex;
    if (fabsf(ey) >= FOLLOW_DEAD) head[1] += FOLLOW_GAIN * 2 * ey;
    set_head(head);
}

int gesture_frame(int available, enum gesture_kind gesture, int has_position, float x, float y)
{
    static enum gesture_kind seen;
    static double since;
    os_lock(&lock);
    model_ok = available;
    const int on = control;
    os_unlock(&lock);
    if (!available) return GESTURE_UNRECOGNIZED;

    const double now = os_now();
    if (gesture != seen) {
        seen = gesture;
        since = now;
    } else if (gesture != stable && now - since >= HOLD_S) {
        os_lock(&lock);
        stable = gesture;
        os_unlock(&lock);
        printf("gesture: %s\n", gesture ? NAMES[gesture] : "none");
        if (on) run(gesture);
    }
    const int following = on && stable == G_OK && has_position;
    if (following) follow(x, y);

    return following ? GESTURE_FOLLOWING : stable ? GESTURE_RECOGNIZED : GESTURE_UNRECOGNIZED;
}
