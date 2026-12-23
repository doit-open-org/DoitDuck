/* Gestures from the hands esp-dl finds (hand.h), for features/gesture.c; the hands' boxes over the video. */
#include <string.h>

#include "camera.h"
#include "feature.h"
#include "gesture.h"
#include "hand.h"
#include "osal.h"

#define PERIOD_S 0.15 /* a recognition at most this often: one takes 80 ms of core 0 or more */

/* The classifier's signs that are gestures. It has no fist (HaGRID has none), so there is none here. */
static const struct {
    const char *sign;
    enum gesture_kind kind;
} SIGNS[] = {
    {"five", G_PALM}, {"ok", G_OK}, {"like", G_LIKE}, {"two", G_YEAH}, {"one", G_ONE},
};

/* Shown but controlling nothing here: an open hand is too common to move the duck (robots/<name>.json, shared with
 * the other boards, has it open the mouth). */
static const char *const SHOWN_ONLY[] = {"palm"};

static enum gesture_kind kind(const char *sign)
{
    for (unsigned i = 0; i < sizeof SIGNS / sizeof SIGNS[0]; i++)
        if (!strcmp(sign, SIGNS[i].sign)) return SIGNS[i].kind;
    return G_NONE;
}

static float area(const struct hand *h)
{
    return (h->x1 - h->x0) * (h->y1 - h->y0);
}

/* Whether gestures have control (the page's switch); features/gesture.c keeps it, and tells it in its status. */
static int controlling(void)
{
    cJSON *r = cJSON_CreateObject();
    if (!r) return 0;
    gesture_status(r);
    const int on = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "control"));
    cJSON_Delete(r);
    return on;
}

static void task(void *arg)
{
    (void)arg;
    struct hand hands[2];
    float seg[4 * 2][4];
    for (double next = 0;;) {
        const double wait = next - os_now();
        if (wait > 0) os_sleep(wait);
        next = os_now() + PERIOD_S;
        /* No recognition, and so no camera and no core 0 for it, while gestures have no control. */
        if (!controlling()) {
            gesture_frame(1, G_NONE, 0, 0, 0);
            camera_lines(seg, 0, 0);
            os_sleep(0.5);
            continue;
        }
        const int n = hand_read(hands, 2);
        if (n < 0) {
            gesture_frame(0, G_NONE, 0, 0, 0);
            camera_lines(seg, 0, 0);
            os_sleep(1);
            continue;
        }
        /* The biggest hand is the nearest one; it alone gives the gesture. */
        int big = -1;
        for (int i = 0; i < n; i++)
            if (big < 0 || area(&hands[i]) > area(&hands[big])) big = i;
        const struct hand *h = big < 0 ? NULL : &hands[big];
        const int state = gesture_frame(1, h ? kind(h->sign) : G_NONE, h != NULL,
                                        h ? (h->x0 + h->x1) / 2 : 0, h ? (h->y0 + h->y1) / 2 : 0);

        int ns = 0;
        for (int i = 0; i < n; i++) {
            const float x0 = hands[i].x0, y0 = hands[i].y0, x1 = hands[i].x1, y1 = hands[i].y1;
            const float box[4][4] = {{x0, y0, x1, y0}, {x1, y0, x1, y1}, {x1, y1, x0, y1}, {x0, y1, x0, y0}};
            memcpy(seg[ns], box, sizeof box);
            ns += 4;
        }
        /* Red while the head follows, yellow for a recognized gesture, green otherwise. */
        camera_lines((const float (*)[4])seg, ns,
                     state == GESTURE_FOLLOWING ? 0xFF4030 : state == GESTURE_RECOGNIZED ? 0xFFD020 : 0x40E060);
    }
}

static void start(void)
{
    /* Beside the video, at its priority: a detection takes 80 ms of core 0 or more, and a few a second will do. */
    os_thread(task, NULL, 0, 0);
}

static int configure(const cJSON *section)
{
    if (hand_open() != 0) return -1;
    cJSON *mine = cJSON_Duplicate(section, 1);
    cJSON *commands = cJSON_GetObjectItemCaseSensitive(mine, "commands");
    for (cJSON *c = commands ? commands->child : NULL, *next; c; c = next) {
        next = c->next;
        const char *g = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(c, "gesture"));
        for (unsigned i = 0; g && i < sizeof SHOWN_ONLY / sizeof SHOWN_ONLY[0]; i++)
            if (!strcmp(g, SHOWN_ONLY[i])) cJSON_Delete(cJSON_DetachItemViaPointer(commands, c));
    }
    const int rc = gesture_configure(mine);
    cJSON_Delete(mine);
    return rc;
}

const struct feature gesture_feature = {
    .name = "gesture",
    .configure = configure,
    .start = start,
    .status = gesture_status,
};
