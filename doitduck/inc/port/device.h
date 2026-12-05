#ifndef DOITDUCK_DEVICE_H
#define DOITDUCK_DEVICE_H

#include <stddef.h>

int device_random(void *data, size_t size);  /* 0 on success */
void device_announce_id(const char *id);
int device_temperature(int *degrees_c);       /* 0 when available */

#endif
