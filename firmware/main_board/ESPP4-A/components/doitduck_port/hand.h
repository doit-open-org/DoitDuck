#ifndef ESPP4_A_HAND_H
#define ESPP4_A_HAND_H

/*
 * Hands in the camera picture: esp-dl's hand detector and its gesture classifier (HaGRID's signs), with the models
 * in ASSETS/models.
 */

/* Box x0, y0 (top left) to x1, y1 as 0..1 of the picture, and the sign the hand shows: "one", "two", "three",
 * "four", "five", "like", "ok", "call", "dislike", or "no_gesture" for a hand that shows none of them. */
struct hand {
    float x0, y0, x1, y1;
    const char *sign;
};

/* Loads the models; 0 on success. */
int hand_open(void);
/* Hands in the next frame, up to max, or -1 with no camera or model. */
int hand_read(struct hand *hands, int max);

#endif
