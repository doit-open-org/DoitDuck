#ifndef DOITDUCK_TOF_H
#define DOITDUCK_TOF_H

#include <stdint.h>

#include "cJSON.h"

#define TOF_ZONES 64

void tof_frame(const int16_t distance[TOF_ZONES], const uint8_t status[TOF_ZONES], const uint8_t targets[TOF_ZONES]);
void tof_offline(void);
void tof_status(cJSON *r);

#endif
