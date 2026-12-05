#ifndef APP_H
#define APP_H

#include <stdint.h>

#include "cJSON.h"

struct feature;
extern const char *app_board_name;

int app_init(const char *board, const char *robot);
void app_configure_features(const struct feature **features); /* Compacts a static, NULL-terminated list. */
void app_start_features(void);
void app_audio(const int16_t *pcm, int n, void (*recognize)(const int16_t *, int));
void app_watch(void);
void app_features(cJSON *r, const char *key);
void app_status(cJSON *r);

#endif
