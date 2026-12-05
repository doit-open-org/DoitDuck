#include "app.h"

#include <stdio.h>

#include "api.h"
#include "calib.h"
#include "config.h"
#include "duck.h"
#include "event.h"
#include "feature.h"
#include "policies.h"
#include "sound.h"

static const struct feature **running;
static int nrunning;
const char *app_board_name;

void event_post(int ev, const char *text)
{
    sound_event(ev);
    for (int i = 0; i < nrunning; i++) {
        if (running[i]->on_event) running[i]->on_event(ev, text);
    }
}

void app_features(cJSON *r, const char *key)
{
    cJSON *a = cJSON_AddArrayToObject(r, key);
    for (int i = 0; i < nrunning; i++) cJSON_AddItemToArray(a, cJSON_CreateString(running[i]->name));
}

void app_status(cJSON *r)
{
    for (int i = 0; i < nrunning; i++) {
        if (running[i]->status) running[i]->status(cJSON_AddObjectToObject(r, running[i]->name));
    }
}

void app_audio(const int16_t *pcm, int n, void (*recognize)(const int16_t *, int))
{
    sound_tick();
    if (n == 0 || sound_muted()) return;
    if (recognize) recognize(pcm, n);
    for (int i = 0; i < nrunning; i++) {
        if (running[i]->on_audio) running[i]->on_audio(pcm, n);
    }
}

/* Events of the robot itself, which the core does not post: looked for five times a second. */
void app_watch(void)
{
    static int mode = -1, phase, skill = -1;
    static int low_alerted;
    os_lock(&d.lock);
    const int m = d.mode, p = d.phase, s = d.skill, on = d.enabled;
    const int mv = battery_voltage_mv(os_now());
    os_unlock(&d.lock);
    if (mode >= 0) {
        if (m == MODE_OFF && (mode == MODE_HOLD || mode == MODE_WALK)) event_post(EV_ESTOP, "");
        if (on && phase == PHASE_WALK && p != PHASE_WALK) event_post(EV_FALL, "");
        if (skill >= 0 && s < 0 && p == PHASE_WALK && m == mode) event_post(EV_SKILL_DONE, "");
    }
    /* A fresh recovery above the limit rearms the alert. */
    if (mv >= C.low_battery_mv + 200 && mv > 0) low_alerted = 0;
    if (!low_alerted && mv > 0 && mv < C.low_battery_mv && !sound_playing()) {
        low_alerted = 1;
        printf("battery: low (%d mV, limit %d mV)\n", mv, C.low_battery_mv);
        event_post(EV_LOW_BATTERY, "");
    }
    calib_watch();
    mode = m;
    phase = p;
    skill = s;
}

int app_init(const char *board, const char *robot)
{
    app_board_name = board;
    if (config_load_robot(robot) != 0) return -1;
    duck_init();
    calib_load();
    sound_init();
    policies_load();
    api_register(POLICY_METHODS, NPOLICY_METHODS);
    api_register(SOUND_METHODS, NSOUND_METHODS);
    api_register(CALIB_METHODS, NCALIB_METHODS);
    return 0;
}

void app_configure_features(const struct feature **features)
{
    running = features;
    for (int i = 0; features[i]; i++) {
        const struct feature *f = features[i];
        if (f->configure(config_section(f->name)) != 0) {
            printf("%s: not started\n", f->name);
            continue;
        }
        api_register(f->methods, f->nmethods);
        running[nrunning++] = f;
    }
}

void app_start_features(void)
{
    for (int i = 0; i < nrunning; i++) {
        if (running[i]->start) running[i]->start();
    }
}
