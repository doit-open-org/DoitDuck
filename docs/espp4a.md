# ESPP4-A 主控

四博 ESPP4-A DevKit v1.2（ESP32-P4），ESP-IDF 6.2，不接屏。两块主控共用的网页、动作模型、小智、手柄和机身配置见[使用和配置](usage.md)。

## 硬件

| 部件 | 说明 |
| --- | --- |
| 主控 | ESPP4-A DevKit v1.2：ESP32-P4、16 MB Flash、PSRAM、板载 Wi-Fi / BLE 模组 |
| 摄像头 | GC4023 前摄，接开发板的 MIPI CSI 接口 |
| 麦克风和扬声器 | 6027 咪头、2030 扬声器，接开发板上的 ES8311 音频芯片 |
| ESPP4-A 连接板 | 2×6 排针插在 ESPP4-A 上：舵机总线收发（半双工 1 Mbps）、电池电压降到 3.3 V、ToF 接口。[原理图](../hardware/espp4a_adapter.pdf) · [元件](../hardware/BOM.md#espp4-a-连接板) |
| 可选 | ToF VL53L5CX |

| GPIO | 连接板信号 |
| ---: | --- |
| 49 / 50 | 舵机总线 TX / RX，UART1，1 Mbps 半双工 |
| 51 | 总线发送使能，低电平发送 |
| 48 / 47 | ToF SDA / SCL，I²C 400 kHz |
| 35 | BOOT 键，运行中按住 1 秒进入配网 |

## 编译和烧录

需要 ESP-IDF 6.2，依赖组件由组件管理器自动下载。动作模型不随仓库提供，编译前先放进 `models/`（见[动作模型](usage.md#动作模型)）。

```sh
cd firmware/main_board/ESPP4-A
idf.py set-target esp32p4
idf.py build
idf.py -p <串口> flash monitor
```

编译时会把下面这些文件打包成 `storage` 分区镜像，和程序一起烧录：

| `storage` 里的位置 | 内容 |
| --- | --- |
| `assets/models/` | 动作模型（`models/*.bin`）、ESP-SR 的 `srmodels.bin`、esp-dl 的手部检测和手势分类模型 |
| `assets/sounds/` | 叫声（`sounds/*.wav`） |
| `data/` | 标定、导入的动作等用户数据，运行时写入 |

网页（`web/`）、机身配置（`robots/`）和提示音（`sounds/say/`）内嵌在程序里，随程序一起升级。修改机身配置后要重新烧录或网页升级。

`idf.py flash` 会重写整个 `storage` 分区，标定数据也会被清空。已经标定过的鸭子只更新程序时，用 `idf.py -p <串口> app-flash`，或在网页上[升级](#升级)。

分区（16 MB Flash，见 [partitions.csv](../firmware/main_board/ESPP4-A/partitions.csv)）：

| 分区 | 大小 | 用途 |
| --- | --- | --- |
| `ota_0` / `ota_1` | 各 0x440000 | 两个程序槽 |
| `storage` | 0x760000 | LittleFS，`assets/` 和 `data/` |
| `nvs` | 0x5000 | Wi-Fi、蓝牙绑定信息 |

编译选项在 [sdkconfig.defaults](../firmware/main_board/ESPP4-A/sdkconfig.defaults)。

## 首次使用

1. **配网**：第一次开机没有保存的 Wi-Fi，鸭子会自动进入[配网](#配网)。连上后鸭子会播报 IP，用浏览器打开 `http://<IP>/`。
2. **标定**：打开「维护 → 标定向导」，依次完成舵机检查、IMU 零偏、零位和站姿。
3. **行走**：在「控制」页把模式切到「行走」，用摇杆或键盘（W/S 前后，A/D 平移，Q/E 转向，空格急停）控制。

上力后舵机会突然转动。第一次上力、标定站姿、试新动作时，请用手扶着或吊起鸭子。网页右上角的「急停」随时可以让舵机卸力。

## 配网

以下任一情况会进入配网：

- 开机时没有保存的 Wi-Fi；
- 运行中按住 BOOT 1 秒（升级期间无效）；
- 唤醒后在 `voice.window_s` 秒内说「开始配网」；
- 在「设置 → Wi-Fi」点「热点配网」。

进入配网时鸭子会播报「开始配网，设备是」和 MAC 后 4 位，用来分辨是哪只鸭子，并同时打开两种配网方式，用哪一种都可以：

- **蓝牙**：广播 `DTXZ_<Wi-Fi MAC>`（如 `DTXZ_880033776922`），在「四博AI」小程序里选它配网。
- **热点**：开放热点 `DoitDuck-<MAC 后 4 位>`。手机连上后会自动弹出设置页，没弹出时手动打开 `http://192.168.4.1/`，选择网络并输入密码。

无线模组不能同时当热点和连 Wi-Fi，所以：

- 配网期间会断开当前网络，也没有「热点常开」。
- 热点打开前鸭子会先扫描一次附近的网络。热点开着时，网页和小程序显示的都是这次扫描的结果。
- 提交网络后热点关闭，鸭子开始连接。30 秒内没拿到 IP 时会重新打开热点，可以再试一次。
- 连上后鸭子会播报 IP，配网结束，热点和蓝牙广播都会关闭。以后开机自动连接这个网络。

## 语音

- 「小鸭小鸭」或「你好小鸭」唤醒，由 ESP-SR 的 WakeNet9 离线识别。唤醒后开始和[小智](usage.md#小智)对话。
- 离线命令词只有「开始配网」（ESP-SR MultiNet7）。`voice.commands` 里的其他命令可以在网页语音命令条中使用，或者直接对小智说。
- 鸭子播放声音或说话时不识别，避免自己的声音触发唤醒。

## 手势

在「控制」页勾选「手势控制」后开始识别，不勾选时不做识别。只认画面中最大的那只手，同一个手势保持 0.5 秒才算数。

| 手势 | 动作 |
| --- | --- |
| 点赞 | 点头，在 `gesture` 中配置 |
| OK | 头跟着手转，让手保持在画面中间 |
| 张开手掌 | 只显示，不控制（太常见，容易误触发） |

手势分类模型里没有握拳，`gesture` 里的握拳不起作用。画面上会框出识别到的手：绿色表示没认出手势，黄色表示认出了手势，红色表示头正在跟随。

摄像头画面是 960×528 的 JPEG，经 WebSocket 传输。

## 升级

在「设置 → 升级」操作，先卸力：

- **升级应用**：上传编译生成的 `firmware/main_board/ESPP4-A/build/doitduck.bin`，大小不能超过 0x440000 字节。鸭子先检查镜像，再写入另一个程序槽并重启。新程序的板级初始化和网页服务都启动成功后才确认升级，否则自动回到旧版本。
- **升级模型**：用 `sh tools/pack_ota.sh models <版本> <模型文件...>` 打包，上传生成的 `.tar.gz`。可以打包动作模型和 `srmodels.bin`。只覆盖包里的同名文件，版本号记在 `versions.json`，安装后自动重启。

标定和其他用户数据都不受升级影响。`tools/pack_ota.sh app` 打的是 Cove-610 的升级包，不能用于 ESPP4-A。

## 恢复出厂

「设置 → 关于」显示版本和构建 ID。点「恢复出厂」前先卸力。恢复出厂会：

- 清除 `data/` 中的用户设置、导入的动作和叫声；
- 清除 Wi-Fi 和手柄配对；
- 保留舵机和 IMU 标定（`calibration.json`、`zero_pos.json`、`imu_level.json`）。

完成后重启，然后进入配网。

## 目录

```text
firmware/main_board/ESPP4-A/
├── main/
│   ├── main.c              启动、麦克风和巡检任务
│   └── services/           网页、配网、语音、手势、ToF、系统（升级、恢复出厂）
├── components/
│   ├── doitduck/           注册 doitduck/ 公共源码
│   ├── doitduck_port/      板级适配：存储、舵机串口、音频、摄像头、手部识别、蓝牙手柄、网络
│   └── p4_wireless/        无线模组驱动（预编译）
├── assets.cmake            生成 storage 分区内容
├── partitions.csv
└── sdkconfig.defaults
```
