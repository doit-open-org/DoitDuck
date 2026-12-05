#ifndef CONFIG_H
#define CONFIG_H

#include "cJSON.h"

int config_load_robot(const char *name);   /* 0 on success; prints why not */
/* A top-level section of the robot file, e.g. "voice"; NULL when absent. */
const cJSON *config_section(const char *key);
const cJSON *config_robot(void);

#endif
