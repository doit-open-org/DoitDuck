#include "audio.h"
#include "board_port.h"
#include "osal.h"

#include <stdio.h>
#include <string.h>

#include "driver/i2c_master.h"
#include "driver/i2s_tdm.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define RATE 16000
#define CLIP_SAMPLES (3 * RATE)
#define FRAME 160
#define SPEECH_SAMPLES (RATE * 480 / 1000)
#define SPEECH_PREFILL (RATE * 120 / 1000)

static esp_codec_dev_handle_t codec_dev;
static TaskHandle_t speaker;
static os_mutex_t playback_lock = OS_MUTEX_INIT;
static int16_t *clip, *speech;
static int clip_size, clip_offset;
static int speech_read, speech_write, speech_queued;
static double speech_queued_at;
static int writing_speech;
static double dma_tail_s, speech_dma_until;
static unsigned playback_generation;

static int write_frame(const int16_t *pcm, int n)
{
    int16_t stereo[2 * FRAME];
    for (int i = 0; i < n; i++) {
        stereo[2 * i] = pcm[i];
        stereo[2 * i + 1] = pcm[i];
    }
    const int status = esp_codec_dev_write(codec_dev, stereo, n * 2 * sizeof *stereo);
    return status == ESP_CODEC_DEV_OK ? 0 : -1;
}

static void speaker_task(void *arg)
{
    (void)arg;
    bool streaming = false;
    unsigned generation = 0;
    for (;;) {
        int16_t pcm[FRAME];
        int n = 0;
        TickType_t wait = portMAX_DELAY;
        os_lock(&playback_lock);
        if (generation != playback_generation) {
            generation = playback_generation;
            streaming = false;
        }
        if (speech_queued) {
            const double remaining = 0.12 - (os_now() - speech_queued_at);
            if (streaming || speech_queued >= SPEECH_PREFILL || remaining <= 0) {
                n = speech_queued < FRAME ? speech_queued : FRAME;
                if (n > SPEECH_SAMPLES - speech_read) n = SPEECH_SAMPLES - speech_read;
                memcpy(pcm, speech + speech_read, n * sizeof *pcm);
                speech_read = (speech_read + n) % SPEECH_SAMPLES;
                speech_queued -= n;
                streaming = true;
            } else {
                wait = pdMS_TO_TICKS((unsigned)(remaining * 1000)) + 1;
            }
        } else {
            streaming = false;
            n = clip_size - clip_offset;
            if (n > FRAME) n = FRAME;
            memcpy(pcm, clip + clip_offset, n * sizeof *pcm);
            clip_offset += n;
        }
        writing_speech = streaming && n;
        const int speech_frame = writing_speech;
        os_unlock(&playback_lock);
        if (n) {
            const int written = write_frame(pcm, n) == 0;
            if (speech_frame) {
                os_lock(&playback_lock);
                if (written && generation == playback_generation)
                    speech_dma_until = os_now() + dma_tail_s;
                writing_speech = 0;
                os_unlock(&playback_lock);
            }
        } else {
            ulTaskNotifyTake(pdTRUE, wait);
        }
    }
}

int audio_start(void)
{
    const i2c_master_bus_config_t i2c_config = {
        .i2c_port = I2C_NUM_0, .sda_io_num = 28, .scl_io_num = 25,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7, .flags.enable_internal_pullup = 1,
    };
    i2c_master_bus_handle_t bus;
    i2s_chan_handle_t tx, rx;
    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    dma_tail_s = (double)chan.dma_desc_num * chan.dma_frame_num / RATE;
    chan.auto_clear_after_cb = true;
    const i2s_tdm_config_t format = {
        .clk_cfg = I2S_TDM_CLK_DEFAULT_CONFIG(RATE),
        .slot_cfg = I2S_TDM_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO,
                                                       I2S_TDM_SLOT0 | I2S_TDM_SLOT1),
        .gpio_cfg = {.mclk = 26, .bclk = 27, .ws = 30, .dout = 31, .din = 29},
    };
    if (i2c_new_master_bus(&i2c_config, &bus) != ESP_OK ||
        i2s_new_channel(&chan, &tx, &rx) != ESP_OK ||
        i2s_channel_init_tdm_mode(tx, &format) != ESP_OK ||
        i2s_channel_init_tdm_mode(rx, &format) != ESP_OK) return -1;

    audio_codec_i2c_cfg_t i2c = {.bus_handle = bus, .addr = ES8311_CODEC_DEFAULT_ADDR};
    audio_codec_i2s_cfg_t i2s = {.port = I2S_NUM_0, .rx_handle = rx, .tx_handle = tx};
    const audio_codec_ctrl_if_t *ctrl = audio_codec_new_i2c_ctrl(&i2c);
    const audio_codec_data_if_t *data = audio_codec_new_i2s_data(&i2s);
    if (!ctrl || !data) return -1;
    es8311_codec_cfg_t chip = {.ctrl_if = ctrl, .codec_mode = ESP_CODEC_DEV_WORK_MODE_BOTH,
                              .pa_pin = -1, .use_mclk = true};
    const audio_codec_if_t *codec = es8311_codec_new(&chip);
    if (!codec) return -1;
    esp_codec_dev_cfg_t cfg = {.dev_type = ESP_CODEC_DEV_TYPE_IN_OUT, .codec_if = codec, .data_if = data};
    esp_codec_dev_handle_t handle = esp_codec_dev_new(&cfg);
    esp_codec_dev_sample_info_t samples = {.sample_rate = RATE, .bits_per_sample = 16,
                                          .channel = 2, .channel_mask = 3};
    if (!handle || esp_codec_dev_open(handle, &samples) != ESP_CODEC_DEV_OK) return -1;
    esp_codec_dev_set_out_vol(handle, 70);
    esp_codec_dev_set_in_gain(handle, 30);
    clip = heap_caps_malloc((CLIP_SAMPLES + SPEECH_SAMPLES) * sizeof *clip, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!clip) return -1;
    speech = clip + CLIP_SAMPLES;
    codec_dev = handle;
    return xTaskCreate(speaker_task, "speaker", 4096, NULL, 5, &speaker) == pdPASS ? 0 : -1;
}

int audio_read(int16_t *pcm, int n)
{
    int16_t stereo[2 * FRAME];
    if (!codec_dev) return -1;
    if (n > FRAME) n = FRAME;
    if (esp_codec_dev_read(codec_dev, stereo, n * 2 * sizeof *stereo) != ESP_CODEC_DEV_OK) return -1;
    for (int i = 0; i < n; i++) pcm[i] = stereo[2 * i];
    return n;
}

int audio_play(const int16_t *pcm, int n, int rate)
{
    if (!speaker || rate != RATE || n < 0 || n > CLIP_SAMPLES) return -1;
    os_lock(&playback_lock);
    memcpy(clip, pcm, n * sizeof *clip);
    clip_size = n;
    clip_offset = 0;
    os_unlock(&playback_lock);
    xTaskNotifyGive(speaker);
    return 0;
}

int audio_stream(const int16_t *pcm, int n)
{
    if (!speaker) return -1;
    os_lock(&playback_lock);
    const unsigned generation = playback_generation;
    while (n > 0) {
        if (generation != playback_generation) break;
        int chunk = SPEECH_SAMPLES - speech_queued;
        if (!chunk) {
            os_unlock(&playback_lock);
            os_sleep(FRAME / (double)RATE);
            os_lock(&playback_lock);
            continue;
        }
        if (chunk > SPEECH_SAMPLES - speech_write) chunk = SPEECH_SAMPLES - speech_write;
        if (chunk > n) chunk = n;
        if (!speech_queued) speech_queued_at = os_now();
        clip_size = clip_offset = 0;
        memcpy(speech + speech_write, pcm, chunk * sizeof *pcm);
        speech_write = (speech_write + chunk) % SPEECH_SAMPLES;
        speech_queued += chunk;
        xTaskNotifyGive(speaker);
        pcm += chunk;
        n -= chunk;
    }
    os_unlock(&playback_lock);
    return n ? -1 : 0;
}

int audio_speech_pending(void)
{
    os_lock(&playback_lock);
    const int pending = speech_queued || writing_speech || os_now() < speech_dma_until;
    os_unlock(&playback_lock);
    return pending;
}

void audio_flush(void)
{
    os_lock(&playback_lock);
    clip_size = clip_offset = 0;
    speech_read = speech_write = speech_queued = 0;
    speech_dma_until = 0;
    playback_generation++;
    os_unlock(&playback_lock);
    if (speaker) xTaskNotifyGive(speaker);
}
