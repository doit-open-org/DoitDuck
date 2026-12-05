#include "app.h"

#include <signal.h>
#include <stdio.h>

#include "audio.h"
#include "board.h"
#include "duck.h"
#include "feature.h"
#include "system.h"

extern const struct feature web_feature, gamepad_feature, voice_feature, xiaozhi_feature, gesture_feature, tof_feature, wifi_feature, blufi_feature;

static const struct feature *FEATURES[] = {
#ifdef CONFIG_DOITDUCK_WEB
    &web_feature,
#endif
#ifdef CONFIG_DOITDUCK_GAMEPAD
    &gamepad_feature,
#endif
#ifdef CONFIG_DOITDUCK_VOICE
    &voice_feature,
#endif
#ifdef CONFIG_DOITDUCK_XIAOZHI
    &xiaozhi_feature,
#endif
#ifdef CONFIG_DOITDUCK_GESTURE
    &gesture_feature,
#endif
#ifdef CONFIG_DOITDUCK_TOF
    &tof_feature,
#endif
#ifdef CONFIG_DOITDUCK_WIFI
    &wifi_feature,
#endif
#ifdef CONFIG_DOITDUCK_BLUFI
    &blufi_feature,
#endif
    NULL,
};
#ifdef CONFIG_DOITDUCK_VOICE
void cv610_voice_audio(const int16_t *pcm, int n);
#endif

static volatile sig_atomic_t stop, restart;

static void on_signal(int sig)
{
    (void)sig;
    stop = 1;
}

void app_restart(void)
{
    restart = stop = 1;
}

/* Microphone -> the features that listen. At boot the audio service may not be up yet (sdk_server starts after the app). */
static void mic_task(void *arg)
{
    (void)arg;
    int16_t pcm[160]; /* 10 ms */
    int ok = 0;
    for (;;) {
        const int n = audio_read(pcm, 160);
        if (n < 0) {
            ok = 0;
            os_sleep(5);
            continue;
        }
        if (!ok) printf("microphone open\n");
        ok = 1;
#ifdef CONFIG_DOITDUCK_VOICE
        app_audio(pcm, n, cv610_voice_audio);
#else
        app_audio(pcm, n, NULL);
#endif
    }
}

int app_run(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0); /* the autostart script logs to a file */
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    config_load_board();
    audio_configure(&B.audio);
    if (app_init(B.name, B.robot) != 0) return 1;
    system_register();
    app_configure_features(FEATURES);
    if (bus_open(&B.bus) != 0) return 1;
    printf("doitduck: board %s, robot %s, %d motors\n", B.name, C.name, C.n);

    /* CPU 0, with the servo UART's interrupt; the ToF's I2C polls on CPU 1 (features/tof). */
    os_thread(bus_task, NULL, 80, 0);
    os_thread(motion_task, NULL, 70, -1);
    os_thread(mic_task, NULL, 0, -1);
    app_start_features();
    while (!stop) {
        app_watch();
        os_sleep(0.2);
    }

    os_lock(&d.lock);
    arb_estop(SRC_NONE, os_now());
    os_unlock(&d.lock);
    os_sleep(0.05);
    audio_close();
    printf("doitduck: torque off, exit\n");
    return restart ? 75 : 0; /* 75: the autostart script (S40app) starts the program again */
}
