#include <stdio.h>
#include <stdlib.h>

#include "audio.h"
#include "board_port.h"
#include "config.h"
#include "services.h"
#include "esp_afe_sr_models.h"
#include "esp_heap_caps.h"
#include "esp_mn_models.h"
#include "esp_mn_speech_commands.h"
#include "model_path.h"
#include "osal.h"
#include "sound.h"
#include "voice.h"

static const esp_afe_sr_iface_t *afe;
static esp_afe_sr_data_t *frontend;
static const esp_mn_iface_t *mn;
static model_iface_data_t *engine;
static const char pairing[] = "开始配网";
static double window = 8, pairing_until;
static int16_t *chunk;
static int chunk_size, used;

static int setup(void)
{
    /* Load ESP-SR models from LittleFS into PSRAM so flash stays unmapped during OTA and LittleFS writes. */
    FILE *f = fopen(ASSETS "/models/srmodels.bin", "rb");
    if (!f) return -1;
    long len = -1;
    if (fseek(f, 0, SEEK_END) == 0) len = ftell(f);
    rewind(f);
    void *model_data = len > 0 ? heap_caps_malloc((size_t)len, MALLOC_CAP_SPIRAM) : NULL;
    const size_t nread = model_data ? fread(model_data, 1, (size_t)len, f) : 0;
    fclose(f);
    if (!model_data || nread != (size_t)len) {
        free(model_data);
        return -1;
    }
    srmodel_list_t *models = srmodel_load(model_data);
    if (!models) {
        free(model_data);
        return -1;
    }
    char *wake_model = esp_srmodel_filter(models, ESP_WN_PREFIX, NULL);
    if (!wake_model) return -1;
    afe_config_t *cfg = afe_config_init("M", models, AFE_TYPE_SR, AFE_MODE_LOW_COST);
    if (!cfg) return -1;
    cfg->wakenet_model_name = wake_model;
    cfg->aec_init = false;
    cfg->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
    cfg->afe_perferred_core = 1;
    afe = esp_afe_handle_from_config(cfg);
    if (afe) frontend = afe->create_from_config(cfg);
    afe_config_free(cfg);
    if (!frontend) return -1;
    chunk_size = afe->get_feed_chunksize(frontend);
    chunk = malloc(chunk_size * sizeof *chunk);
    if (!chunk) return -1;

    const cJSON *seconds = cJSON_GetObjectItemCaseSensitive(config_section("voice"), "window_s");
    if (cJSON_IsNumber(seconds)) window = seconds->valuedouble;
    char *command_model = esp_srmodel_filter(models, ESP_MN_PREFIX, ESP_MN_CHINESE);
    if (command_model) mn = esp_mn_handle_from_name(command_model);
    model_iface_data_t *candidate = mn ? mn->create(command_model, window * 1000) : NULL;
    const char pinyin[] = "kai shi pei wang";
    if (candidate && afe->get_fetch_chunksize(frontend) == mn->get_samp_chunksize(candidate) &&
        esp_mn_commands_alloc(mn, candidate) == ESP_OK && esp_mn_commands_add(1, pinyin) == ESP_OK) {
        const esp_mn_error_t *rejected = esp_mn_commands_update();
        if (!rejected || !rejected->num) {
            engine = candidate;
            printf("voice: local command %s [%s]\n", pairing, pinyin);
            return 0;
        }
    }
    if (candidate) mn->destroy(candidate);
    printf("voice: offline pairing command unavailable\n");
    return 0;
}

void voice_audio(const int16_t *pcm, int n)
{
    static int tried, ready;
    static double speaker_quiet_at;
    if (!voice_listening()) return;
    if (!tried) {
        tried = 1;
        ready = setup() == 0;
        voice_engine(ready, 0);
        if (!ready) printf("DoitDuck: ESP-SR initialization failed\n");
    }
    if (!ready) return;
    const double now = os_now();
    if (sound_playing() || audio_speech_pending()) {
        speaker_quiet_at = now + 0.15;
        return;
    }
    if (speaker_quiet_at) {
        if (now < speaker_quiet_at) return;
        speaker_quiet_at = 0;
        used = 0;
        afe->reset_buffer(frontend);
        if (engine && pairing_until > now) mn->clean(engine);
    }
    for (int i = 0; i < n; i++) {
        chunk[used++] = pcm[i];
        if (used != chunk_size) continue;
        used = 0;
        afe->feed(frontend, chunk);
        afe_fetch_result_t *frame = afe->fetch_with_delay(frontend, 0);
        if (!frame || frame->ret_value != ESP_OK) continue;
        if (frame->wakeup_state == WAKENET_DETECTED) {
            if (engine) {
                mn->clean(engine);
                pairing_until = now + window;
            }
            voice_result(VOICE_WAKE, "小鸭小鸭", 0);
        } else if (engine && now < pairing_until && mn->detect(engine, frame->data) == ESP_MN_STATE_DETECTED) {
            const esp_mn_results_t *result = mn->get_results(engine);
            if (result && result->num && result->command_id[0] == 1) {
                pairing_until = 0;
                voice_result(VOICE_COMMAND, pairing, result->prob[0]);
            } else {
                mn->clean(engine);
            }
        }
    }
}
