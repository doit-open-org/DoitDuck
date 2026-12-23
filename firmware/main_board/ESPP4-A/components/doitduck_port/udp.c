#define MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS

#include "net.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "mbedtls/net_sockets.h"
#include "mbedtls/private/aes.h"
#include "osal.h"

#define HEADER_SIZE 16
#define AUDIO_MAX 1500

static mbedtls_net_context udp;
static mbedtls_aes_context aes;
static os_mutex_t lock = OS_MUTEX_INIT;
static atomic_bool running, stopping;
static uint8_t nonce[HEADER_SIZE];
static uint32_t sent;
static double started;
static void (*receive_audio)(const uint8_t *, size_t);

static int crypt_audio(uint8_t *packet, size_t len)
{
    uint8_t counter[HEADER_SIZE], block[HEADER_SIZE];
    size_t offset = 0;
    memcpy(counter, packet, sizeof counter);
    uint8_t *audio = packet + HEADER_SIZE;
    return mbedtls_aes_crypt_ctr(&aes, len, &offset, counter, block, audio, audio);
}

static void reader(void *arg)
{
    (void)arg;
    uint8_t packet[HEADER_SIZE + AUDIO_MAX];
    uint32_t last = 0;
    while (!atomic_load(&stopping)) {
        const int bytes = mbedtls_net_recv_timeout(&udp, packet, sizeof packet, 100);
        if (bytes <= HEADER_SIZE || packet[0] != 1) continue;
        const size_t len = (size_t)packet[2] << 8 | packet[3];
        if (len != (size_t)bytes - HEADER_SIZE) continue;
        const uint32_t seq = (uint32_t)packet[12] << 24 | (uint32_t)packet[13] << 16 |
                             (uint32_t)packet[14] << 8 | packet[15];
        if (seq <= last) continue;
        os_lock(&lock);
        const int rc = crypt_audio(packet, len);
        os_unlock(&lock);
        if (rc != 0) continue;
        for (uint32_t missing = last + 1; last && missing < seq && seq - missing <= 3; missing++)
            receive_audio(NULL, 0);
        last = seq;
        receive_audio(packet + HEADER_SIZE, len);
    }
    os_lock(&lock);
    mbedtls_aes_free(&aes);
    mbedtls_net_free(&udp);
    atomic_store(&running, false);
    os_unlock(&lock);
}

int net_udp_open(const char *host, int port, const uint8_t key[16], const uint8_t header[16],
                 void (*receive)(const uint8_t *, size_t))
{
    net_udp_close();
    os_lock(&lock);
    if (atomic_load(&running)) {
        os_unlock(&lock);
        return -1;
    }
    char service[8];
    snprintf(service, sizeof service, "%d", port);
    mbedtls_net_init(&udp);
    mbedtls_aes_init(&aes);
    int rc = mbedtls_net_connect(&udp, host, service, MBEDTLS_NET_PROTO_UDP);
    if (!rc) rc = mbedtls_aes_setkey_enc(&aes, key, 128);
    if (!rc) {
        memcpy(nonce, header, sizeof nonce);
        sent = 0;
        started = os_now();
        receive_audio = receive;
        atomic_store(&stopping, false);
        atomic_store(&running, true);
        rc = os_thread(reader, NULL, 0, -1);
    }
    if (rc != 0) {
        atomic_store(&running, false);
        mbedtls_aes_free(&aes);
        mbedtls_net_free(&udp);
        printf("xiaozhi: UDP open error %d\n", rc);
    }
    os_unlock(&lock);
    return rc ? -1 : 0;
}

int net_udp_send(const uint8_t *data, size_t len)
{
    if (len > AUDIO_MAX) return -1;
    os_lock(&lock);
    if (!atomic_load(&running) || atomic_load(&stopping)) {
        os_unlock(&lock);
        return -1;
    }
    uint8_t packet[HEADER_SIZE + AUDIO_MAX];
    memcpy(packet, nonce, sizeof nonce);
    packet[2] = len >> 8;
    packet[3] = len;
    const uint32_t timestamp = (uint32_t)((os_now() - started) * 1000), seq = ++sent;
    for (int i = 0; i < 4; i++) {
        packet[8 + i] = timestamp >> (24 - 8 * i);
        packet[12 + i] = seq >> (24 - 8 * i);
    }
    memcpy(packet + HEADER_SIZE, data, len);
    const int rc = crypt_audio(packet, len) ? -1 : mbedtls_net_send(&udp, packet, HEADER_SIZE + len);
    os_unlock(&lock);
    return rc == (int)(HEADER_SIZE + len) ? 0 : -1;
}

void net_udp_close(void)
{
    os_lock(&lock);
    atomic_store(&stopping, true);
    os_unlock(&lock);
    while (atomic_load(&running)) os_sleep(0.01);
}
