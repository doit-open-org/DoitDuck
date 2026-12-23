#ifndef DOITDUCK_VL53L5CX_PLATFORM_H
#define DOITDUCK_VL53L5CX_PLATFORM_H

#include <stdint.h>
#include <string.h>
#include "driver/i2c_master.h"

typedef struct {
    uint16_t address;
    i2c_master_dev_handle_t i2c;
} VL53L5CX_Platform;

#define VL53L5CX_NB_TARGET_PER_ZONE 1U
#define VL53L5CX_DISABLE_AMBIENT_PER_SPAD
#define VL53L5CX_DISABLE_NB_SPADS_ENABLED
#define VL53L5CX_DISABLE_SIGNAL_PER_SPAD
#define VL53L5CX_DISABLE_RANGE_SIGMA_MM
#define VL53L5CX_DISABLE_REFLECTANCE_PERCENT
#define VL53L5CX_DISABLE_MOTION_INDICATOR

uint8_t RdByte(VL53L5CX_Platform *p, uint16_t reg, uint8_t *value);
uint8_t WrByte(VL53L5CX_Platform *p, uint16_t reg, uint8_t value);
uint8_t RdMulti(VL53L5CX_Platform *p, uint16_t reg, uint8_t *values, uint32_t count);
uint8_t WrMulti(VL53L5CX_Platform *p, uint16_t reg, uint8_t *values, uint32_t count);
uint8_t WaitMs(VL53L5CX_Platform *p, uint32_t ms);
void SwapBuffer(uint8_t *buffer, uint16_t size);

#endif
