#include <stdlib.h>

#include "aic_random.h"
#include "bootloader_random.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mbedtls/version.h"
#if MBEDTLS_VERSION_MAJOR >= 4
#include "mbedtls/private/hmac_drbg.h"
#else
#include "mbedtls/hmac_drbg.h"
#endif
#include "mbedtls/platform_util.h"

static unsigned char s_seed[48];
static mbedtls_hmac_drbg_context s_drbg;
static SemaphoreHandle_t s_lock;

/* 在应用启动前采集熵，运行期间不占用 SAR ADC。 */
static void __attribute__((constructor)) aic_random_collect_seed(void)
{
    bootloader_random_enable();
    esp_fill_random(s_seed, sizeof(s_seed));
    bootloader_random_disable();
}

int aic_random_init(void)
{
    if (s_lock) {
        return 0;
    }
    SemaphoreHandle_t lock = xSemaphoreCreateMutex();
    if (!lock) {
        return -1;
    }
    mbedtls_hmac_drbg_init(&s_drbg);
    int ret = mbedtls_hmac_drbg_seed_buf(&s_drbg, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),
                                        s_seed, sizeof(s_seed));
    if (ret != 0) {
        mbedtls_hmac_drbg_free(&s_drbg);
        vSemaphoreDelete(lock);
        return ret;
    }
    mbedtls_platform_zeroize(s_seed, sizeof(s_seed));
    s_lock = lock;
    return 0;
}

int __wrap_os_get_random(unsigned char *buf, size_t len)
{
    if (!s_lock) {
        return -1;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int ret = 0;
    while (len > 0) {
        size_t chunk = len < MBEDTLS_HMAC_DRBG_MAX_REQUEST ? len : MBEDTLS_HMAC_DRBG_MAX_REQUEST;
        ret = mbedtls_hmac_drbg_random(&s_drbg, buf, chunk);
        if (ret != 0) {
            break;
        }
        buf += chunk;
        len -= chunk;
    }
    xSemaphoreGive(s_lock);
    return ret == 0 ? 0 : -1;
}

unsigned long __wrap_os_random(void)
{
    unsigned long value;
    if (__wrap_os_get_random((unsigned char *)&value, sizeof(value)) != 0) {
        abort();
    }
    return value;
}
