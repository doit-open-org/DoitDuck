# 使用和配置

两块主控共用的部分。Cove-610 的配网、语音、手势和升级见 [Cove-610](v610.md)，ESPP4-A 的见 `ESPP4-A` 分支。

## 网页

浏览器打开 `http://<IP>/`，手机和电脑都能用。

| 页面 | 内容 |
| --- | --- |
| 控制 | 摄像头、模式（卸力、仅推理、站好、行走）、摇杆、技能、语音命令 |
| 动作 | 导入、验证、删除动作模型 |
| 状态 | 姿态、舵机、IMU、ToF、运行频率 |
| 维护 | 标定向导、舵机工具、标定数据导入导出 |
| 设置 | Wi-Fi、动作平滑、音量、小智、语音命令、手柄、升级、许可 |

PC 版不需要板子，可以用来调试网页和指令：

```sh
cmake -S firmware/main_board/V610/pc -B build/pc && cmake --build build/pc
cd build/pc && ./doitduck          # http://localhost:9527
```

## 动作模型

行走、起身、技能（见 `robots/microduck.json`）的模型不随仓库提供，自己训练（见[训练动作模型](training.md)）或转换。动作模型由 ONNX 和 `manifest.json` 转换而来，只需 Python 标准库：

```sh
python3 tools/import_policy.py policy.onnx manifest.json --out models/microduck_walk.bin
python3 tools/import_policy.py policy.onnx manifest.json --host <IP>   # 导入到运行中的鸭子
```

也可以在网页「动作」页导入。

- 导入的动作在网页上标为已验证后，语音、小智、手柄才能调用。
- 替换行走、起身前先卸力。
- `manifest` 的 `robot.model` 必须在 `policy.compatible_models` 中。

## 小智

唤醒后开始和小智对话，也可以在「控制」页点「唤醒」，对话中点「挂断」结束。

**激活**：首次使用在「设置 → 小智」获取 6 位激活码，到 [xiaozhi.me](https://xiaozhi.me) 添加设备。设备号是 Wi-Fi MAC，恢复出厂后不变。

**连接**：服务器下发 MQTT 配置时走 MQTT + UDP（音频 AES-128-CTR 加密，丢包时由 Opus 补帧），否则走 WebSocket。

**MCP 工具**：

| 工具 | 作用 |
| --- | --- |
| `self.get_device_status` | 音量、电量、Wi-Fi 信号、芯片温度 |
| `self.audio_speaker.set_volume` | 设置音量 0–100 |
| `self.duck.get_status` | 模式、是否站立或摔倒、当前动作、电池电压 |
| `self.duck.get_network` | Wi-Fi、IP、控制台地址、热点、MAC |
| `self.duck.stand` / `rest` / `stop` | 站起、趴下卸力、停下 |
| `self.duck.walk` / `turn` | 前后左右走或原地转 1–5 秒 |
| `self.duck.do_action` | 做已验证的动作 |
| `self.duck.look` / `mouth` / `quack` | 转头、张闭嘴、叫一声 |
| `self.camera.take_photo` | 拍照，由服务器的视觉模型解读 |

电量取自舵机电压，按 2S 锂电 `low_battery_v`（6.6 V）到 8.4 V 换算。

## 手柄

支持 BLE 蓝牙手柄，在「设置 → 手柄」配对。ShanWan Q34B 拨到 D 档：关机时按 Pair 开机并进入配对，开机时按 Pair 关机，关机时按 Home 开机并回连。

- 左摇杆走路（前后、转向），右摇杆控制头部（抬头、转头）；按住 LT 时分别改为平移和伸缩脖子、歪头。
- START 走路 / 站立，⧉ 急停，RT 按住张嘴，X / Y 技能。
- 按键在 `gamepad.buttons` 中配置，`"lt+x"` 表示按住 LT 再按 X；摇杆动作有 `walk`、`walk_side`、`look`、`neck_tilt`。

## ToF 和叫声

- ToF：开机自动检测，卸力时测距，「状态」页显示 8×8 距离图。
- 叫声：由 `tools/gen_sounds.py` 生成，`--seed` 更换音色；事件和主动叫在 `sounds` 中配置；网页可上传 16 kHz 单声道 WAV。

## 机身配置 `robots/*.json`

| 字段 | 说明 |
| --- | --- |
| `motors.ids` / `names` / `home_deg` | 舵机 ID、名称、默认站姿（度） |
| `motors.kp` / `kd` / `mouth_kp` / `kp_by_id` | 舵机增益，`kp_by_id` 单独设置，如 `{ "30": 12 }` |
| `imu.axis_map` / `axis_sign` | IMU 轴到机身轴的映射 |
| `policy.policies` | 动作列表；`doitduck` 字段可设标签、平滑 `alpha`、张嘴 `mouth_deg` / `mouth_until`、`hold_recovery`、`home_deg` |
| `policy.smoothing` / `smoothing_head` | 腿、头的动作平滑默认值 |
| `policy.fall` / `stand` | 摔倒和站稳判定 |
| `limits` | 各控制来源的最大速度 `[前后, 平移, 转向]`（m/s、m/s、rad/s）；`accel` 是每秒最多增加的速度，减速快一倍，0 为不限制 |
| `voice` / `gesture` / `gamepad` / `head_presets` | 语音命令、手势、手柄按键、头部预设 |
| `sounds` | 事件叫声和主动叫 |
| `low_battery_v` | 低电量阈值（默认 6.6 V），低于时提示，且不能上力 |
| `xiaozhi` | 启用开关、OTA 地址、`window_s`（多少秒没人说话就结束对话，默认 8） |
