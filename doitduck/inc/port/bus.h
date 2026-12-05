#ifndef BUS_H
#define BUS_H

/*
 * The servo bus: 1 Mbps 8N1 half duplex, also carrying the IMU board.
 * Implementations: linux_uart.c (a UART, with an optional GPIO for the bus
 * buffer's send direction), none.c (no bus, for a PC).
 */
#include <stdint.h>

void bus_write(const uint8_t *buf, int len);
int bus_read(uint8_t *buf, int size, double timeout); /* bytes read, 0 on timeout */
void bus_flush_input(void);

#endif
