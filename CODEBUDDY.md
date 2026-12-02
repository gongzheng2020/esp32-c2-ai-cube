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
- 没有测试、lint 或 CI，验证方式是编译 + 串口日志（`idf.py monitor`，74880）。C2 + 26 MHz 晶振时 IDF 把 console 固定成 74880，不是常见的 115200。
- `firmware/sdkconfig` 被 `.gitignore` 忽略，真正的板级配置以 `sdkconfig.defaults` 为准。重新生成 `sdkconfig` 后核对晶振（26 MHz）和 Flash（2 MB / DIO / 30 MHz）是否仍正确。
- 编译前若缺 `esptool`：系统 pip 指向清华镜像，需 `PIP_INDEX_URL=https://pypi.org/simple` 重装依赖。

## 固件架构

`main/CMakeLists.txt` 把 5 个源文件编进同一个组件（`REQUIRES esp_driver_i2c esp_driver_gpio esp_driver_uart esp_timer`），没有拆分组件：

- `main.c` — `app_main`：初始化 OLED 与 IMU，然后是无阻塞的 30 fps 循环（`esp_timer_get_time` 累加 `next_frame`，落后超过 100 ms 直接重同步）。负责表情选择/切换和串口日志，不做具体绘制。
- `face_link.c/.h` — UART0 上的主机控制通道：非阻塞收行、解析 `E`/`B`/`PING`/`V`，回 `@` 开头的应答。只装驱动，不改 UART 参数。
- `robot_face.c/.h` — 只依赖 `ssd1306_line/pixel` 的纯几何绘制层。`robot_expr_t` 枚举对应精灵图的 9 种脸；`tline()` 用 4 px 平移描边模拟粗线。表情名字表也在这里（`robot_expr_name/parse`），日志和串口命令共用。
- `ssd1306.c/.h` — 硬件 I2C0 驱动 + 1 KB 帧缓冲（128x8 页式）+ Bresenham 画线 + 5x7 点阵文字（仅含 A/B/C/E/I/U 六个字形，为 "AI CUBE" 用）。`ssd1306_flush()` 设置列/页窗口后逐页写 128 字节。
- `mpu6500.c/.h` — 软件（GPIO bit-bang）I2C，约 100 kHz。

关键约束：

- **C2 只有一个硬件 I2C**，OLED 占用 I2C0，所以 IMU 只能软件模拟。别试图把 MPU6500 挂到硬件总线上。
- OLED 初始化先按 400 kHz 探测，无 ACK 时删除总线并用 100 kHz 重建重试（`create_bus` 被调用两次，注意句柄生命周期）。
- 软件 I2C 初始化前必须 `bus_recover()`（9 个时钟 + STOP），否则从机拉住 SDA 会导致死锁。
- 每帧只读 6 字节加速度，软件 I2C 的开销可忽略；不要在这个循环里加慢速操作，会破坏 30 fps 节拍。
- **不要在 UART0 上调用 `uart_param_config`**：C2 + 26 MHz 下它按 40 MHz APB 算分频，波特率会和 console 对不上（115200 被实际跑成 74880），日志和命令全乱码。只调 `uart_driver_install()`，沿用 console 的 74880。
- UART0 同时是 console，控制命令从 RX 进、日志从 TX 出，互不影响；`@` 前缀用来和 `ESP_LOG` 行区分。

## 主机联动（CodeBuddy hooks）

`tools/` 是主机侧，不进固件：

- `tools/cube_daemon.py` — 常驻进程，持有 `/dev/ttyUSB0`，监听 `/tmp/cube.sock`（Unix socket，每连接一行命令）。必须常驻：`PreToolUse` hook 会阻塞工具执行，每次开串口几十毫秒太慢；CH340K 的 DTR/RTS 还可能让板子复位。打开端口后把 `dtr`/`rts` 拉成 False。
- `tools/cube_face.py` — hook 调用的瘦客户端，**永远退出 0 且默认不输出**（失败不能变成一个非 0 退出码去干扰 CodeBuddy），`--strict` 调试用。
- `.codebuddy/settings.json` — 项目级 hooks，把 `SessionStart`/`UserPromptSubmit`/`PreToolUse`/`Notification`/`Stop` 等事件映射到表情。改映射改这里。

守护进程会对「无 ttl」的保持型表情每 3 s 重发，因为固件 5 s 收不到命令就回演示轮播（`main.c` 的 `EXT_IDLE_US`），而模型连续输出时没有任何 hook 事件。

协议：`E <name> [ttl_ms]`、`B <0|1>`、`PING`、`V`；应答 `@BOOT`/`@PONG`/`@V 1 cube`/`@ERR`。

调试时 `idf.py monitor` 和守护进程抢同一个串口，烧录/看日志前先停掉守护进程。

## 表情播放的两套模式

`main.c:23` 的 `REVIEW_MODE` 编译期开关：

- `1`（当前）：审阅模式，每表情 90 帧（3 s）顺序播放，不眨眼、不被倾斜打断。
- `0`：自动模式，同样 2.5～3 s 切换，每 96 帧眨眼 4 帧；且 `|roll|` 或 `|pitch| > 0.6 rad` 时临时切到惊讶脸。

改表情顺序/时长改 `k_cycle[]`、`FRAMES_PER_EXPR`；表情名字表在 `robot_face.c` 顶部（串口命令和日志共用）。倾斜滤波系数是 `main.c:77-78` 的 0.85/0.15 一阶低通。

优先级是「主机命令 > 倾斜 > 演示轮播」：收到 `E`/`B` 后进入外部控制，`ttl_ms` 到期回 neutral，5 s 没有任何命令则退回演示轮播；外部控制期间倾斜仍可临时盖成 `surprised`。B 命令的强制眨眼在退回演示时被清除。

## 硬件引脚（硬编码在 `main.c` 顶部）

| 设备 | 引脚 | 备注 |
| --- | --- | --- |
| OLED SSD1306 | SDA=GPIO5, SCL=GPIO4 | 硬件 I2C0，0x3C |
| MPU6500 | SDA=GPIO18, SCL=GPIO10 | 软件 I2C，0x69（AD0 接 3V3） |
| QMC5883L | 同 IMU 总线 | 0x0D，**尚未实现** |
| 串口 | TX=GPIO20, RX=GPIO19 | 74880（C2 + 26 MHz 的 console 默认值） |

IMU 总线在原理图上没有外部上拉，靠内部约 45 kΩ 上拉工作；长期稳定性建议补 4.7k~10k 上拉。

## 已知注意事项

- 晶振配置错误（默认 40 MHz）会让串口全乱码，看起来像固件没跑。
- Flash 频率 60 MHz 起不来，固定 30 MHz。
- README 与代码细节有轻微漂移（例如线宽 README 写 3 px、代码是 `THICK 4`），以代码为准并顺手同步 README。
