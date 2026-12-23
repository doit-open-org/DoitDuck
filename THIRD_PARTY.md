# 第三方组件

| 组件                                | 位置                                                                                                                                            | 许可证                                                                                                                                        | 用途                           |
| ----------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------ |
| cJSON                               | `doitduck/third_party/cjson/`                                                                                                       | MIT（见目录里的 LICENSE）                                                                                                                     | JSON                           |
| Mbed TLS 3.6.4                      | `firmware/main_board/V610/components/mbedtls/`                                                                                                     | Apache-2.0 或 GPL-2.0-or-later（见目录里的 LICENSE）                                                                                          | 小智的 HTTPS 和 WebSocket、BluFi 加密 |
| hi_aiot_solution BluFi 示例         | `firmware/main_board/V610/components/blufi/`（加密改用 Mbed TLS，改动写在各文件开头）                                                              | Apache-2.0                                                                                                                                    | 蓝牙配网（BluFi）              |
| ST VL53L5CX Ultra Lite Driver 1.3.9 | `doitduck/third_party/vl53l5cx/`（`vl53l5cx_api.c/.h`、`vl53l5cx_buffers.h` 原样；Linux I²C 适配位于 `firmware/main_board/V610/components/doitduck_port/tof/`） | BSD-3-Clause（见目录里的 LICENSE.md），来源 [STMicroelectronics/stm32-vl53l5cx](https://github.com/STMicroelectronics/stm32-vl53l5cx)          | ToF 传感器驱动（含传感器固件） |
| jmuxer 2.0.5                        | `web/vendor/jmuxer.min.js`                                                                                                                    | MIT（见 `web/vendor/jmuxer.LICENSE.txt`）                                                                                                   | 网页里播放摄像头的 H.264       |
| Microduck `sounds` 声音合成器     | `tools/gen_sounds.py`（从 Rust 移植到 Python，改动写在文件开头）                                                                              | Apache-2.0（见 `tools/gen_sounds.LICENSE`），来源 [pollen-robotics/microduck](https://github.com/pollen-robotics/microduck/tree/main/sounds) | 合成 `sounds/` 里的鸭子叫声  |

ESPP4-A 主控（[docs/espp4a.md](docs/espp4a.md)）另外用到：

| 组件 | 位置 | 许可证 | 用途 |
| --- | --- | --- | --- |
| p4_wireless | `firmware/main_board/ESPP4-A/components/p4_wireless/`（预编译库） | SmartArduino 许可（见目录里的 LICENSE）：只能在 SmartArduino 提供的 ESPP4-A 模组上使用，不得修改后分发 | ESPP4-A 模组的 Wi-Fi 和 BLE |
| ESP-SR 2.6.2 | 组件管理器下载；`srmodels.bin` 打包进 `storage` 分区 | ESPRESSIF MIT，只能用于乐鑫芯片 | 唤醒词、命令词「开始配网」 |
| esp-dl 3.3、hand_detect 0.2.0、hand_gesture_recognition 0.2.1 | 组件管理器下载；两个手部模型打包进 `storage` 分区 | MIT | 手部检测和手势分类 |
| esp_video、esp_new_jpeg | 组件管理器下载 | ESPRESSIF MIT，只能用于乐鑫芯片 | 摄像头采集和 JPEG 编码 |
| esp_audio_codec | 组件管理器下载 | Espressif Modified MIT，只能用于乐鑫芯片 | 小智的 Opus 编解码 |
| esp_cam_sensor、esp_codec_dev、esp_websocket_client、mqtt | 组件管理器下载 | Apache-2.0 | 摄像头传感器框架、ES8311 音频、小智的 WebSocket 和 MQTT |
| littlefs | 组件管理器下载 | MIT | `storage` 分区文件系统 |
| GC4023 驱动 | 从 [SmartArduino/ESPP4-A](https://github.com/SmartArduino/ESPP4-A) 下载 | 来源仓库未注明许可证 | 板载摄像头 |

不在本仓库里、构建或运行时由用户另外提供的：

| 组件                                     | 说明                                                 |
| ---------------------------------------- | ---------------------------------------------------- |
| V610-App-SDK（hifw、media_engine、mipk） | 编译 Cove-610 版需要，许可证见 SDK                   |
| 动作模型                                 | 放在 `models/`，或在网页上导入；许可证见各自的来源 |

`models/nihaoxiaoya.mipk`、`models/kaishipeiwang.mipk` 是本项目自己训练的语音模型，许可和本仓库相同。

manifest 的格式沿用 Microduck 的 `policy-manifest.md`（schema 2），本仓库只读写这个格式。叫声（`sounds/`）由 `tools/gen_sounds.py` 合成，没有使用任何录音；合成算法移植自 Microduck 的 `sounds`（Apache-2.0，见上表）。配网后播报 IP 的语音（`sounds/say/`）由 `tools/gen_say.py` 调用 edge-tts（微软在线语音 zh-CN-XiaoxiaoNeural）生成。
