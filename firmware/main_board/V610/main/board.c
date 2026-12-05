#include "board.h"

#include <stdio.h>
#include <stdlib.h>

/* A build with no Kconfig, the PC: no bus, no audio. */
#ifndef CONFIG_DOITDUCK_BOARD
#define CONFIG_DOITDUCK_BOARD "pc"
#define CONFIG_DOITDUCK_ROBOT "microduck"
#define CONFIG_DOITDUCK_HTTP_PORT 9527
#define CONFIG_DOITDUCK_BUS_DEVICE ""
#define CONFIG_DOITDUCK_BUS_PINMUX ""
#define CONFIG_DOITDUCK_BUS_TX_ENABLE_BASE 0
#define CONFIG_DOITDUCK_BUS_TX_ENABLE_PIN (-1)
#define CONFIG_DOITDUCK_MIC_CHANNEL 0
#define CONFIG_DOITDUCK_MIC_GAIN_DB 50
#define CONFIG_DOITDUCK_SPEAKER_GAIN_DB (-10)
#endif

struct board_cfg B;
void config_load_board(void)
{
    snprintf(B.name, sizeof B.name, "%s", CONFIG_DOITDUCK_BOARD);
    snprintf(B.robot, sizeof B.robot, "%s", CONFIG_DOITDUCK_ROBOT);
    B.http_port = CONFIG_DOITDUCK_HTTP_PORT;
    B.audio.mic_channel = CONFIG_DOITDUCK_MIC_CHANNEL;
    B.audio.mic_gain_db = CONFIG_DOITDUCK_MIC_GAIN_DB;
    B.audio.speaker_gain_db = CONFIG_DOITDUCK_SPEAKER_GAIN_DB;
    snprintf(B.bus.device, sizeof B.bus.device, "%s", CONFIG_DOITDUCK_BUS_DEVICE);
    B.bus.tx_enable_base = CONFIG_DOITDUCK_BUS_TX_ENABLE_BASE;
    B.bus.tx_enable_pin = CONFIG_DOITDUCK_BUS_TX_ENABLE_PIN;
    /* "reg=value reg=value ..." */
    const char *p = CONFIG_DOITDUCK_BUS_PINMUX;
    char *end;
    while (B.bus.npinmux < 8) {
        const uint32_t reg = (uint32_t)strtoul(p, &end, 16);
        if (end == p || *end != '=') break;
        B.bus.pinmux[B.bus.npinmux][0] = reg;
        B.bus.pinmux[B.bus.npinmux++][1] = (uint32_t)strtoul(end + 1, &end, 16);
        p = end;
    }
}
