# DoitDuck

基于 [Microduck](https://github.com/pollen-robotics/microduck) 的双足机器鸭。Microduck-kissqy 是 Microduck 的飞特 HD1910 舵机版本（原版使用 Dynamixel XL330）。DoitDuck 沿用它的机械结构、舵机和动作模型格式，换了主控，增加了网页控制、语音对话和视觉功能。

- 15 个总线舵机和总线 IMU，100 Hz 反馈，50 Hz 运行强化学习策略
- 行走、摔倒后自动起身、捡东西、翻跟头
- 浏览器控制：双摇杆、技能、摄像头画面、状态、标定向导、Wi-Fi 设置，中英文
- 语音唤醒，接入小智大模型，通过 MCP 控制动作
- 手势识别、ToF 测距（可选）、合成叫声、蓝牙手柄

## 主控

| 主控 | 连接板 | 系统 | 文档 |
| --- | --- | --- | --- |
| 四博 ESPP4-A（ESP32-P4） | ESPP4-A 连接板（[原理图](hardware/espp4a_adapter.pdf)） | ESP-IDF 6.2 | [ESPP4-A](docs/espp4a.md) |
| 四博智联 Cove-610（Hi3516CV610） | CV610 连接板（[原理图](hardware/cv610_adapter.pdf)） | Linux，V610-App-SDK | [Cove-610](docs/v610.md) |

连接板插在主控上，把主控串口转成半双工舵机总线，把电池电压降到 3.3 V，并引出 ToF 接口。

两块主控共用的网页、动作模型、小智、手柄和机身配置见[使用和配置](docs/usage.md)。

## 共用硬件

| 部件 | 说明 |
| --- | --- |
| 3D 打印件 | DoitDuck v1.4 结构件，两块主控通用。[打印文件](hardware/3d/doitduck_v1.4.3mf) · [打印说明](hardware/BOM.md#3d-打印) |
| 舵机 | 15 个飞特 HD1910 |
| IMU 小板 | ESP32-C2 + LSM6DSV16X，总线 ID 200，带电池接口、电源开关和 3 个舵机接口。[固件](firmware/imu_board/README.md) · [原理图](hardware/imu_board.pdf) |

| 舵机 ID | 关节 |
| --- | --- |
| 10–14 | 右腿：髋偏航、髋横滚、髋俯仰、膝、踝 |
| 20–24 | 左腿：同上 |
| 30–33 | 颈俯仰、头俯仰、头偏航、头横滚 |
| 34 | 嘴 |

新舵机用 [tools/servo_tool.py](tools/servo_tool.py) 设置 ID 和零位。物料见[物料清单](hardware/BOM.md)。

## 文档

- [ESPP4-A 主控](docs/espp4a.md) · [Cove-610 主控](docs/v610.md)
- [使用和配置](docs/usage.md)
- [训练动作模型](docs/training.md)
- [IMU 小板固件](firmware/imu_board/README.md)

## 目录

```text
doitduck/              公共机器人组件：运动、校准、指令、语音、手势、ToF、小智
firmware/main_board/   主控工程：ESPP4-A/、V610/
firmware/imu_board/    IMU 小板固件
robots/                机身配置
web/                   网页
sounds/                叫声和语音
models/                模型
tools/                 导入、生成、打包工具
hardware/              原理图、物料清单
docs/                  文档
```

## 致谢

感谢 Microduck 和 Microduck-kissqy 的作者开放设计和模型。第三方代码及许可见 [THIRD_PARTY.md](THIRD_PARTY.md)。

## 许可

[PolyForm Noncommercial License 1.0.0](LICENSE.md)，禁止商业使用。可修改和分享，分享时需附带 `LICENSE.md`；商业使用需另行获得授权。第三方组件遵循各自许可，见 [THIRD_PARTY.md](THIRD_PARTY.md)。
