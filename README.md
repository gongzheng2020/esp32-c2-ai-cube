# ESP32-C2 AI Cube

一个自制的 ESP32-C2 桌面小方块：分体式设计，主板负责供电、充电、USB 串口和 OLED 接口，模组板集成 ESP32-C2、六轴 IMU 和磁力计。

当前固件（`firmware/`）在 128x64 OLED 上绘制线框立方体，并根据板子倾斜实时转动。

![演示](assets/demo.webp)

| 主板                                       | 模组板                                    |
| ------------------------------------------ | ----------------------------------------- |
| ![主板](hardware/imgs/mother_board_3d.png) | ![模组板](hardware/imgs/imu_board_3d.png) |

## 硬件

### 架构

- **主板**：USB-C 输入，ME4057 锂电池充电 + RT9013 LDO，CH340K USB 串口，有源蜂鸣器（S8050 驱动），4 针 OLED 座，12 针 1.27 mm 模组座
- **模组板**：ESP8684H2（ESP32-C2）+ 26 MHz 晶振 + PCB 天线 + MPU6500 + QMC5883L，通过 12 针排针插在主板上

### 主要参数

| 项目  | 参数                                       |
| ----- | ------------------------------------------ |
| 芯片  | ESP8684H2（ESP32-C2），RISC-V 单核 120 MHz |
| Flash | 2 MB，DIO，30 MHz                          |
| 晶振  | **26 MHz**（不是默认的 40 MHz）      |
| 无线  | Wi-Fi 4 + BLE 5.0（无经典蓝牙）            |

### 引脚与总线

| 设备                | 接口              | 引脚                   | 地址               |
| ------------------- | ----------------- | ---------------------- | ------------------ |
| OLED SSD1306 128x64 | I2C（硬件 I2C0）  | SDA=GPIO5，SCL=GPIO4   | 0x3C               |
| MPU6500 六轴        | I2C（GPIO 模拟）  | SDA=GPIO18，SCL=GPIO10 | 0x69（AD0 接 3V3） |
| QMC5883L 磁力计     | 与 MPU6500 同总线 | 同上                   | 0x0D               |
| 调试串口            | UART0 → CH340    | TX=GPIO20，RX=GPIO19   | 74880              |
| 蜂鸣器              | GPIO（经 S8050）  | P1                     | -                  |
| 电池采样            | ADC               | P0                     | -                  |

模组板 12 针排针（从上到下）：

```
3V3  3V3  EN  P5  BOOT  P4
TX   P1   RX  P0  GND   GND
```

### 原理图与 PCB

`hardware/` 下是立创 EDA 工程：

- `ProPrj_mother_board_pcb.epro2` / `ProPrj_imu_board_pcb.epro2`：工程文件
- `SCH_mother_board.pdf` / `SCH_imu_board.pdf`：原理图
- `imgs/`：PCB 布局图与 3D 预览

## 软件

`firmware/` 是 ESP-IDF 工程。

### 目录结构

```
firmware/
├── CMakeLists.txt
├── sdkconfig.defaults   # 板级配置，优先级最高
└── main/
    ├── CMakeLists.txt
    ├── main.c           # app_main：表情调度 + 30 fps 渲染循环
    ├── face_link.c/.h   # UART0 / BLE 共用的行协议解析
    ├── ble_link.c/.h    # BLE GATT 外设（NimBLE），透传同一套协议
    ├── robot_face.c/.h  # 表情绘制（矢量线条）
    ├── ssd1306.c/.h     # SSD1306 驱动、帧缓冲、画线、5x7 文字
    └── mpu6500.c/.h     # 软件 I2C + MPU6500 初始化与读数

tools/
├── cube_link.py         # 串口扫描、安全打开、V 握手协议层
├── cube_ble.py          # BLE 传输层（bleak / BlueZ）
├── cube_daemon.py       # 常驻进程：持有串口或 BLE + 本地 socket
├── cube_face.py         # hook 客户端，兼 --doctor/--status/--stop
├── install.sh           # 用户级安装 / 卸载
└── requirements.txt
```

### 实现要点

- OLED 用硬件 I2C0，400 kHz，探测失败自动退回 100 kHz
- C2 只有 **一个硬件 I2C**，MPU6500 用 GPIO 模拟（每帧只读 6 字节，开销可忽略）
- 表情按精灵图的几何重绘成矢量线条（3 px 粗），比直接缩小位图更适合 1-bit 屏
- 表情只由主机状态决定，不再轮播、不眨眼、不受倾斜影响（IMU 仍初始化，留待以后用）
- BLE 用 NimBLE 只开外设 + 广播角色；按当前 ATT MTU 分片 notify，主机按行重组
- 软件 I2C 初始化前做一次总线恢复（9 个时钟 + STOP），避免从机拉住 SDA

### 接入 CodeBuddy（表情联动）

固件通过 UART0 接收表情命令，主机侧工具在 `tools/`（不编进固件）：

```
CodeBuddy hook → cube-face → /tmp/cube.sock → cube_daemon → UART0 74880 → cube
```

#### 一键安装（用户级）

```bash
./tools/install.sh
```

脚本会检查 Python ≥ 3.7 和 pyserial（缺了会尝试 `pip install --user`），把四个
Python 文件装到 `~/.local/share/ai-cube/`，命令入口写到 `~/.local/bin/cube-face`，
再把 hooks **合并**进用户级 `~/.codebuddy/settings.json`（先备份为
`settings.json.bak.<时间戳>`，只替换命令里带本包标记的条目）。装完重开 CodeBuddy
即对所有项目生效；升级时重跑脚本，卸载用 `./tools/install.sh --uninstall`。
BLE 需要 `bleak`（脚本会尝试安装，失败只影响 BLE，串口照常）。

用户级和项目级 hooks 是**合并**执行的，两处都配会把每条命令触发两次；如果以前配过
项目级 `.codebuddy/settings.json`，迁到全局后把它删掉（安装脚本会提示）。

#### 串口扫描与握手

守护进程不再写死 `/dev/ttyUSB0`。默认 `--port auto`：按
`/dev/serial/by-id/usb-1a86_*` → `/dev/ttyUSB*` → `/dev/ttyACM*` 的顺序扫描，对每个
候选口发 `V`，收到 `@V ... cube` 才绑定，所以换 USB 口、同时插着别的 CH340 设备都
不会认错；板子拔掉后每 3 s 重新扫描。要固定端口时用环境变量或参数：

```bash
CUBE_PORT=/dev/ttyUSB1 cube-face --doctor
```

打开端口可能让板子复位一次（日志里出现 `@BOOT`），握手窗口会忽略启动日志并重发 `V`。

#### 蓝牙（BLE）

串口之外还有一条 BLE 通道，承载同一套文本协议。方块广播 `AI-CUBE-XXXX`，
主机按 GATT Service UUID 扫描并连接；**不配对、不加密**，附近的人都能连上改表情。

- `CUBE_TRANSPORT=auto`（默认）：串口能握手就用串口，串口不可用时自动连 BLE；
  当前通道失效会切到另一条，但重新插上 USB 不会立刻从 BLE 切回串口，等 BLE 断开后才会
- `CUBE_TRANSPORT=serial` / `ble`：强制单通道；`CUBE_BLE_ADDR=<地址>` 固定某台方块
- BLE 只用于运行时控制，烧录和看日志仍然走串口
- 连上后 `cube-face --status` 会显示 `transport=ble`、BLE 地址和 MTU

#### 自检与日常命令

```bash
cube-face --doctor    # Python / pyserial / dialout / 扫描握手，一步到位
cube-face --status    # 守护进程绑定的端口和设备标识
cube-face --stop      # 停守护进程（烧录或看串口日志前必须停）
cube-face happy 2000  # 2 s 后回落 happy
cube-face work        # 进入工作模式，固件每 1 s 自行轮换三张脸
```

守护进程不用手动开：`SessionStart` hook 会执行 `cube-face happy --ensure-daemon`，
socket 不可达就拉起一个脱离 hook 进程组的副本，日志写到 `/tmp/cube_daemon.log`。
hook 只往 socket 写一行就返回，不会拖慢工具调用。

#### hooks 映射

四类状态：

| 状态                  | 表情                                    | 触发                                                                       |
| --------------------- | --------------------------------------- | -------------------------------------------------------------------------- |
| 未连接 / 没有主机命令 | `⌣ ⌣`（laugh）                      | 固件默认脸、`SessionEnd`                                                 |
| 工作中                | `> <`、`> _`、`> <`、`_ <` 循环 | `UserPromptSubmit`、`PreToolUse`、`PreCompact`、`PostCompact`      |
| 完成 / 无动作         | `^ ^`（happy）                        | `Stop`、`SubagentStop`、`SessionStart`、`Notification` idle_prompt |
| 提问 / 错误           | `x x`（dead）                         | `Notification` permission_prompt、`PreToolUse` AskUserQuestion         |

`cube-face work` 只是发一条 `E work`，表情序列由固件按固定间隔（`main.c` 的 `WORK_FACE_MS`，默认 1000 ms）自己播放，和 hook 触发频率无关。`PreToolUse` 统一用 `--auto` 读 hook JSON，遇到 `AskUserQuestion` 才切 `x x`。

协议是一行一条、`\n` 结尾的文本，串口和 BLE 完全一致：

| 方向         | 命令                                                | 说明                                                                 |
| ------------ | --------------------------------------------------- | -------------------------------------------------------------------- |
| 主机 → 固件 | `E <name> [ttl_ms]`                               | 切表情；ttl 到期回 `^ ^`，省略或 0 表示保持                        |
|              | `E work`                                          | 进入工作模式，固件按 `WORK_FACE_MS` 轮换三张脸（忽略 ttl）         |
|              | `B <0\|1>`                                         | 强制不眨眼 / 眨眼                                                    |
|              | `PING`、`V`                                     | 心跳、查版本                                                         |
| 固件 → 主机 | `@BOOT`、`@PONG`、`@V 2 cube <mac>`、`@ERR` | 以 `@` 开头，和 ESP_LOG 日志区分；主机也兼容旧固件的 `@V 1 cube` |

注意：

- **`idf.py monitor` 和守护进程抢同一个串口**，烧录或看日志前先 `cube-face --stop`。
- 首次打开端口时 CH340K 的 DTR/RTS 可能让板子复位一次，之后不会；`--doctor` 直连扫描也会这样。
- 固件 5 s 收不到命令就认为主机掉线、回到 `⌣ ⌣`；守护进程会对「无 ttl」的保持型表情每 3 s 重发一次，所以模型长时间输出也不会掉回默认脸。
- BLE 是开放读写，没有配对和鉴权；它只适合自己桌面上的设备，别当成安全通道。
- UART0 同时是 console，**不要**在固件里调用 `uart_param_config`：C2 + 26 MHz 下它按 40 MHz APB 算分频，实际速率和 console 对不上，日志会全乱码。沿用 console 的 74880 即可（IDF 在 `esp_system/Kconfig` 里为这个组合写死了 74880，且该选项没有 prompt，`sdkconfig.defaults` 改不动）。

## 开发环境

- ESP-IDF **v5.5.6**，安装在 `~/esp/esp-idf`
- 工具链在 `~/.espressif`
- Python 3.12（IDF 需要 3.9+，系统自带的 3.8 不行）

```bash
source ~/esp/esp-idf/export.sh
```

## 构建与烧录

**构建目录必须是纯 ASCII 路径**，不能放在工程目录里：

```bash
cd ~/文档/esp32-c2-ai-cube/firmware
idf.py -B /home/gz/idf-build-c2 -p /dev/ttyUSB0 flash monitor
```

原因：工程目录名含中文「文档」，RISC-V GCC 在解析 `-specs` 路径时会把非 ASCII 字符弄坏（变成 `\x0a`），链接阶段报 `cannot read spec file`。

只编译：

```bash
idf.py -B /home/gz/idf-build-c2 build
```

## 配置要点

`sdkconfig.defaults` 里固定了这几点，改动前请确认：

```
CONFIG_ESPTOOLPY_FLASHSIZE_2MB=y     # 板载 2 MB Flash
CONFIG_ESPTOOLPY_FLASHMODE_DIO=y
CONFIG_ESPTOOLPY_FLASHFREQ_30M=y     # 60 MHz 起不来
CONFIG_XTAL_FREQ_26=y                # 板子是 26 MHz 晶振
CONFIG_PARTITION_TABLE_SINGLE_APP=y  # 单 app 分区，OTA 时再改
```

**晶振这一项配错会导致串口全是乱码**（IDF 默认按 40 MHz 算 UART 分频），看起来像固件没跑起来。

## 已知问题

- 系统 pip 指向清华镜像，镜像里没有 `esptool`，重装 IDF 时要加
  `PIP_INDEX_URL=https://pypi.org/simple`，否则 `install.sh` 会卡住。
- 开 BLE 后 app 约 420 KB，1 MB 分区仍有余量；以后加 OTA 需要重新分区。
- 重新生成 `sdkconfig` 后请核对晶振和 Flash 配置是否仍为 26 MHz / 2 MB。
- IMU 那条总线在原理图上**没有外部上拉电阻**，依靠芯片内部上拉（约 45 kΩ）工作；长期稳定性建议补 4.7k~10k 上拉到 3V3。

## 路线图

- [X] OLED 线框立方体（已由表情动画替代，代码见 git 历史）
- [X] MPU6500 倾斜跟随
- [X] 机器人表情动画（复刻自 `assets/codex-spritesheet-v6.webp`）
- [X] 接入 CodeBuddy：按工作阶段切换表情
- [X] Wi-Fi / BLE
- [ ] QMC5883L 偏航角（磁力计）
