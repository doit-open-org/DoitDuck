#include <stdio.h>

#include "app.h"
#include "audio.h"
#include "services.h"
#include "board_port.h"
#include "duck.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"

static void microphone(void *arg)
{
    (void)arg;
    int16_t pcm[160];
    for (;;) {
        const int n = audio_read(pcm, 160);
        if (n >= 0) app_audio(pcm, n, voice_audio);
        else os_sleep(0.2);
    }
}

/* Wi-Fi and the duck's upkeep, every 0.2 s. */
static void watch(void *arg)
{
    (void)arg;
    for (;;) {
        wifi_poll();
        app_watch();
        os_sleep(0.2);
    }
}

/* Startup, on the main task; then the main task ends (its stack is internal RAM) and watch goes on in PSRAM. */
void app_main(void)
{
    if (storage_start() != 0 || app_init("espp4a", "microduck") != 0 || servo_start() != 0) {
        printf("DoitDuck: board initialization failed\n");
        system_confirm_boot(0);
        return;
    }
    static const struct feature *features[] = {
        &wifi_feature, &gamepad_feature, &tof_feature, &voice_feature, &xiaozhi_feature, &gesture_feature, NULL,
    };
    app_configure_features(features);
    if (os_thread(bus_task, NULL, 80, 0) != 0 || os_thread(motion_task, NULL, 70, -1) != 0) {
        printf("DoitDuck: control tasks did not start\n");
        system_confirm_boot(0);
        return;
    }
    app_start_features();
    system_register();
    system_confirm_boot(web_start() == 0);
    if (audio_start() == 0 &&
        xTaskCreatePinnedToCoreWithCaps(microphone, "microphone", 36864, NULL, 6, NULL, 1,
                                      MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) != pdPASS)
        printf("DoitDuck: microphone task did not start\n");
    if (xTaskCreateWithCaps(watch, "watch", 6144, NULL, 1, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
        watch(NULL);
}
