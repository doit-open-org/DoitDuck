#ifndef CV610_AUDIO_BOARD_H
#define CV610_AUDIO_BOARD_H

#include "audio.h"

struct audio_cfg {
    int mic_channel;         /* 0 = ADCL, 1 = ADCR */
    int mic_gain_db;
    int speaker_gain_db;     /* -121..6 */
};

/* Before the first use; the audio opens on first use. */
void audio_configure(const struct audio_cfg *cfg);
void audio_close(void);

#endif
