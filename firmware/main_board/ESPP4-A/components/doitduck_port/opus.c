#include "opus_codec.h"

#include <stdio.h>

#include "esp_opus_dec.h"
#include "esp_opus_enc.h"

static void *encoder, *decoder;

int opus_codec_encode(const int16_t *pcm, int samples, uint8_t *out, int size)
{
    if (!encoder) {
        esp_opus_enc_config_t cfg = {
            .sample_rate = 16000, .channel = 1, .bits_per_sample = 16,
            .bitrate = 16000, .frame_duration = ESP_OPUS_ENC_FRAME_DURATION_60_MS,
            .application_mode = ESP_OPUS_ENC_APPLICATION_VOIP, .complexity = 3, .enable_vbr = true,
        };
        const esp_audio_err_t rc = esp_opus_enc_open(&cfg, sizeof cfg, &encoder);
        if (rc != ESP_AUDIO_ERR_OK) {
            printf("xiaozhi: Opus encoder error %d\n", rc);
            return -1;
        }
    }
    esp_audio_enc_in_frame_t input = {.buffer = (uint8_t *)pcm, .len = samples * sizeof *pcm};
    esp_audio_enc_out_frame_t output = {.buffer = out, .len = size};
    return esp_opus_enc_process(encoder, &input, &output) == ESP_AUDIO_ERR_OK ? (int)output.encoded_bytes : -1;
}

int opus_codec_decode(const uint8_t *data, int len, int16_t *pcm, int samples)
{
    if (!decoder) {
        esp_opus_dec_cfg_t cfg = {
            .sample_rate = 16000, .channel = 1, .frame_duration = ESP_OPUS_DEC_FRAME_DURATION_60_MS,
        };
        const esp_audio_err_t rc = esp_opus_dec_open(&cfg, sizeof cfg, &decoder);
        if (rc != ESP_AUDIO_ERR_OK) {
            printf("xiaozhi: Opus decoder error %d\n", rc);
            return -1;
        }
    }
    esp_audio_dec_in_raw_t input = {
        .buffer = (uint8_t *)data, .len = len,
        .frame_recover = data ? ESP_AUDIO_DEC_RECOVERY_NONE : ESP_AUDIO_DEC_RECOVERY_PLC,
    };
    esp_audio_dec_out_frame_t output = {.buffer = (uint8_t *)pcm, .len = samples * sizeof *pcm};
    esp_audio_dec_info_t info;
    return esp_opus_dec_decode(decoder, &input, &output, &info) == ESP_AUDIO_ERR_OK ?
        (int)(output.decoded_size / sizeof *pcm) : -1;
}
