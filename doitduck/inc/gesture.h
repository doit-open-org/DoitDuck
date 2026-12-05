#ifndef DOITDUCK_GESTURE_H
#define DOITDUCK_GESTURE_H

#include "cJSON.h"

enum gesture_kind { G_NONE, G_PALM, G_FIST, G_OK, G_LIKE, G_YEAH, G_ONE, G_COUNT };
enum { GESTURE_UNRECOGNIZED, GESTURE_RECOGNIZED, GESTURE_FOLLOWING };

int gesture_configure(const cJSON *section);
void gesture_status(cJSON *r);
/* A frame with no hand still reports G_NONE. Position is normalized to 0..1. */
int gesture_frame(int available, enum gesture_kind gesture, int has_position, float x, float y);

#endif
