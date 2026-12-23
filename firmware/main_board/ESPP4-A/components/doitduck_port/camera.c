/*
 * The GC4023 camera: 1920x1080 YUV420 from the ISP (less to move through PSRAM than RGB565), scaled by the PPA
 * to VIDEO_W x VIDEO_H (the middle 1056 lines, so the height is a whole number of 16-line JPEG blocks), then
 * encoded by the JPEG encoder, one frame at a time: for the web page's video, a picture, xiaozhi's photo. The PPA
 * also gives a small RGB picture of the same middle part for hand recognition, and lines from camera_lines() are drawn
 * over the video.
 */
#include "board_port.h"
#include "camera.h"
#include "osal.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/jpeg_encode.h"
#include "driver/ppa.h"
#include "esp_cam_sensor_xclk.h"
#include "esp_heap_caps.h"
#include "esp_video_device.h"
#include "esp_video_init.h"
#include "linux/videodev2.h"

#define CAPTURE V4L2_BUF_TYPE_VIDEO_CAPTURE
#define FRAME_COUNT 2
#define VIDEO_FLAGS (ESP_VIDEO_INIT_FLAGS_MIPI_CSI | ESP_VIDEO_INIT_FLAGS_ISP)
#define CAMERA_RESET GPIO_NUM_11
#define VIDEO_W 960
#define VIDEO_H 528
#define SMALL_W 480 /* the recognition picture, a quarter of the sensor's */
#define SMALL_H 264
#define MAX_LINES 32
#define LINES_S 1.0 /* lines not renewed for this long are old: not drawn */

static int camera = -1;
static void *frames[FRAME_COUNT];
static jpeg_encoder_handle_t encoder;
static jpeg_encode_cfg_t jpeg_config;
static ppa_client_handle_t scaler;
static ppa_srm_oper_config_t scale;
static uint8_t *output;
static size_t output_capacity;
static os_mutex_t capture_lock = OS_MUTEX_INIT;
static double last_capture;
static ppa_srm_oper_config_t shrink;
static uint8_t *small;
static float lines[MAX_LINES][4];
static int nlines;
static uint8_t line_yuv[3];
static double lines_at;
static os_mutex_t lines_lock = OS_MUTEX_INIT;
static char last_error[128] = "not started";

/* A step that failed: printed, and kept for camera_error(). */
static void failure(const char *stage, const char *why)
{
    snprintf(last_error, sizeof last_error, "%s failed (%s)", stage, why);
    printf("camera: %s\n", last_error);
}

const char *camera_error(void)
{
    return last_error;
}

static int camera_start(void)
{
    esp_cam_sensor_xclk_handle_t clock;
    const esp_cam_sensor_xclk_config_t xclk = {
        .esp_clock_router_cfg = {.xclk_pin = 21, .xclk_freq_hz = 24000000},
    };
    const char *stage = "allocate XCLK";
    esp_err_t rc = esp_cam_sensor_xclk_allocate(ESP_CAM_SENSOR_XCLK_ESP_CLOCK_ROUTER, &clock);
    if (rc != ESP_OK) goto error;
    stage = "start XCLK";
    rc = esp_cam_sensor_xclk_start(clock, &xclk);
    if (rc != ESP_OK) goto free_clock;
    gpio_set_level(CAMERA_RESET, 0);
    gpio_set_direction(CAMERA_RESET, GPIO_MODE_OUTPUT);
    os_sleep(0.01);

    i2c_master_bus_handle_t bus;
    const i2c_master_bus_config_t bus_config = {
        .i2c_port = LP_I2C_NUM_0, .sda_io_num = 9, .scl_io_num = 10,
        .lp_source_clk = LP_I2C_SCLK_DEFAULT, .glitch_ignore_cnt = 7, .flags.enable_internal_pullup = true,
    };
    stage = "initialize LP I2C";
    rc = i2c_new_master_bus(&bus_config, &bus);
    if (rc != ESP_OK) goto stop_clock;
    const esp_video_init_csi_config_t csi = {
        .sccb_config = {.i2c_handle = bus, .freq = 100000},
        .reset_pin = CAMERA_RESET, .pwdn_pin = -1,
    };
    const esp_video_init_config_t video = {.csi = &csi};
    stage = "initialize CSI";
    rc = esp_video_init_with_flags(&video, VIDEO_FLAGS);
    if (rc != ESP_OK) goto free_bus;

    stage = "open CSI device";
    int fd = open(ESP_VIDEO_MIPI_CSI_DEVICE_NAME, O_RDWR);
    if (fd < 0) goto fail;
    struct v4l2_format format = {.type = CAPTURE};
    struct v4l2_requestbuffers request = {.type = CAPTURE, .memory = V4L2_MEMORY_MMAP, .count = FRAME_COUNT};
    stage = "get capture format";
    if (ioctl(fd, VIDIOC_G_FMT, &format) != 0) goto fail;
    format.fmt.pix.pixelformat = V4L2_PIX_FMT_YUV420;
    stage = "set YUV420 capture format";
    if (ioctl(fd, VIDIOC_S_FMT, &format) != 0 || format.fmt.pix.pixelformat != V4L2_PIX_FMT_YUV420) goto fail;
    stage = "request capture buffers";
    if (ioctl(fd, VIDIOC_REQBUFS, &request) != 0 || request.count < FRAME_COUNT) goto fail;
    unsigned lengths[FRAME_COUNT] = {0};
    stage = "map and queue capture buffers";
    for (int i = 0; i < FRAME_COUNT; i++) {
        struct v4l2_buffer buf = {.type = CAPTURE, .memory = V4L2_MEMORY_MMAP, .index = i};
        if (ioctl(fd, VIDIOC_QUERYBUF, &buf) != 0) goto release;
        frames[i] = mmap(NULL, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, buf.m.offset);
        if (frames[i] == MAP_FAILED) goto release;
        lengths[i] = buf.length;
        if (ioctl(fd, VIDIOC_QBUF, &buf) != 0) goto release;
    }

    const jpeg_encode_engine_cfg_t engine = {.timeout_ms = 100};
    const jpeg_encode_memory_alloc_cfg_t mem = {.buffer_direction = JPEG_ENC_ALLOC_OUTPUT_BUFFER};
    stage = "initialize JPEG encoder";
    rc = jpeg_new_encoder_engine(&engine, &encoder);
    if (rc != ESP_OK) goto release;
    stage = "initialize PPA scaler";
    const ppa_client_config_t ppa_config = {.oper_type = PPA_OPERATION_SRM};
    rc = ppa_register_client(&ppa_config, &scaler);
    if (rc != ESP_OK) goto release;

    const unsigned width = format.fmt.pix.width;
    const unsigned height = format.fmt.pix.height;
    stage = "check the sensor size";
    if (width != VIDEO_W * 2 || height < VIDEO_H * 2) {
        char size[48];
        snprintf(size, sizeof size, "%ux%u, %ux%u expected", width, height, VIDEO_W * 2, VIDEO_H * 2);
        failure(stage, size);
        rc = ESP_ERR_INVALID_SIZE;
        goto release;
    }
    const size_t scaled_size = VIDEO_W * VIDEO_H * 3 / 2;
    scale = (ppa_srm_oper_config_t){
        .in = {.pic_w = width, .pic_h = height, .block_w = VIDEO_W * 2, .block_h = VIDEO_H * 2,
               .block_offset_y = (height - VIDEO_H * 2) / 2 & ~1u, .srm_cm = PPA_SRM_COLOR_MODE_YUV420},
        .out = {.pic_w = VIDEO_W, .pic_h = VIDEO_H, .srm_cm = PPA_SRM_COLOR_MODE_YUV420},
        .scale_x = 0.5f, .scale_y = 0.5f, .mode = PPA_TRANS_MODE_BLOCKING,
    };
    const jpeg_encode_memory_alloc_cfg_t input_mem = {.buffer_direction = JPEG_ENC_ALLOC_INPUT_BUFFER};
    size_t scaled_capacity;
    stage = "allocate scaled frame";
    scale.out.buffer = jpeg_alloc_encoder_mem(scaled_size, &input_mem, &scaled_capacity);
    if (!scale.out.buffer) {
        rc = ESP_ERR_NO_MEM;
        goto release;
    }
    scale.out.buffer_size = scaled_capacity;
    stage = "allocate JPEG output";
    output = jpeg_alloc_encoder_mem(scaled_size / 4, &mem, &output_capacity);
    if (!output) {
        rc = ESP_ERR_NO_MEM;
        goto release;
    }
    stage = "start capture";
    int type = CAPTURE;
    if (ioctl(fd, VIDIOC_STREAMON, &type) != 0) goto release;
    jpeg_config = (jpeg_encode_cfg_t){.width = scale.out.pic_w, .height = scale.out.pic_h,
                                   .src_type = JPEG_ENCODE_IN_FORMAT_YUV420, .sub_sample = JPEG_DOWN_SAMPLING_YUV420,
                                   .image_quality = 70};
    camera = fd;
    printf("camera: GC4023 %ux%u\n", VIDEO_W, VIDEO_H);
    return 0;

release:
    if (rc == ESP_OK) failure(stage, strerror(errno));
    for (int i = 0; i < FRAME_COUNT; i++)
        if (lengths[i]) munmap(frames[i], lengths[i]);
    if (scaler) {
        ppa_unregister_client(scaler);
        scaler = NULL;
    }
    free(scale.out.buffer);
    scale.out.buffer = NULL;
    if (encoder) {
        jpeg_del_encoder_engine(encoder);
        encoder = NULL;
    }
    free(output);
    output = NULL;
    goto close_video;
fail:
    failure(stage, strerror(errno));
close_video:
    if (fd >= 0) close(fd);
    esp_video_deinit_with_flags(VIDEO_FLAGS);
free_bus:
    i2c_del_master_bus(bus);
stop_clock:
    esp_cam_sensor_xclk_stop(clock);
free_clock:
    esp_cam_sensor_xclk_free(clock);
error:
    if (rc != ESP_OK && rc != ESP_ERR_INVALID_SIZE) failure(stage, esp_err_to_name(rc));
    return -1;
}

/* The next frame from the sensor, to give back with VIDIOC_QBUF; 0, or -1. */
static int grab(struct v4l2_buffer *raw, double pause)
{
    if (camera < 0 && camera_start() != 0) return -1;
    /* After a pause the driver's buffers hold frames from before it: these go back first. */
    const int stale = os_now() - last_capture > pause ? FRAME_COUNT : 0;
    for (int i = 0; i <= stale; i++) {
        if (i && ioctl(camera, VIDIOC_QBUF, raw) != 0) return -1;
        *raw = (struct v4l2_buffer){.type = CAPTURE, .memory = V4L2_MEMORY_MMAP};
        if (ioctl(camera, VIDIOC_DQBUF, raw) != 0) {
            failure("dequeue", strerror(errno));
            return -1;
        }
    }
    last_capture = os_now();
    return 0;
}

static void put(uint8_t *yuv, int x, int y)
{
    if (x < 0 || y < 0 || x >= VIDEO_W || y >= VIDEO_H) return;
    /* YUV420 from the PPA: per two pixels of a line, U (even lines) or V (odd lines), then their two Y. */
    uint8_t *pair = yuv + (size_t)y * VIDEO_W * 3 / 2 + x / 2 * 3;
    pair[1 + (x & 1)] = line_yuv[0];
    pair[0] = line_yuv[1 + (y & 1)];
}

/* The lines from camera_lines(), three pixels wide, into the scaled frame. */
static void draw(uint8_t *yuv)
{
    os_lock(&lines_lock);
    const int n = os_now() - lines_at < LINES_S ? nlines : 0;
    for (int i = 0; i < n; i++) {
        const float x0 = lines[i][0] * (VIDEO_W - 1), y0 = lines[i][1] * (VIDEO_H - 1);
        const float dx = lines[i][2] * (VIDEO_W - 1) - x0, dy = lines[i][3] * (VIDEO_H - 1) - y0;
        const int steps = (int)fmaxf(fabsf(dx), fabsf(dy)) + 1;
        for (int k = 0; k <= steps; k++) {
            const int x = (int)(x0 + dx * k / steps), y = (int)(y0 + dy * k / steps);
            for (int oy = -1; oy <= 1; oy++)
                for (int ox = -1; ox <= 1; ox++) put(yuv, x + ox, y + oy);
        }
    }
    os_unlock(&lines_lock);
}

void camera_lines(const float (*seg)[4], int n, uint32_t rgb)
{
    const int r = rgb >> 16 & 0xFF, g = rgb >> 8 & 0xFF, b = rgb & 0xFF;
    os_lock(&lines_lock);
    nlines = n < MAX_LINES ? n : MAX_LINES;
    memcpy(lines, seg, nlines * sizeof lines[0]);
    line_yuv[0] = (uint8_t)(16 + (66 * r + 129 * g + 25 * b) / 256);
    line_yuv[1] = (uint8_t)(128 + (-38 * r - 74 * g + 112 * b) / 256);
    line_yuv[2] = (uint8_t)(128 + (112 * r - 94 * g - 18 * b) / 256);
    lines_at = os_now();
    os_unlock(&lines_lock);
}

/* The next frame as JPEG in output, with the lines over it for the video; its length, or -1. */
static int capture(int with_lines)
{
    struct v4l2_buffer raw;
    if (grab(&raw, 0.2) != 0) return -1;
    scale.in.buffer = frames[raw.index];
    const esp_err_t scaled = ppa_do_scale_rotate_mirror(scaler, &scale);
    if (ioctl(camera, VIDIOC_QBUF, &raw) != 0) return -1;
    if (scaled != ESP_OK) {
        failure("scale", esp_err_to_name(scaled));
        return -1;
    }
    if (with_lines) draw(scale.out.buffer);
    uint32_t bytes;
    const esp_err_t result = jpeg_encoder_process(encoder, &jpeg_config, scale.out.buffer, scale.out.buffer_size,
                                                   output, output_capacity, &bytes);
    if (result != ESP_OK) {
        failure("encode JPEG", esp_err_to_name(result));
        return -1;
    }
    return bytes;
}

int camera_rgb(const uint8_t **rgb, int *width, int *height)
{
    os_lock(&capture_lock);
    struct v4l2_buffer raw;
    /* A frame or two old is new enough for a hand: no waiting for fresh ones as the video does. */
    int rc = grab(&raw, 1);
    if (rc == 0 && !small) {
        const size_t size = (SMALL_W * SMALL_H * 3 + 127) & ~(size_t)127; /* whole cache lines for the PPA */
        small = heap_caps_aligned_calloc(128, 1, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
        shrink = scale;
        shrink.scale_x = shrink.scale_y = (float)SMALL_W / (VIDEO_W * 2);
        shrink.out = (ppa_out_pic_blk_config_t){.buffer = small, .buffer_size = size, .pic_w = SMALL_W,
                                                .pic_h = SMALL_H, .srm_cm = PPA_SRM_COLOR_MODE_RGB888};
    }
    if (rc == 0) {
        shrink.in.buffer = frames[raw.index];
        const esp_err_t scaled = small ? ppa_do_scale_rotate_mirror(scaler, &shrink) : ESP_ERR_NO_MEM;
        if (ioctl(camera, VIDIOC_QBUF, &raw) != 0 || scaled != ESP_OK) rc = -1;
    }
    os_unlock(&capture_lock);
    *rgb = small;
    *width = SMALL_W;
    *height = SMALL_H;
    return rc;
}

int camera_snapshot(uint8_t **jpeg, int *size)
{
    os_lock(&capture_lock);
    *size = capture(0);
    *jpeg = *size > 0 ? malloc(*size) : NULL;
    if (*jpeg) memcpy(*jpeg, output, *size);
    os_unlock(&capture_lock);
    return *jpeg ? 0 : -1;
}

static int copy(uint8_t *buf, int size, int with_lines)
{
    os_lock(&capture_lock);
    const int bytes = capture(with_lines);
    if (bytes > 0 && bytes <= size) memcpy(buf, output, bytes);
    os_unlock(&capture_lock);
    return bytes <= size ? bytes : -1;
}

int camera_jpeg(uint8_t *buf, int size)
{
    return copy(buf, size, 0);
}

int camera_video(uint8_t *buf, int size)
{
    return copy(buf, size, 1);
}
