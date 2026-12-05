#ifndef CV610_BOARD_H
#define CV610_BOARD_H

#include "audio_board.h"
#include "bus_board.h"

struct board_cfg {
    char name[32];
    char robot[32];          /* robots/<robot>.json */
    struct bus_cfg bus;
    int http_port;
    struct audio_cfg audio;
};

extern struct board_cfg B;

void config_load_board(void);

#endif
