#ifndef CV610_BUS_BOARD_H
#define CV610_BUS_BOARD_H

#include "bus.h"

struct bus_cfg {
    char device[64];         /* empty: no servo bus, for running on a PC */
    int npinmux;
    uint32_t pinmux[8][2];   /* register address, value: routes the board's pins (the bus UART, the ToF's I2C) */
    uint32_t tx_enable_base; /* PL061 GPIO controller driving the bus buffer's TX enable (low = send) */
    int tx_enable_pin;       /* its bit, or -1: a buffer that switches by itself */
};

int bus_open(const struct bus_cfg *cfg);            /* 0 on success */

#endif
