#ifndef ESPP4_A_SERVICES_H
#define ESPP4_A_SERVICES_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_http_server.h"

void voice_audio(const int16_t *pcm, int samples);
int web_start(void);
void wifi_poll(void);
int wifi_forget(void);
bool wifi_hotspot_up(void);
void system_register(void);
void system_confirm_boot(int ready);
esp_err_t system_ota(httpd_req_t *req);
esp_err_t system_ota_models(httpd_req_t *req);

struct feature;
extern const struct feature tof_feature;
extern const struct feature gamepad_feature;
extern const struct feature wifi_feature;
extern const struct feature voice_feature;
extern const struct feature xiaozhi_feature;
extern const struct feature gesture_feature;

#endif
