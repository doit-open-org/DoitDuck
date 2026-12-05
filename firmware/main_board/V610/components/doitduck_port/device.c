#include "device.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int device_random(void *data, size_t size)
{
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f) return -1;
    const int ok = fread(data, 1, size, f) == size;
    fclose(f);
    return ok ? 0 : -1;
}

void device_announce_id(const char *id)
{
    /* The production line reads this from the serial console. */
    FILE *f = fopen("/dev/console", "w");
    if (f) {
        fprintf(f, "DoitDuck MAC: %s\n", id);
        fclose(f);
    }
}

int device_temperature(int *degrees_c)
{
    FILE *f = fopen("/proc/umap/pm", "r");
    if (!f) return -1;
    char line[256];
    int found = 0;
    while (fgets(line, sizeof line, f)) {
        const char *t = strstr(line, "cur_temp:");
        if (t) {
            *degrees_c = atoi(t + 9);
            found = 1;
            break;
        }
    }
    fclose(f);
    return found ? 0 : -1;
}
