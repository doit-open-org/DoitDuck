#include "tof.h"

#include "osal.h"

static int mm[TOF_ZONES];
static int ok, nearest = -1;
static os_mutex_t lock = OS_MUTEX_INIT;

void tof_frame(const int16_t distance[TOF_ZONES], const uint8_t status[TOF_ZONES], const uint8_t targets[TOF_ZONES])
{
    os_lock(&lock);
    nearest = -1;
    for (int i = 0; i < TOF_ZONES; i++) {
        const int good = targets[i] > 0 && (status[i] == 5 || status[i] == 9);
        mm[i] = good ? distance[i] : -1;
        if (good && (nearest < 0 || mm[i] < nearest)) nearest = mm[i];
    }
    ok = 1;
    os_unlock(&lock);
}

void tof_offline(void)
{
    os_lock(&lock);
    ok = 0;
    nearest = -1;
    os_unlock(&lock);
}

void tof_status(cJSON *r)
{
    int z[TOF_ZONES];
    os_lock(&lock);
    cJSON_AddBoolToObject(r, "ok", ok);
    cJSON_AddNumberToObject(r, "nearest", nearest);
    for (int i = 0; i < TOF_ZONES; i++) z[i] = ok ? mm[i] : -1;
    os_unlock(&lock);
    cJSON_AddItemToObject(r, "mm", cJSON_CreateIntArray(z, TOF_ZONES));
}
