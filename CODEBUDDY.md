# CODEBUDDY.md

This file provides guidance to CodeBuddy Code when working with code in this repository.

## 项目概览

自制 ESP32-C2（ESP8684H2）桌面小方块。两块板：主板（USB-C、充电、LDO、CH340K 串口、OLED 座、蜂鸣器）和模组板（ESP32-C2 + 26 MHz 晶振 + MPU6500 + QMC5883L）。`firmware/` 是 ESP-IDF 工程，`hardware/` 是立创 EDA 工程与 PDF 原理图/数据手册，`assets/` 是表情精灵图。

当前固件功能：在 128x64 SSD1306 上绘制 9 种矢量线框表情，30 fps；读取 MPU6500 加速度计算 roll/pitch，自动模式下随倾斜切换表情。

## 构建与烧录

```bash
source ~/esp/esp-idf/export.sh     # ESP-IDF v5.5.6，工具链在 ~/.espressif
cd firmware
idf.py -B /home/gz/idf-build-c2 build          # 只编译
idf.py -B /home/gz/idf-build-c2 -p /dev/ttyUSB0 flash monitor
```

- **构建目录必须在纯 ASCII 路径**（`-B /home/gz/idf-build-c2`）。工程目录名含「文档」，RISC-V GCC 解析 `-specs` 时会把非 ASCII 字符弄坏，链接阶段报 `cannot read spec file`。
- 没有测试、lint 或 CI，验证方式是编译 + 串口日志（`idf.py monitor`，115200）。
- `firmware/sdkconfig` 被 `.gitignore` 忽略，真正的板级配置以 `sdkconfig.defaults` 为准。重新生成 `sdkconfig` 后核对晶振（26 MHz）和 Flash（2 MB / DIO / 30 MHz）是否仍正确。
- 编译前若缺 `esptool`：系统 pip 指向清华镜像，需 `PIP_INDEX_URL=https://pypi.org/simple` 重装依赖。

## 固件架构

`main/CMakeLists.txt` 把 4 个源文件编进同一个组件（`REQUIRES esp_driver_i2c esp_driver_gpio esp_timer`），没有拆分组件：

- `main.c` — `app_main`：初始化 OLED 与 IMU，然后是无阻塞的 30 fps 循环（`esp_timer_get_time` 累加 `next_frame`，落后超过 100 ms 直接重同步）。负责表情选择/切换和串口日志，不做具体绘制。
- `robot_face.c/.h` — 只依赖 `ssd1306_line/pixel` 的纯几何绘制层。`robot_expr_t` 枚举对应精灵图的 9 种脸；`tline()` 用 4 px 平移描边模拟粗线。
- `ssd1306.c/.h` — 硬件 I2C0 驱动 + 1 KB 帧缓冲（128x8 页式）+ Bresenham 画线 + 5x7 点阵文字（仅含 A/B/C/E/I/U 六个字形，为 "AI CUBE" 用）。`ssd1306_flush()` 设置列/页窗口后逐页写 128 字节。
- `mpu6500.c/.h` — 软件（GPIO bit-bang）I2C，约 100 kHz。

关键约束：

- **C2 只有一个硬件 I2C**，OLED 占用 I2C0，所以 IMU 只能软件模拟。别试图把 MPU6500 挂到硬件总线上。
- OLED 初始化先按 400 kHz 探测，无 ACK 时删除总线并用 100 kHz 重建重试（`create_bus` 被调用两次，注意句柄生命周期）。
- 软件 I2C 初始化前必须 `bus_recover()`（9 个时钟 + STOP），否则从机拉住 SDA 会导致死锁。
- 每帧只读 6 字节加速度，软件 I2C 的开销可忽略；不要在这个循环里加慢速操作，会破坏 30 fps 节拍。

## 表情播放的两套模式

`main.c:23` 的 `REVIEW_MODE` 编译期开关：

- `1`（当前）：审阅模式，每表情 90 帧（3 s）顺序播放，不眨眼、不被倾斜打断。
- `0`：自动模式，同样 2.5～3 s 切换，每 96 帧眨眼 4 帧；且 `|roll|` 或 `|pitch| > 0.6 rad` 时临时切到惊讶脸。

改表情顺序/时长改 `k_cycle[]`、`k_names[]`、`FRAMES_PER_EXPR`；倾斜滤波系数是 `main.c:77-78` 的 0.85/0.15 一阶低通。

## 硬件引脚（硬编码在 `main.c` 顶部）

| 设备 | 引脚 | 备注 |
| --- | --- | --- |
| OLED SSD1306 | SDA=GPIO5, SCL=GPIO4 | 硬件 I2C0，0x3C |
| MPU6500 | SDA=GPIO18, SCL=GPIO10 | 软件 I2C，0x69（AD0 接 3V3） |
| QMC5883L | 同 IMU 总线 | 0x0D，**尚未实现** |
| 串口 | TX=GPIO20, RX=GPIO19 | 115200 |

IMU 总线在原理图上没有外部上拉，靠内部约 45 kΩ 上拉工作；长期稳定性建议补 4.7k~10k 上拉。

## 已知注意事项

- 晶振配置错误（默认 40 MHz）会让串口全乱码，看起来像固件没跑。
- Flash 频率 60 MHz 起不来，固定 30 MHz。
- README 与代码细节有轻微漂移（例如线宽 README 写 3 px、代码是 `THICK 4`），以代码为准并顺手同步 README。
