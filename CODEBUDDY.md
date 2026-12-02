# CODEBUDDY.md

This file provides guidance to CodeBuddy Code when working with code in this repository.

## 项目概览

自制 ESP32-C2（ESP8684H2）桌面小方块。两块板：主板（USB-C、充电、LDO、CH340K 串口、OLED 座、蜂鸣器）和模组板（ESP32-C2 + 26 MHz 晶振 + MPU6500 + QMC5883L）。`firmware/` 是 ESP-IDF 工程，`hardware/` 是立创 EDA 工程与 PDF 原理图/数据手册，`assets/` 是表情精灵图。

当前固件功能：在 128x64 SSD1306 上绘制 9 种矢量线框表情，30 fps；表情完全由主机（CodeBuddy hooks）状态决定——未连接 `⌣ ⌣`、工作中按 `> <`/`> _`/`> <`/`_ <` 循环、完成或空闲 `^ ^`、提问与错误 `x x`。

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

`main/CMakeLists.txt` 把 6 个源文件编进同一个组件（`REQUIRES esp_driver_i2c esp_driver_gpio esp_driver_uart esp_timer esp_hw_support bt nvs_flash`），没有拆分组件：

- `main.c` — `app_main`：初始化 NVS、OLED、IMU、串口和 BLE，然后是无阻塞的 30 fps 循环（`esp_timer_get_time` 累加 `next_frame`，落后超过 100 ms 直接重同步）。负责表情选择/切换和串口日志，不做具体绘制。
- `face_link.c/.h` — 主机控制通道的共用解析层：UART0 和 BLE 的字节都喂给 `feed_bytes()`，解析 `E`/`B`/`PING`/`V`，回 `@` 开头的应答（`reply()` 同时写 UART 和 BLE notify）。只装 UART 驱动，不改 UART 参数。
- `ble_link.c/.h` — NimBLE GATT 外设：自定义 Service + RX(write)/TX(notify)，写回调只入队，主循环取字节；通知按 ATT MTU 分片。不配对、不加密。
- `robot_face.c/.h` — 只依赖 `ssd1306_line/pixel` 的纯几何绘制层。`robot_expr_t` 枚举对应精灵图的 9 种脸；`tline()` 用 4 px 平移描边模拟粗线。表情名字表也在这里（`robot_expr_name/parse`），日志和串口命令共用。
- `ssd1306.c/.h` — 硬件 I2C0 驱动 + 1 KB 帧缓冲（128x8 页式）+ Bresenham 画线 + 5x7 点阵文字（仅含 A/B/C/E/I/U 六个字形，为 "AI CUBE" 用）。`ssd1306_flush()` 设置列/页窗口后逐页写 128 字节。
- `mpu6500.c/.h` — 软件（GPIO bit-bang）I2C，约 100 kHz。

关键约束：

- **C2 只有 BLE 5.0，没有经典蓝牙**，所以不存在 SPP 通道；需要无线时只能走 BLE GATT。
- **C2 只有一个硬件 I2C**，OLED 占用 I2C0，所以 IMU 只能软件模拟。别试图把 MPU6500 挂到硬件总线上。
- OLED 初始化先按 400 kHz 探测，无 ACK 时删除总线并用 100 kHz 重建重试（`create_bus` 被调用两次，注意句柄生命周期）。
- 软件 I2C 初始化前必须 `bus_recover()`（9 个时钟 + STOP），否则从机拉住 SDA 会导致死锁。
- IMU 目前只初始化、不读取（倾斜反应已按需求移除，`mpu6500_read_accel` 保留备用）；不要在渲染循环里加慢速操作，会破坏 30 fps 节拍。
- **不要在 UART0 上调用 `uart_param_config`**：C2 + 26 MHz 下它按 40 MHz APB 算分频，波特率会和 console 对不上（115200 被实际跑成 74880），日志和命令全乱码。只调 `uart_driver_install()`，沿用 console 的 74880。
- UART0 同时是 console，控制命令从 RX 进、日志从 TX 出，互不影响；`@` 前缀用来和 `ESP_LOG` 行区分。

## 主机联动（CodeBuddy hooks）

`tools/` 是主机侧，不进固件。安装走 `tools/install.sh`：用户级装到
`~/.local/share/ai-cube/`，命令入口 `~/.local/bin/cube-face`，hooks 合并进
`~/.codebuddy/settings.json`（`--uninstall` 卸载）。项目级 `.codebuddy/settings.json`
不再使用——用户级和项目级 hooks 会合并执行，两处都配会重复触发。

- `tools/cube_link.py` — 串口协议层：候选串口枚举（by-id → ttyUSB/ttyACM）、open 前压低 DTR/RTS、发 `V` 握手并解析 `@V`。
- `tools/cube_ble.py` — BLE 传输层：后台 asyncio 线程跑 bleak（BlueZ），按 Service UUID 扫描、连接、订阅 notify、发 `V` 握手；同步接口给 daemon，扫描/重连不阻塞 hooks。
- `tools/cube_daemon.py` — 常驻进程，`--transport auto|serial|ble`（`CUBE_TRANSPORT`）。auto 先串口、失败才启动 BLE，当前通道失效时切换；`--port auto` 扫描候选口（`CUBE_PORT` 可覆盖），`CUBE_BLE_ADDR` 可固定方块。监听 `/tmp/cube.sock`（每连接一行命令），支持 `STATUS`（含 `transport=`）和 `QUIT`。必须常驻：hook 每次开串口/BLE 都太慢，CH340K 的 DTR/RTS 还可能让板子复位。
- `tools/cube_face.py` — hook 调用的瘦客户端，**永远退出 0 且默认不输出**（失败不能变成一个非 0 退出码去干扰 CodeBuddy），`--strict` 调试用；另有 `--doctor`（Python/pyserial/dialout/bleak/适配器/串口或 BLE 握手）、`--status`、`--stop`。
- `~/.codebuddy/settings.json` — 用户级 hooks，把 `SessionStart`/`UserPromptSubmit`/`PreToolUse`/`Notification`/`Stop` 等事件映射到表情；映射表是 `install.sh` 里的 `EVENTS`，改完重跑安装。

BLE 与串口共用同一套行协议；GATT RX 写入、TX notify，固件按 ATT MTU 分片、主机按 `\n` 重组。不配对也不加密，只适合可信环境。

守护进程会对「无 ttl」的保持型表情每 3 s 重发，因为固件 5 s 收不到命令就回默认 `⌣ ⌣`（`main.c` 的 `EXT_IDLE_US`），而模型连续输出时没有任何 hook 事件。

`SessionStart` 用 `cube_face.py happy --ensure-daemon` 自动拉起守护进程：socket 连不上时用 `subprocess.Popen(..., start_new_session=True)` 起一个脱离 hook 进程组的副本（stdin 为 DEVNULL，日志追加到 `/tmp/cube_daemon.log`），再等 socket 就绪。这样打开 CodeBuddy 就不用手动开 daemon；重复调用不会起第二个（socket 已被占用时 daemon 自己退出）。

协议：`E <name> [ttl_ms]`、`B <0|1>`、`PING`、`V`；应答 `@BOOT`/`@PONG`/`@V 2 cube <mac>`/`@ERR`，主机也兼容 `@V 1 cube`（旧固件）。串口 74880 和 BLE 承载同一套文本。

调试时 `idf.py monitor` 和守护进程抢同一个串口，烧录/看日志前先 `cube-face --stop`；BLE 通道不占串口，但同一台方块只允许一个 BLE 连接。

## 表情状态

固件没有轮播、不眨眼、也不响应倾斜，只按主机命令显示四类状态：

| 状态 | 表情（`robot_expr_t`） | 触发 |
| --- | --- | --- |
| 未连接 | `⌣ ⌣`（`LAUGH`，`main.c` 的 `IDLE_EXPR`） | 上电默认、5 s 无命令、`SessionEnd` |
| 工作中 | `> <`、`> _`、`> <`、`_ <` 循环（`k_work_faces[]`） | `UserPromptSubmit`、`PreToolUse`、`PreCompact`、`PostCompact` |
| 完成 / 空闲 | `^ ^`（`HAPPY`） | `SessionStart`、`Stop`、`SubagentStop`、`idle_prompt` |
| 提问 / 错误 | `x x`（`DEAD`） | `permission_prompt`、`PreToolUse` 的 `AskUserQuestion` |

- 状态优先级只有「主机命令 > 未连接」：收到 `E` 进入外部控制，`ttl_ms` 到期回 `HAPPY`，5 s 没有任何命令退回 `LAUGH`。
- `E work` 是伪表情：固件按固定间隔循环 `k_work_faces[]`（`main.c`，`WORK_FACE_MS` 默认 1000 ms），不依赖 hook 事件频率；`cube_face.py work` 只负责发这一条命令。
- `PreToolUse` 统一用 `cube_face.py --auto`：从 stdin 的 hook JSON 读 `tool_name`，`AskUserQuestion` 给 `x x`，其余走 `work`。
- 表情名字表在 `robot_face.c` 顶部，串口命令和日志共用。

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
- 开 BLE 后 app 从约 175 KB 涨到约 420 KB，1 MB 分区仍有余量；以后加 OTA 要重新分区。
- BLE 的 RF 校准数据存 NVS，`app_main` 必须先 `nvs_flash_init()`，否则每次开机都全量校准并报错。
- README 与代码细节有轻微漂移（例如线宽 README 写 3 px、代码是 `THICK 4`），以代码为准并顺手同步 README。
