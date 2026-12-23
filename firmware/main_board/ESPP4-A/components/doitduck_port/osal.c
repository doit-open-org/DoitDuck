#include "osal.h"

#include <stdio.h>
#include <stdlib.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"

double os_now(void)
{
    return esp_timer_get_time() * 1e-6;
}

void os_sleep_until(double deadline)
{
    double remaining;
    while ((remaining = deadline - os_now()) > 0)
        vTaskDelay((TickType_t)(remaining * configTICK_RATE_HZ) + 1);
}

void os_sleep(double seconds)
{
    os_sleep_until(os_now() + seconds);
}

struct start {
    void (*fn)(void *);
    void *arg;
};

static void run(void *arg)
{
    struct start task = *(struct start *)arg;
    free(arg);
    task.fn(task.arg);
    vTaskDeleteWithCaps(NULL);
}

int os_thread(void (*fn)(void *), void *arg, int prio, int core)
{
    struct start *task = malloc(sizeof *task);
    if (!task) return -1;
    *task = (struct start){fn, arg};
    /* The control loops' stacks in internal RAM, steady; the others' in PSRAM (flash.c lets them write the flash). */
    const int caps = prio >= 50 ? MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT : MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    const int stack = prio >= 70 ? 6144 : prio > 0 ? 8192 : 16384;
    if (xTaskCreatePinnedToCoreWithCaps(run, "doitduck", stack,
                                     task, prio > 0 ? 6 + prio / 10 : 4, NULL,
                                     core < 0 ? tskNO_AFFINITY : core, caps) == pdPASS) return 0;
    free(task);
    return -1;
}

void os_lock(os_mutex_t *mutex)
{
    pthread_mutex_lock(mutex);
}

void os_unlock(os_mutex_t *mutex)
{
    pthread_mutex_unlock(mutex);
}

int os_device_id(char id[18])
{
    uint8_t mac[6];
    if (esp_wifi_get_mac(WIFI_IF_STA, mac) != ESP_OK) {
        id[0] = 0;
        return -1;
    }
    snprintf(id, 18, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return 0;
}
