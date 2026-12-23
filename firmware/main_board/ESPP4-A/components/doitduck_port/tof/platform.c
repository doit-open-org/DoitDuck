#include "platform.h"
#include "osal.h"

uint8_t RdMulti(VL53L5CX_Platform *p, uint16_t reg, uint8_t *values, uint32_t count)
{
    const uint8_t addr[] = {reg >> 8, reg};
    return i2c_master_transmit_receive(p->i2c, addr, sizeof addr, values, count, 50) != ESP_OK;
}

uint8_t WrMulti(VL53L5CX_Platform *p, uint16_t reg, uint8_t *values, uint32_t count)
{
    uint8_t packet[258];
    for (uint32_t i = 0; i < count;) {
        const uint32_t n = count - i < 256 ? count - i : 256;
        packet[0] = (reg + i) >> 8;
        packet[1] = reg + i;
        memcpy(packet + 2, values + i, n);
        if (i2c_master_transmit(p->i2c, packet, n + 2, 50) != ESP_OK) return 1;
        i += n;
    }
    return 0;
}

uint8_t RdByte(VL53L5CX_Platform *p, uint16_t reg, uint8_t *value)
{
    return RdMulti(p, reg, value, 1);
}

uint8_t WrByte(VL53L5CX_Platform *p, uint16_t reg, uint8_t value)
{
    return WrMulti(p, reg, &value, 1);
}

uint8_t WaitMs(VL53L5CX_Platform *p, uint32_t ms)
{
    (void)p;
    os_sleep(ms / 1000.0);
    return 0;
}

void SwapBuffer(uint8_t *buffer, uint16_t size)
{
    for (int i = 0; i + 3 < size; i += 4) {
        uint32_t w;
        memcpy(&w, buffer + i, sizeof w);
        w = __builtin_bswap32(w);
        memcpy(buffer + i, &w, sizeof w);
    }
}
