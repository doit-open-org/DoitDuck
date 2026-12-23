#include "device.h"

#include "esp_random.h"
#include "p4_wireless.h"

int device_random(void *data, size_t size)
{
    esp_fill_random(data, size);
    return 0;
}

void device_announce_id(const char *id)
{
    (void)id;
}

int device_temperature(int *degrees_c)
{
    int32_t temperature;
    if (p4_wireless_get_temperature(&temperature) != ESP_OK) return -1;
    *degrees_c = temperature;
    return 0;
}
