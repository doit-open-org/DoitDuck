#include <math.h>

#include "camera.h"
#include "feature.h"
#include "gesture.h"
#include "hand.h"
#include "osal.h"

/* MediaPipe's hand connections, for the overlay. */
static const uint8_t BONES[][2] = {
    {0, 1}, {1, 2}, {2, 3}, {3, 4}, {0, 5}, {5, 6}, {6, 7}, {7, 8}, {5, 9}, {9, 10}, {10, 11},
    {11, 12}, {9, 13}, {13, 14}, {14, 15}, {15, 16}, {13, 17}, {17, 18}, {18, 19}, {19, 20}, {0, 17},
};
#define NBONES (int)(sizeof BONES / sizeof BONES[0])

static float dist(const struct hand *h, int a, int b)
{
    return hypotf(h->x[a] - h->x[b], h->y[a] - h->y[b]);
}

/* A finger is out when it is nearly straight and its tip reaches well past the palm. */
static int finger_out(const struct hand *h, int knuckle)
{
    const float walked = dist(h, knuckle, knuckle + 1) + dist(h, knuckle + 1, knuckle + 2) + dist(h, knuckle + 2, knuckle + 3);
    return dist(h, knuckle, knuckle + 3) > 0.8f * walked && dist(h, 0, knuckle + 3) > 1.1f * dist(h, 0, 9);
}

static int classify(const struct hand *h)
{
    const float palm_width = dist(h, 5, 17), palm_length = dist(h, 0, 9);
    if (palm_width <= 0 || palm_length <= 0) return G_NONE;
    const int index = finger_out(h, 5), middle = finger_out(h, 9), ring = finger_out(h, 13), pinky = finger_out(h, 17);
    /* ok: thumb and index tips together, the other three out. */
    if (dist(h, 4, 8) < 0.45f * palm_width && middle && ring && pinky) return G_OK;
    if (index && middle && ring && pinky) return G_PALM;
    if (index && middle && !ring && !pinky) return G_YEAH;
    if (index && !middle && !ring && !pinky) return G_ONE;
    if (index || middle || ring || pinky) return G_NONE;
    /* All four curled: a thumb standing up, away from the fist, is a like. */
    const int thumb_up = dist(h, 4, 5) > 0.9f * palm_width && h->y[2] - h->y[4] > 0.5f * palm_length;
    return thumb_up ? G_LIKE : G_FIST;
}

static void task(void *arg)
{
    (void)arg;
    struct hand hands[2];
    float seg[2 * NBONES][4];
    for (;;) {
        /* -1 until the microphone has opened the camera with the audio. */
        const int n = hand_read(hands, 2);
        if (n < 0) {
            gesture_frame(0, G_NONE, 0, 0, 0);
            os_sleep(1);
            continue;
        }
        /* The biggest hand is the nearest one; it alone gives the gesture. */
        int big = -1;
        for (int i = 0; i < n; i++) {
            if (big < 0 || dist(&hands[i], 0, 9) > dist(&hands[big], 0, 9)) big = i;
        }
        const int g = big < 0 ? G_NONE : classify(&hands[big]);
        const int state = gesture_frame(1, g, big >= 0,
                                        big >= 0 ? hands[big].x[9] : 0, big >= 0 ? hands[big].y[9] : 0);

        int ns = 0;
        for (int i = 0; i < n; i++) {
            for (int b = 0; b < NBONES; b++) {
                const int p = BONES[b][0], q = BONES[b][1];
                seg[ns][0] = hands[i].x[p];
                seg[ns][1] = hands[i].y[p];
                seg[ns][2] = hands[i].x[q];
                seg[ns][3] = hands[i].y[q];
                ns++;
            }
        }
        /* Red while the head follows, yellow for a recognized gesture, green otherwise. */
        camera_lines((const float (*)[4])seg, ns, state == GESTURE_FOLLOWING ? 0xFF4030 : state == GESTURE_RECOGNIZED ? 0xFFD020 : 0x40E060);
    }
}

static void start(void)
{
    os_thread(task, NULL, 0, -1);
}

static int configure(const cJSON *section)
{
    if (hand_open() != 0) return -1;
    return gesture_configure(section);
}

const struct feature gesture_feature = {
    .name = "gesture",
    .configure = configure,
    .start = start,
    .status = gesture_status,
};
