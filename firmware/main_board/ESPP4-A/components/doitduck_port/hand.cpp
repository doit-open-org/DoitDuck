/* hand.h with esp-dl: the hand detector finds the hands in the small RGB picture, the classifier reads each one. */
#include <stdio.h>

#include "esp_heap_caps.h"
#include "hand_detect.hpp"
#include "hand_gesture_recognition.hpp"

extern "C" {
#include "board_port.h"
#include "hand.h"
}

#define MODELS ASSETS "/models/"

static const char *const FILES[] = {
    MODELS "espdet_pico_224_224_hand.espdl",
    MODELS "mobilenetv2_0_5_128_128_gesture.espdl",
};

static HandDetect *detector;
static HandGestureCls *classifier;

int hand_open(void)
{
    for (const char *file : FILES) {
        FILE *f = fopen(file, "rb");
        if (!f) {
            printf("hand: no %s\n", file);
            return -1;
        }
        fclose(f);
    }
    /* Loaded now, not while the microphone reads its own models from the same file system. esp-dl's many small
     * objects go to PSRAM: every flash read into PSRAM (LittleFS) looks through the internal heap for a bounce
     * buffer, slower with each block there. */
    heap_caps_malloc_extmem_enable(0);
    detector = new HandDetect(HandDetect::ESPDET_PICO_224_224_HAND, false);
    classifier = new HandGestureCls(HandGestureCls::MOBILENETV2_0_5_S8_V1, false);
    heap_caps_malloc_extmem_enable(CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL);
    return 0;
}

int hand_read(struct hand *hands, int max)
{
    const uint8_t *rgb;
    int width, height;
    if (camera_rgb(&rgb, &width, &height) != 0) return -1;
    const dl::image::img_t img = {(void *)rgb, (uint16_t)width, (uint16_t)height, dl::image::DL_IMAGE_PIX_TYPE_BGR888};
    int n = 0;
    for (auto &found : detector->run(img)) {
        if (n == max) break;
        found.limit_box(width, height);
        const std::vector<int> &box = found.box;
        if (box[2] <= box[0] || box[3] <= box[1]) continue;
        const auto signs = classifier->run_crop(img, box);
        if (signs.empty()) continue;
        hands[n++] = (struct hand){(float)box[0] / width, (float)box[1] / height, (float)box[2] / width,
                                   (float)box[3] / height, signs[0].cat_name};
    }
    return n;
}
