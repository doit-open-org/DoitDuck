# 第三方组件

| 组件                                | 位置                                                                                                                                            | 许可证                                                                                                                                        | 用途                           |
| ----------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------ |
| cJSON                               | `doitduck/third_party/cjson/`                                                                                                       | MIT（见目录里的 LICENSE）                                                                                                                     | JSON                           |
| Mbed TLS 3.6.4                      | `firmware/main_board/V610/components/mbedtls/`                                                                                                     | Apache-2.0 或 GPL-2.0-or-later（见目录里的 LICENSE）                                                                                          | 小智的 HTTPS 和 WebSocket、BluFi 加密 |
| hi_aiot_solution BluFi 示例         | `firmware/main_board/V610/components/blufi/`（加密改用 Mbed TLS，改动写在各文件开头）                                                              | Apache-2.0                                                                                                                                    | 蓝牙配网（BluFi）              |
| ST VL53L5CX Ultra Lite Driver 1.3.9 | `doitduck/third_party/vl53l5cx/`（`vl53l5cx_api.c/.h`、`vl53l5cx_buffers.h` 原样；Linux I²C 适配位于 `firmware/main_board/V610/components/doitduck_port/tof/`） | BSD-3-Clause（见目录里的 LICENSE.md），来源 [STMicroelectronics/stm32-vl53l5cx](https://github.com/STMicroelectronics/stm32-vl53l5cx)          | ToF 传感器驱动（含传感器固件） |
| jmuxer 2.0.5                        | `web/vendor/jmuxer.min.js`                                                                                                                    | MIT（见 `web/vendor/jmuxer.LICENSE.txt`）                                                                                                   | 网页里播放摄像头的 H.264       |
| Microduck `sounds` 声音合成器     | `tools/gen_sounds.py`（从 Rust 移植到 Python，改动写在文件开头）                                                                              | Apache-2.0（见 `tools/gen_sounds.LICENSE`），来源 [pollen-robotics/microduck](https://github.com/pollen-robotics/microduck/tree/main/sounds) | 合成 `sounds/` 里的鸭子叫声  |

不在本仓库里、构建或运行时由用户另外提供的：

| 组件                                     | 说明                                                 |
| ---------------------------------------- | ---------------------------------------------------- |
| V610-App-SDK（hifw、media_engine、mipk） | 编译 Cove-610 版需要，许可证见 SDK                   |
| 动作模型                                 | 放在 `models/`，或在网页上导入；许可证见各自的来源 |

`models/nihaoxiaoya.mipk`、`models/kaishipeiwang.mipk` 是本项目自己训练的语音模型，许可和本仓库相同。

manifest 的格式沿用 Microduck 的 `policy-manifest.md`（schema 2），本仓库只读写这个格式。叫声（`sounds/`）由 `tools/gen_sounds.py` 合成，没有使用任何录音；合成算法移植自 Microduck 的 `sounds`（Apache-2.0，见上表）。配网后播报 IP 的语音（`sounds/say/`）由 `tools/gen_say.py` 调用 edge-tts（微软在线语音 zh-CN-XiaoxiaoNeural）生成。
