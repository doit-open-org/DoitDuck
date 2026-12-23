#include "api.h"
#include "board_port.h"
#include "duck.h"
#include "pad.h"
#include "services.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_heap_caps.h"
#include "esp_littlefs.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"

static os_mutex_t reset_lock = OS_MUTEX_INIT;
static enum { IDLE, RESETTING, FAILED } reset_state;

static int stop_for_reset(int src)
{
    os_lock(&d.lock);
    const int stopped = !d.maintenance && !d.enabled && (d.mode == MODE_OFF || d.mode == MODE_PREVIEW);
    if (stopped) arb_estop(src, os_now());
    os_unlock(&d.lock);
    return stopped;
}

static const esp_partition_t *ota_target(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *target = esp_ota_get_next_update_partition(running);
    return running && target && running->address != target->address ? target : NULL;
}

static esp_err_t ota_err(httpd_req_t *req, httpd_err_code_t status, const char *code)
{
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_send_err(req, status, code);
    return ESP_FAIL;
}

static esp_err_t ota_ok_reboot(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_sendstr(req, "OK");
    os_sleep(1);
    esp_restart();
    return ESP_OK;
}

static const char *ota_enter(void)
{
    os_lock(&reset_lock);
    os_lock(&d.lock);
    const char *err = NULL;
    if (reset_state == RESETTING || d.maintenance) err = "ota_busy";
    else if (d.enabled || d.bus_mode > MODE_OFF || d.mode > MODE_OFF || d.arm_request)
        err = "torque_off_first";
    else {
        arb_estop(SRC_WEB, os_now());
        d.maintenance = 1;
    }
    os_unlock(&d.lock);
    os_unlock(&reset_lock);
    return err;
}

static void ota_leave(void)
{
    os_lock(&d.lock);
    d.maintenance = 0;
    os_unlock(&d.lock);
}

static esp_err_t ota_recv_all(httpd_req_t *req, uint8_t *buf, size_t total)
{
    const double deadline = os_now() + 120;
    for (size_t got = 0; got < total;) {
        const size_t want = total - got < 16384 ? total - got : 16384;
        const int n = httpd_req_recv(req, (char *)buf + got, want);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            if (os_now() > deadline) return ESP_ERR_TIMEOUT;
            continue;
        }
        if (n <= 0 || os_now() > deadline) return ESP_ERR_TIMEOUT;
        got += (size_t)n;
    }
    return ESP_OK;
}

esp_err_t system_ota(httpd_req_t *req)
{
    const esp_partition_t *target = ota_target();
    if (!target) return ota_err(req, HTTPD_404_NOT_FOUND, NULL);
    char type[32];
    if (httpd_req_get_hdr_value_str(req, "Content-Type", type, sizeof type) != ESP_OK ||
        strcmp(type, "application/octet-stream") || !req->content_len)
        return ota_err(req, HTTPD_400_BAD_REQUEST, "ota_image");
    if (req->content_len > target->size)
        return ota_err(req, HTTPD_413_CONTENT_TOO_LARGE, "ota_image");

    const char *err = ota_enter();
    if (err) return ota_err(req, HTTPD_400_BAD_REQUEST, err);

    const size_t total = req->content_len;
    uint8_t *image = heap_caps_malloc(total, MALLOC_CAP_SPIRAM);
    uint8_t *chunk = heap_caps_malloc(4096, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    esp_err_t rc = image && chunk ? ota_recv_all(req, image, total) : ESP_ERR_NO_MEM;
    if (rc == ESP_OK) {
        const size_t desc_off = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t);
        esp_app_desc_t desc;
        if (total < desc_off + sizeof desc || image[0] != ESP_IMAGE_HEADER_MAGIC) {
            rc = ESP_ERR_OTA_VALIDATE_FAILED;
        } else {
            memcpy(&desc, image + desc_off, sizeof desc);
            if (desc.magic_word != ESP_APP_DESC_MAGIC_WORD ||
                strncmp(desc.project_name, esp_app_get_description()->project_name,
                        sizeof desc.project_name) != 0)
                rc = ESP_ERR_INVALID_ARG;
        }
    }
    if (rc == ESP_OK) {
        esp_ota_handle_t handle;
        /* Remove any old image from the inactive slot. */
        rc = esp_ota_begin(target, OTA_SIZE_UNKNOWN, &handle);
        if (rc == ESP_OK) {
            for (size_t off = 0; off < total; off += 4096) {
                const size_t n = total - off < 4096 ? total - off : 4096;
                memcpy(chunk, image + off, n);
                rc = esp_ota_write(handle, chunk, n);
                if (rc != ESP_OK) break;
            }
            /* Verify the written image structure and SHA-256 hash. */
            if (rc == ESP_OK) rc = esp_ota_end(handle);
            else esp_ota_abort(handle);
        }
    }
    free(chunk);
    free(image);
    if (rc == ESP_OK) {
        esp_app_desc_t desc;
        rc = esp_ota_get_partition_description(target, &desc);
        if (rc == ESP_OK && strncmp(desc.project_name, esp_app_get_description()->project_name,
                                    sizeof desc.project_name) != 0) rc = ESP_ERR_INVALID_ARG;
        if (rc == ESP_OK) rc = esp_ota_set_boot_partition(target);
    }
    if (rc == ESP_OK) return ota_ok_reboot(req);
    printf("OTA: %s\n", esp_err_to_name(rc));
    ota_leave();
    return ota_err(req, HTTPD_400_BAD_REQUEST, "ota_image");
}

#define MAX_OTA_MODELS 16
#define MAX_MODELS_TAR (8 * 1024 * 1024)
#define FS_MARGIN 32768u

struct tar_model {
    char name[57];
    const uint8_t *data;
    size_t size;
};

static cJSON *read_versions_json(void)
{
    FILE *f = fopen(ASSETS "/models/versions.json", "rb");
    if (!f) return NULL;
    long len = -1;
    if (fseek(f, 0, SEEK_END) == 0) len = ftell(f);
    rewind(f);
    char *text = len > 0 && len <= 16384 ? malloc((size_t)len + 1) : NULL;
    const size_t got = text ? fread(text, 1, (size_t)len, f) : 0;
    fclose(f);
    cJSON *v = NULL;
    if (text && got == (size_t)len) v = cJSON_ParseWithLength(text, (size_t)len);
    free(text);
    return v;
}

static int write_file_chunked(const char *path, const uint8_t *data, size_t size, uint8_t *chunk)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    int ok = 1;
    for (size_t off = 0; off < size; off += 4096) {
        const size_t n = size - off < 4096 ? size - off : 4096;
        memcpy(chunk, data + off, n);
        if (fwrite(chunk, 1, n, f) != n) {
            ok = 0;
            break;
        }
    }
    if (fclose(f) != 0) ok = 0;
    if (!ok) unlink(path);
    return ok ? 0 : -1;
}

static int tar_octal(const uint8_t *p, size_t n, size_t *out)
{
    size_t i = 0, val = 0;
    while (i < n && (p[i] == ' ' || p[i] == 0)) i++;
    if (i == n) {
        *out = 0;
        return 0;
    }
    for (; i < n && p[i] != ' ' && p[i] != 0; i++) {
        if (p[i] < '0' || p[i] > '7') return -1;
        val = (val << 3) | (size_t)(p[i] - '0');
    }
    *out = val;
    return 0;
}

static int tar_checksum_ok(const uint8_t *h)
{
    size_t expected = 0;
    if (tar_octal(h + 148, 8, &expected) != 0) return 0;
    size_t usum = 0;
    int ssum = 0;
    for (size_t i = 0; i < 512; i++) {
        const uint8_t b = (i >= 148 && i < 156) ? (uint8_t)' ' : h[i];
        usum += b;
        ssum += (int8_t)b;
    }
    return expected == usum || (int)expected == ssum;
}

static int parse_models_tar(const uint8_t *tar, size_t total, struct tar_model *files, int *nfiles,
                            cJSON **manifest_out)
{
    const uint8_t *ver_data = NULL;
    size_t ver_len = 0;
    *nfiles = 0;
    *manifest_out = NULL;

    for (size_t off = 0; off + 512 <= total;) {
        const uint8_t *h = tar + off;
        int empty = 1;
        for (size_t i = 0; i < 512; i++) {
            if (h[i]) {
                empty = 0;
                break;
            }
        }
        if (empty) break;
        if (!tar_checksum_ok(h)) return -1;

        size_t size = 0;
        if (tar_octal(h + 124, 12, &size) != 0) return -1;
        const size_t data_off = off + 512;
        if (size > total - data_off) return -1;
        const size_t step = (size + 511u) & ~(size_t)511u;
        if (step < size || step > total - data_off) return -1;
        off = data_off + step;

        char full[258];
        size_t pos = 0;
        if (memcmp(h + 257, "ustar", 5) == 0 && h[345]) {
            const size_t plen = strnlen((const char *)h + 345, 155);
            memcpy(full, h + 345, plen);
            pos = plen;
            full[pos++] = '/';
        }
        const size_t nlen = strnlen((const char *)h + 0, 100);
        memcpy(full + pos, h, nlen);
        full[pos + nlen] = 0;

        const char *name = full;
        if (name[0] == '.' && name[1] == '/') name += 2;
        const uint8_t type = h[156];
        if (type == 'x' || type == 'g') continue;
        if (type == '5') {
            if (strcmp(name, "models") != 0 && strcmp(name, "models/") != 0) return -1;
            continue;
        }
        if (type != '0' && type != 0) return -1;
        if (strcmp(name, "version.json") == 0) {
            if (ver_data || size > 16384) return -1;
            ver_data = tar + data_off;
            ver_len = size;
            continue;
        }
        if (strncmp(name, "models/", 7) != 0) return -1;
        const char *base = name + 7;
        const size_t blen = strlen(base);
        if (!blen || blen >= sizeof files[0].name || base[0] == '.' || strchr(base, '/') ||
            strcmp(base, "versions.json") == 0 || !size)
            return -1;
        for (int i = 0; i < *nfiles; i++) {
            if (strcmp(files[i].name, base) == 0) return -1;
        }
        if (*nfiles >= MAX_OTA_MODELS) return -1;
        memcpy(files[*nfiles].name, base, blen + 1);
        files[*nfiles].data = tar + data_off;
        files[*nfiles].size = size;
        (*nfiles)++;
    }

    if (!ver_data || !*nfiles) return -1;
    cJSON *m = cJSON_ParseWithLength((const char *)ver_data, ver_len);
    const cJSON *kind = cJSON_GetObjectItemCaseSensitive(m, "kind");
    const cJSON *models = cJSON_GetObjectItemCaseSensitive(m, "models");
    if (!cJSON_IsString(kind) || strcmp(kind->valuestring, "models") != 0 ||
        !cJSON_IsObject(models) || !models->child) {
        cJSON_Delete(m);
        return -1;
    }
    int count = 0;
    const cJSON *e;
    cJSON_ArrayForEach(e, models) {
        if (!cJSON_IsString(e)) {
            cJSON_Delete(m);
            return -1;
        }
        int found = 0;
        for (int i = 0; i < *nfiles; i++) {
            if (strcmp(files[i].name, e->string) == 0) {
                found = 1;
                break;
            }
        }
        if (!found) {
            cJSON_Delete(m);
            return -1;
        }
        count++;
    }
    if (count != *nfiles) {
        cJSON_Delete(m);
        return -1;
    }
    *manifest_out = m;
    return 0;
}

static size_t round_block(size_t n)
{
    return (n + 4095u) & ~(size_t)4095u;
}

esp_err_t system_ota_models(httpd_req_t *req)
{
    char type[32];
    if (httpd_req_get_hdr_value_str(req, "Content-Type", type, sizeof type) != ESP_OK ||
        (strcmp(type, "application/x-tar") != 0 && strcmp(type, "application/octet-stream") != 0) ||
        !req->content_len)
        return ota_err(req, HTTPD_400_BAD_REQUEST, "ota_package");
    if (req->content_len > MAX_MODELS_TAR)
        return ota_err(req, HTTPD_413_CONTENT_TOO_LARGE, "ota_package");

    const char *err = ota_enter();
    if (err) return ota_err(req, HTTPD_400_BAD_REQUEST, err);

    const size_t total = req->content_len;
    uint8_t *tar = heap_caps_malloc(total, MALLOC_CAP_SPIRAM);
    uint8_t *chunk = heap_caps_malloc(4096, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    struct tar_model *files = calloc(MAX_OTA_MODELS, sizeof *files);
    cJSON *manifest = NULL;
    int nfiles = 0;

    if (!tar || !chunk || !files) err = "ota_storage";
    else if (ota_recv_all(req, tar, total) != ESP_OK) err = "ota_offset";
    else if (parse_models_tar(tar, total, files, &nfiles, &manifest) != 0) err = "ota_package";

    if (!err) {
        size_t fs_total = 0, fs_used = 0;
        if (esp_littlefs_info("storage", &fs_total, &fs_used) != ESP_OK) {
            err = "ota_storage";
        } else {
            const size_t fs_free = fs_total > fs_used ? fs_total - fs_used : 0;
            size_t old_total = 0, new_total = 0;
            for (int i = 0; i < nfiles; i++) {
                char dest[96];
                struct stat st;
                snprintf(dest, sizeof dest, ASSETS "/models/%s", files[i].name);
                if (stat(dest, &st) == 0 && st.st_size > 0) old_total += round_block((size_t)st.st_size);
                new_total += round_block(files[i].size);
            }
            if (fs_free + old_total < new_total + FS_MARGIN) err = "ota_storage";
        }
    }

    if (!err && mkdir(ASSETS "/models", 0755) != 0 && errno != EEXIST) err = "ota_storage";

    for (int i = 0; !err && i < nfiles; i++) {
        char dest[96], tmp[104];
        snprintf(dest, sizeof dest, ASSETS "/models/%s", files[i].name);
        snprintf(tmp, sizeof tmp, "%s.tmp", dest);
        size_t fs_total = 0, fs_used = 0;
        if (esp_littlefs_info("storage", &fs_total, &fs_used) != ESP_OK) {
            err = "ota_storage";
            break;
        }
        const size_t cur_free = fs_total > fs_used ? fs_total - fs_used : 0;
        if (cur_free >= round_block(files[i].size) + FS_MARGIN) {
            if (write_file_chunked(tmp, files[i].data, files[i].size, chunk) != 0 ||
                rename(tmp, dest) != 0) {
                unlink(tmp);
                err = "ota_storage";
            }
        } else {
            unlink(dest);
            if (write_file_chunked(dest, files[i].data, files[i].size, chunk) != 0) err = "ota_storage";
        }
    }

    if (!err) {
        cJSON *v = read_versions_json();
        if (!cJSON_IsObject(v)) {
            cJSON_Delete(v);
            v = cJSON_CreateObject();
        }
        const cJSON *e;
        cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(manifest, "models")) {
            cJSON_DeleteItemFromObjectCaseSensitive(v, e->string);
            cJSON_AddStringToObject(v, e->string, e->valuestring);
        }
        char *out = cJSON_PrintUnformatted(v);
        if (!out || write_file_chunked(ASSETS "/models/versions.json.tmp", (const uint8_t *)out,
                                       strlen(out), chunk) != 0 ||
            rename(ASSETS "/models/versions.json.tmp", ASSETS "/models/versions.json") != 0) {
            unlink(ASSETS "/models/versions.json.tmp");
            err = "ota_storage";
        }
        free(out);
        cJSON_Delete(v);
    }

    cJSON_Delete(manifest);
    free(files);
    free(chunk);
    free(tar);

    if (!err) return ota_ok_reboot(req);
    printf("OTA models: %s\n", err);
    ota_leave();
    return ota_err(req, HTTPD_400_BAD_REQUEST, err);
}

void system_confirm_boot(int ready)
{
#ifdef CONFIG_BOOTLOADER_APP_ROLLBACK_CONFIRM_BY_APP
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) != ESP_OK ||
        state != ESP_OTA_IMG_PENDING_VERIFY) return;
    if (ready && esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) return;
    const esp_err_t rc = esp_ota_mark_app_invalid_rollback_and_reboot();
    printf("OTA rollback: %s\n", esp_err_to_name(rc));
#else
    (void)ready;
#endif
}

static const char *versions(int src, const cJSON *p, cJSON *r)
{
    (void)src;
    (void)p;
    char build[13];
    esp_app_get_elf_sha256(build, sizeof build);
    cJSON_AddStringToObject(r, "app", DOITDUCK_VERSION);
    cJSON_AddStringToObject(r, "build", build);
    const esp_partition_t *target = ota_target();
    if (target) cJSON_AddNumberToObject(r, "ota_max", target->size);
    cJSON *v = read_versions_json();
    cJSON *list = cJSON_AddArrayToObject(r, "models");
    DIR *dir = opendir(ASSETS "/models");
    for (const struct dirent *e; dir && (e = readdir(dir));) {
        const size_t len = strlen(e->d_name);
        if (e->d_name[0] == '.' || strcmp(e->d_name, "versions.json") == 0 ||
            (len > 4 && strcmp(e->d_name + len - 4, ".tmp") == 0)) continue;
        const cJSON *ver = cJSON_GetObjectItemCaseSensitive(v, e->d_name);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "file", e->d_name);
        cJSON_AddStringToObject(o, "version", cJSON_IsString(ver) ? ver->valuestring : "");
        cJSON_AddItemToArray(list, o);
    }
    if (dir) closedir(dir);
    cJSON_Delete(v);
    os_lock(&reset_lock);
    const char *state = reset_state == RESETTING ? "running" : reset_state == FAILED ? "failed" : "idle";
    os_unlock(&reset_lock);
    cJSON_AddStringToObject(r, "reset", state);
    return NULL;
}

static void factory_reset_task(void *arg)
{
    (void)arg;
    os_sleep(1); /* Send the reply before dropping Wi-Fi. */
    if (!stop_for_reset(SRC_WEB)) {
        puts("Factory reset: torque_off_first");
    } else if (pad_unpair() == 0 && storage_reset() == 0 && wifi_forget() == 0) {
        puts("Factory reset: rebooting");
        esp_restart();
    } else {
        puts("Factory reset: reset_storage");
    }
    os_lock(&reset_lock);
    reset_state = FAILED;
    os_unlock(&reset_lock);
    vTaskDeleteWithCaps(NULL);
}

static const char *factory_reset(int src, const cJSON *p, cJSON *r)
{
    (void)p;
    (void)r;
    os_lock(&reset_lock);
    const char *err = NULL;
    if (reset_state == RESETTING) err = "reset_pending";
    else if (!stop_for_reset(src)) err = "torque_off_first";
    else {
        reset_state = RESETTING;
        if (xTaskCreateWithCaps(factory_reset_task, "factory_reset", 8192, NULL, 4, NULL,
                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
            reset_state = FAILED;
            err = "reset_failed";
        }
    }
    os_unlock(&reset_lock);
    return err;
}

void system_register(void)
{
    static const struct api_method methods[] = {
        {"system.versions", versions, 1},
        {"system.factory_reset", factory_reset, 1},
    };
    api_register(methods, sizeof methods / sizeof methods[0]);
}
