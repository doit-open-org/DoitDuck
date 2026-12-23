/*
 * Flash work from any task. Writing or erasing the flash, and mapping or unmapping a region of it (an OTA reads
 * otadata and checks an image that way), may turn the cache off, and then a stack in PSRAM cannot be used: IDF
 * asserts. All of it (NVS, LittleFS, OTA, esp_partition) ends in the five functions wrapped here; called on a stack
 * in PSRAM, one is done by writer, a task with its stack in internal RAM at the caller's priority, while the caller
 * waits. So the other tasks' stacks can be in PSRAM.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_flash.h"
#include "esp_memory_utils.h"
#include "esp_mmu_map.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

esp_err_t __real_esp_flash_write(esp_flash_t *chip, const void *buffer, uint32_t address, uint32_t length);
esp_err_t __real_esp_flash_write_encrypted(esp_flash_t *chip, uint32_t address, const void *buffer, uint32_t length);
esp_err_t __real_esp_flash_erase_region(esp_flash_t *chip, uint32_t start, uint32_t len);
esp_err_t __real_esp_mmu_map(esp_paddr_t paddr_start, size_t size, mmu_target_t target, mmu_mem_caps_t caps, int flags,
                             void **out_ptr);
esp_err_t __real_esp_mmu_unmap(void *ptr);

/* One of the five, with its arguments. */
struct call {
    enum { WRITE, WRITE_ENCRYPTED, ERASE, MAP, UNMAP } op;
    esp_flash_t *chip;
    const void *buffer;
    uint32_t address, length;
    esp_paddr_t paddr;
    size_t size;
    mmu_target_t target;
    mmu_mem_caps_t caps;
    int flags;
    void **out;
};

static esp_err_t run(const struct call *c)
{
    switch (c->op) {
    case WRITE: return __real_esp_flash_write(c->chip, c->buffer, c->address, c->length);
    case WRITE_ENCRYPTED: return __real_esp_flash_write_encrypted(c->chip, c->address, c->buffer, c->length);
    case ERASE: return __real_esp_flash_erase_region(c->chip, c->address, c->length);
    case MAP: return __real_esp_mmu_map(c->paddr, c->size, c->target, c->caps, c->flags, c->out);
    default: return __real_esp_mmu_unmap((void *)c->buffer);
    }
}

/* The one call in flight (guarded by lock), in internal RAM like the writer's stack. */
static struct call request;
static esp_err_t result;
static SemaphoreHandle_t lock, go, done;
static TaskHandle_t writer_task;
enum { NONE, STARTING, READY, FAILED };
static int state = NONE;

static void writer(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(go, portMAX_DELAY);
        result = run(&request);
        xSemaphoreGive(done);
    }
}

/* The writer, made on first need; false if it cannot be. */
static bool start(void)
{
    int now = NONE;
    if (__atomic_compare_exchange_n(&state, &now, STARTING, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        lock = xSemaphoreCreateMutex();
        go = xSemaphoreCreateBinary();
        done = xSemaphoreCreateBinary();
        const bool ok = lock && go && done &&
                        xTaskCreateWithCaps(writer, "flash_writer", 3072, NULL, 1, &writer_task,
                                            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) == pdPASS;
        __atomic_store_n(&state, ok ? READY : FAILED, __ATOMIC_RELEASE);
        return ok;
    }
    while ((now = __atomic_load_n(&state, __ATOMIC_ACQUIRE)) == STARTING) vTaskDelay(1); /* made by another task */
    return now == READY;
}

static esp_err_t call(const struct call *c)
{
    if (esp_task_stack_is_sane_cache_disabled() || xTaskGetSchedulerState() != taskSCHEDULER_RUNNING || !start())
        return run(c);
    xSemaphoreTake(lock, portMAX_DELAY);
    request = *c;
    vTaskPrioritySet(writer_task, uxTaskPriorityGet(NULL)); /* the caller's, as if it did it itself */
    xSemaphoreGive(go);
    xSemaphoreTake(done, portMAX_DELAY);
    const esp_err_t rc = result;
    xSemaphoreGive(lock);
    return rc;
}

esp_err_t __wrap_esp_flash_write(esp_flash_t *chip, const void *buffer, uint32_t address, uint32_t length)
{
    return call(&(struct call){.op = WRITE, .chip = chip, .buffer = buffer, .address = address, .length = length});
}

esp_err_t __wrap_esp_flash_write_encrypted(esp_flash_t *chip, uint32_t address, const void *buffer, uint32_t length)
{
    return call(&(struct call){.op = WRITE_ENCRYPTED, .chip = chip, .buffer = buffer, .address = address,
                               .length = length});
}

esp_err_t __wrap_esp_flash_erase_region(esp_flash_t *chip, uint32_t start, uint32_t len)
{
    return call(&(struct call){.op = ERASE, .chip = chip, .address = start, .length = len});
}

esp_err_t __wrap_esp_mmu_map(esp_paddr_t paddr_start, size_t size, mmu_target_t target, mmu_mem_caps_t caps, int flags,
                             void **out_ptr)
{
    return call(&(struct call){.op = MAP, .paddr = paddr_start, .size = size, .target = target, .caps = caps,
                               .flags = flags, .out = out_ptr});
}

esp_err_t __wrap_esp_mmu_unmap(void *ptr)
{
    return call(&(struct call){.op = UNMAP, .buffer = ptr});
}
