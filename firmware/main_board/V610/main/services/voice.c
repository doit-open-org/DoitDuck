#include <stdio.h>

#include "api.h"
#include "asr.h"
#include "config.h"
#include "voice.h"

static int open_engine(void)
{
    static char wake[VOICE_MAX_WAKE][32], commands[VOICE_MAX_COMMANDS][32];
    static char models[VOICE_MAX_COMMANDS][32], wake_model[32];
    static const char *wake_list[VOICE_MAX_WAKE], *command_list[VOICE_MAX_COMMANDS], *model_list[VOICE_MAX_COMMANDS];
    const cJSON *section = config_section("voice");
    const cJSON *e;
    int nwake = 0, ncommands = 0;
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(section, "wake_words")) {
        if (nwake == VOICE_MAX_WAKE || !cJSON_IsString(e)) continue;
        snprintf(wake[nwake], sizeof wake[nwake], "%s", e->valuestring);
        wake_list[nwake] = wake[nwake];
        nwake++;
    }
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(section, "commands")) {
        const char *words = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(e, "words"));
        const char *method = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(e, "call"));
        if (ncommands == VOICE_MAX_COMMANDS || !words || !*words || !method || !*method) continue;
        const char *model = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(e, "model"));
        snprintf(commands[ncommands], sizeof commands[ncommands], "%s", words);
        command_list[ncommands] = commands[ncommands];
        if (model && *model) {
            snprintf(models[ncommands], sizeof models[ncommands], "%s", model);
            model_list[ncommands] = models[ncommands];
        }
        ncommands++;
    }
    const char *model = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(section, "wake_model"));
    if (model) snprintf(wake_model, sizeof wake_model, "%s", model);
    const cJSON *wake_threshold = cJSON_GetObjectItemCaseSensitive(section, "wake_threshold");
    const cJSON *command_threshold = cJSON_GetObjectItemCaseSensitive(section, "command_threshold");
    const cJSON *window = cJSON_GetObjectItemCaseSensitive(section, "window_s");
    const struct asr_cfg cfg = {
        .wake = wake_list, .nwake = nwake, .wake_model = *wake_model ? wake_model : NULL,
        .commands = command_list, .command_models = model_list, .ncommands = ncommands,
        .wake_threshold = cJSON_IsNumber(wake_threshold) ? (float)wake_threshold->valuedouble : 0.79f,
        .command_threshold = cJSON_IsNumber(command_threshold) ? (float)command_threshold->valuedouble : 0.80f,
        .window_s = cJSON_IsNumber(window) ? window->valuedouble : 10,
    };
    return asr_open(&cfg);
}

void cv610_voice_audio(const int16_t *pcm, int n)
{
    static int tried, ready;
    if (!voice_listening()) return;
    /* The NPU model runs on the same thread that opened it. */
    if (!tried) {
        tried = 1;
        ready = open_engine() == 0;
        voice_engine(ready, ready && (asr_caps() & ASR_CAP_COMMAND));
        if (!ready) printf("voice: no recognition engine; voice.command still simulates words\n");
    }
    if (!ready) return;
    if (api_moving()) asr_touch();
    char words[64];
    float score = 0;
    switch (asr_feed(pcm, n, words, sizeof words, &score)) {
    case ASR_WAKE: voice_result(VOICE_WAKE, words, score); break;
    case ASR_COMMAND: voice_result(VOICE_COMMAND, words, score); break;
    case ASR_TIMEOUT: voice_result(VOICE_TIMEOUT, NULL, 0); break;
    }
}
