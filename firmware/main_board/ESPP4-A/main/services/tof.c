#include "duck.h"
#include "feature.h"
#include "sound.h"
#include "tof.h"
#include "vl53l5cx_api.h"

static VL53L5CX_Configuration sensor;

static int configure(const cJSON *cfg)
{
    (void)cfg;
    const i2c_master_bus_config_t pins = {
        .i2c_port = I2C_NUM_1, .sda_io_num = 48, .scl_io_num = 47, .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7, .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus;
    if (i2c_new_master_bus(&pins, &bus) != ESP_OK) return -1;
    const i2c_device_config_t device = {.dev_addr_length = I2C_ADDR_BIT_LEN_7,
         .device_address = VL53L5CX_DEFAULT_I2C_ADDRESS >> 1, .scl_speed_hz = 400000};
    sensor.platform.address = VL53L5CX_DEFAULT_I2C_ADDRESS;
    if (i2c_master_bus_add_device(bus, &device, &sensor.platform.i2c) == ESP_OK) return 0;
    i2c_del_master_bus(bus);
    return -1;
}

static void sample(void *arg)
{
    (void)arg;
    static VL53L5CX_ResultsData frame;
    for (;;) {
        os_lock(&d.lock);
        const int at_rest = !d.enabled;
        os_unlock(&d.lock);
        uint8_t alive = 0;
        if (at_rest && !sound_playing() && vl53l5cx_is_alive(&sensor, &alive) == 0 && alive &&
            vl53l5cx_init(&sensor) == 0 && vl53l5cx_set_resolution(&sensor, VL53L5CX_RESOLUTION_8X8) == 0 &&
            vl53l5cx_set_ranging_frequency_hz(&sensor, 10) == 0 && vl53l5cx_start_ranging(&sensor) == 0) {
            double last = os_now();
            while (os_now() - last < 1) {
                uint8_t ready;
                if (vl53l5cx_check_data_ready(&sensor, &ready) != 0) break;
                if (ready) {
                    if (vl53l5cx_get_ranging_data(&sensor, &frame) != 0) break;
                    tof_frame(frame.distance_mm, frame.target_status, frame.nb_target_detected);
                    last = os_now();
                }
                os_sleep(0.01);
            }
            tof_offline();
        }
        os_sleep(2);
    }
}

static void start(void)
{
    os_thread(sample, NULL, 0, 1);
}

const struct feature tof_feature = {
    .name = "tof", .configure = configure, .start = start, .status = tof_status,
};
