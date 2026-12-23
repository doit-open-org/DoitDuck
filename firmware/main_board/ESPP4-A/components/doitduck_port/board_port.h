#ifndef ESPP4_A_BOARD_PORT_H
#define ESPP4_A_BOARD_PORT_H

#include <stddef.h>
#include <stdint.h>

#define STORAGE "/storage"
#define ASSETS "/storage/assets"
#define DATA "/storage/data"

int storage_start(void);
int storage_reset(void);
int servo_start(void);
int audio_start(void);
void pad_start(int (*ble_start)(void));
int camera_snapshot(uint8_t **jpeg, int *size);
const char *camera_error(void); /* why the camera last failed */
/* camera_jpeg() with the lines from camera_lines() over it, for the web page's video. */
int camera_video(uint8_t *buf, int size);
/* The next frame, small, as RGB888 (B, G, R in memory) for hand recognition; valid until the next call. 0, or -1. */
int camera_rgb(const uint8_t **rgb, int *width, int *height);
const void *embedded_web_find(const char *path, size_t *size);
const void *embedded_blob_find(const char *name, size_t *size);

#endif
