#include "board_port.h"
#include "storage.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_littlefs.h"

int storage_start(void)
{
    const esp_vfs_littlefs_conf_t storage = {.base_path = STORAGE, .partition_label = "storage"};
    if (esp_vfs_littlefs_register(&storage) != ESP_OK) return -1;
    if (mkdir(DATA, 0755) != 0 && errno != EEXIST) return -1;
    return 0;
}

static void *read_file(const char *root, const char *name, size_t *size)
{
    char path[128];
    if (snprintf(path, sizeof path, "%s/%s", root, name) >= sizeof path) return NULL;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    long len = -1;
    if (fseek(f, 0, SEEK_END) == 0) len = ftell(f);
    rewind(f);
    char *data = len >= 0 ? malloc((size_t)len + 1) : NULL;
    if (data && fread(data, 1, len, f) != (size_t)len) {
        free(data);
        data = NULL;
    }
    fclose(f);
    if (data) {
        data[len] = 0;
        if (size) *size = len;
    }
    return data;
}

/* An embedded clip as the 16-bit WAV it was: gen_embedded.py keeps its header and packs the samples as mu-law. */
static const void *expand_wav(const uint8_t *packed, size_t *size)
{
    const size_t n = *size - 44;
    uint8_t *wav = malloc(44 + 2 * n);
    if (!wav) return NULL;
    memcpy(wav, packed, 44);
    int16_t *pcm = (int16_t *)(wav + 44);
    for (size_t i = 0; i < n; i++) {
        const int u = packed[44 + i] ^ 0xff;
        const int v = (((u & 15) << 3 | 0x84) << (u >> 4 & 7)) - 0x84;
        pcm[i] = (int16_t)(u & 0x80 ? -v : v);
    }
    *size = 44 + 2 * n;
    return wav;
}

const void *store_blob(const char *name, size_t *size)
{
    const void *embedded = embedded_blob_find(name, size);
    if (embedded) return strncmp(name, "sounds/say/", 11) ? embedded : expand_wav(embedded, size);
    return read_file(ASSETS, name, size);
}

void *store_get(const char *name, size_t *size)
{
    return read_file(DATA, name, size);
}

int store_put(const char *name, const void *data, size_t size)
{
    char path[128], tmp[136];
    if (snprintf(path, sizeof path, DATA "/%s", name) >= sizeof path) return -1;
    char *dir = strrchr(path, '/');
    if (dir > path + sizeof DATA - 1) {
        *dir = 0;
        mkdir(path, 0755);
        *dir = '/';
    }
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    const int wrote = fwrite(data, 1, size, f) == size;
    if (fclose(f) == 0 && wrote && rename(tmp, path) == 0) return 0;
    unlink(tmp);
    return -1;
}

int store_remove(const char *name)
{
    char path[128];
    if (snprintf(path, sizeof path, DATA "/%s", name) >= sizeof path) return -1;
    return unlink(path);
}

int store_kv_get(const char *key, char *buf, size_t size)
{
    size_t len;
    char *text = store_get(key, &len);
    if (!text) text = read_file(ASSETS, key, &len);
    if (!text) return -1;
    if (len < size) memcpy(buf, text, len + 1);
    free(text);
    return len < size ? (int)len : -1;
}

int store_kv_set(const char *key, const char *text)
{
    return store_put(key, text, strlen(text));
}

int store_list(const char *dir, char (*names)[32], int max)
{
    char path[128];
    if (snprintf(path, sizeof path, DATA "/%s", dir) >= sizeof path) return 0;
    DIR *d = opendir(path);
    if (!d) return 0;
    int count = 0;
    for (struct dirent *e; count < max && (e = readdir(d));) {
        if (e->d_name[0] == '.' || strlen(e->d_name) >= sizeof names[0]) continue;
        strcpy(names[count++], e->d_name);
    }
    closedir(d);
    return count;
}

static int clear_data(const char *path)
{
    DIR *dir = opendir(path);
    if (!dir) return -1;
    int rc = 0;
    for (;;) {
        errno = 0;
        const struct dirent *e = readdir(dir);
        if (!e) {
            rc = errno ? -1 : 0;
            break;
        }
        const char *name = e->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
        if (!strcmp(path, DATA) && (!strcmp(name, "calibration.json") || !strcmp(name, "calibration.prev.json") ||
                                   !strcmp(name, "zero_pos.json") || !strcmp(name, "imu_level.json"))) continue;
        char child[128];
        if (snprintf(child, sizeof child, "%s/%s", path, name) >= sizeof child ||
            (e->d_type == DT_DIR ? (clear_data(child) != 0 || rmdir(child) != 0) : unlink(child) != 0)) {
            rc = -1;
            break;
        }
    }
    closedir(dir);
    return rc;
}

int storage_reset(void)
{
    return clear_data(DATA);
}
