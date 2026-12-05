# ESP32-S3 最小 FreeRTOS

ESP32-S3 ROM 从 Flash 地址 `0x0` 加载镜像。工程内的 C 和汇编代码负责 BSS 初始化、中断向量、Xtensa call0 任务切换、CCOMPARE0 系统节拍和 UART0 输出。FreeRTOS 在单核上运行，两个应用任务和空闲任务的栈使用静态内存。

## 目录

| 路径 | 用途 |
| --- | --- |
| `freertos/` | 当前构建需要的 FreeRTOS V11.1.0+ 源码、头文件和 MIT 许可证 |
| `port/esp32s3/` | 启动汇编、板级初始化、链接脚本和 FreeRTOS 移植层 |
| `app/` | FreeRTOS 任务入口、Wi-Fi 扫描、STA 和 AP |
| `drivers/` | UART0 驱动，`drivers/wifi/` 存放 ESP32-S3 PHY/MAC 驱动及寄存器配置 |
| `net/wifi/` | Beacon 解析、WPA2 握手和 CCMP 加解密 |
| `net/ipv4/` | STA 和 AP 的 DHCP、ARP 与 ICMP 处理 |
| `tools/` | 串口配网脚本、本机独立 Xtensa 工具链和 esptool |
| `build/` | 构建时生成的 ELF、链接映射、固件镜像及中间文件 |

## 构建与烧录

从工程根目录运行。工具链默认位于 `tools/xtensa-esp-elf/bin`，esptool 位于 `tools/esptool-venv/bin/esptool`。已有工具安装在其他位置时，可以用 `TC` 和 `ESPTOOL` 指定路径。

```sh
make -j6
make flash PORT=/dev/cu.usbmodem5B140512201
picocom --baud 115200 --flow n /dev/cu.usbmodem5B140512201
```

固件是 `build/app.bin`，目标板使用 40 MHz 晶振、16 MB Flash 和 DIO 模式。`make V=1` 显示编译命令。清理指定模式时，给 `make clean` 传入与构建时相同的参数，例如 `make WIFI_STA=1 clean`。烧录前关闭占用目标串口的监视器。

串口使用 ROM 初始化的 `115200 8N1`。复位后会看到 FreeRTOS 版本、CPU 时钟和 A、B 两个任务的计数。A 每 500 ms 输出一行，B 每 800 ms 输出一行。

## Wi-Fi 被动扫描

`WIFI_RX=1` 构建 `build/wifi-rx/app.bin`。固件使用工程自带的 FreeRTOS 运行扫描任务。A、B 周期任务在该构建中关闭。上电后，扫描任务启动基带 PLL，切换 APB 时钟，然后初始化接收链路和 MAC DMA 环。固件依次调谐 2.4 GHz 信道 1–13。每个成功调谐的信道监听 1 秒，射频 PLL 校准重试失败时跳过该信道。

```sh
make -j6 WIFI_RX=1
make WIFI_RX=1 flash PORT=/dev/cu.usbmodem5B140512201
```

ESP32-S3 的 MAC 校验并剥离 FCS，驱动根据 DMA 状态、接收元数据和帧长度提取 MPDU。每轮每个 BSSID 打印一次，包含 SSID、Beacon 通告的信道、RSN 认证类型和硬件 RSSI 原始读数。接收增益配置依据这块 ESP32-S3 v0.2 测试板的测量生成，RSSI 仍需校准。

真机复测收到 67 个有效 Beacon，识别 5 个 BSSID。目标 `Focalcrest-IoT` 的 BSSID 为 `b2:f8:ff:90:82:f2`，信道为 4，认证类型为 RSN-PSK。该轮扫描跳过了射频 PLL 校准超时的信道 7。

寄存器调试参考 [ESP32-S3 ROM 寄存器访问](https://github.com/espressif/esp-rom-elfs/releases/tag/20241011)、[esp32sim 的 MAC 实测](https://github.com/mikroverk/esp32sim/blob/main/docs/wifi-plan.md#what-was-reverse-engineered)、[ESP-SDR 的 S3 采样代码](https://github.com/ESPARGOS/esp-sdr/blob/main/main/targets/esp32s3/receiver.c)。

## WPA2-PSK 连接

`WIFI_STA=1` 使用同一份 FreeRTOS 和独立 Xtensa GCC 构建 `build/wifi-sta/app.bin`。这个构建固定使用 2.4 GHz 信道 4，默认连接 `Focalcrest-IoT` 的 `b2:f8:ff:90:82:f2`。使用 ESP32-S3 的原生 USB Serial/JTAG 端口。

```sh
make -j6 WIFI_STA=1
make WIFI_STA=1 flash PORT=/dev/cu.usbmodem21201
tools/esptool-venv/bin/python tools/wifi_join.py /dev/cu.usbmodem21201
```

输入密码后，脚本在电脑端派生 WPA2 主密钥，并通过串口将密钥和本次握手的随机数传入 RAM。固件完成 Probe、Open System 认证、关联和 WPA2 四次握手，然后使用 CCMP 加密收发数据。

串口出现 `WIFI_STA_DHCP_BOUND` 时，站点已取得 IPv4 地址。随后会用 ARP 解析默认网关，并发送 ICMP Echo。收到回复时打印 `WIFI_STA_GATEWAY_PING`。此构建包含用于配网验证的 DHCP、ARP 和 ICMP 功能。

## WPA2-PSK 热点

`WIFI_AP=1` 使用工程内的 FreeRTOS、Wi-Fi 驱动和独立 Xtensa GCC 构建 `build/wifi-ap/app.bin`。热点名称为 `ESP32-Xtensa-AP`，默认使用 2.4 GHz 信道 1。需要指定其他信道时，在构建和烧录命令中同时传入 `WIFI_AP_CHANNEL`。例如，`WIFI_AP_CHANNEL=4` 生成 `build/wifi-ap-ch4/app.bin`。

```sh
make -j6 WIFI_AP=1
make WIFI_AP=1 flash PORT=/dev/cu.usbmodem21201
tools/esptool-venv/bin/python tools/wifi_ap.py /dev/cu.usbmodem21201
```

脚本提示输入 8–63 字符的 WPA2 密码，复位板子后通过原生 USB Serial/JTAG 将派生密钥和随机数传入 RAM。复位后需再次运行脚本。看到 `WIFI_AP_READY` 后，用刚设置的密码连接热点。

使用外置 USB 转 UART0 的板子时，在 AP 或站点的构建和烧录命令中加 `WIFI_UART0=1`，并把同一个串口路径传给配置脚本。UART0 热点固件生成在 `build/wifi-ap-uart0/app.bin`。

热点支持一个客户端。AP 每 50 TU 发送一次 Beacon，根据 MAC 发送结果重试单播帧，并通过 TIM 通告休眠客户端的待发帧。DHCP 分配 `192.168.4.2/24`，网关为 `192.168.4.1`。串口记录认证、关联、WPA2 握手、DHCP 应答及发送重试。客户端可以 Ping `192.168.4.1` 验证本地链路。此模式提供本地网络，公网转发尚未实现。

在信道 1 上，macOS 的三轮冷启动复测均在首次定向扫描找到热点，并完成 WPA2 连接和 DHCP。每轮发送 50 个 Ping，其中 10 个在空闲 6 秒后发送。共收到 150 个回复，最大往返时延约 173 毫秒。

## STA 与 AP 共存

`WIFI_AP_STA=1` 在同一套射频和 DMA 上运行两个 MAC 接口。双模式默认使用信道 4。构建时用 `WIFI_AP_CHANNEL` 指定上游 BSSID 所在的信道，热点与上游在同一信道上工作。

```sh
make -j6 WIFI_AP_STA=1 WIFI_AP_CHANNEL=4
make WIFI_AP_STA=1 WIFI_AP_CHANNEL=4 flash PORT=/dev/cu.usbmodem21201
tools/esptool-venv/bin/python tools/wifi_ap.py /dev/cu.usbmodem21201 --sta-ssid Focalcrest-IoT --sta-bssid b2:f8:ff:90:82:f2
```

脚本分别提示输入热点和上游的密码。热点继续给本地客户端分配 `192.168.4.2/24`，STA 则从上游获取地址。两侧各自收发 IPv4 流量，转发、桥接和 NAT 尚未实现。使用双模式时，上游子网应与热点子网区分开。

`WIFI_RATE_TEST=1` 生成独立的测试镜像。STA 拿到上游地址且能 Ping 通网关后，通过串口发送 `L`、`M` 或 `R` 开始 8 秒的 ICMP 测试，300 字节有效负载的发送间隔分别为 30、12 或 6 毫秒。`WIFI_STA_RATE_DONE` 记录计划发送数 `scheduled`、实际提交数 `sent` 和唯一回复数 `received`。比较并发性能时，同时看 `received / sent` 和 `received / scheduled`，后者把错过的发送时隙和发送队列满造成的损失纳入统计。AP 方向可从已连接的客户端向 `192.168.4.1` 发同等大小的 ICMP 请求，统计收到的回复和往返时延。

初版用同一块板在信道 4 测得以下 ICMP 回显有效速率。每个唯一回复计入一次 300 字节有效载荷，单位为 kbit/s。

| 目标发包间隔 | 独立 AP | 独立 STA | 同时传输时的 AP | 同时传输时的 STA |
| --- | ---: | ---: | ---: | ---: |
| 30 ms | 62.7 | 58.2 | 51.0 | 29.1 |
| 12 ms | 66.3 | 106.8 | 48.0 | 19.8 |
| 6 ms | 72.9 | 115.8 | 6.3 | 20.4 |

30 毫秒档中，双模式只给 AP 发流量时为 62.1 kbit/s。两条链路同时传输时，有效速率下降。6 毫秒档的 AP 往返时延第 95 百分位约为 7.75 秒。

AP Beacon 和关联回复通告 802.11b/g 速率。客户端支持 6 Mbit/s 时，AP 的长单播加密帧可以用 OFDM 发送。AP 单模式使用 8 个待发位置，OFDM 首次等待约 3 ms。双模式使用 32 个 RX DMA 描述符和 24 个 AP 待发位置。软件先写入发送描述符，再启用硬件队列。长单播加密帧异步等待，单次等待约 7.1 ms。连续四次首发确认后，AP 可以使用客户端通告的 12 Mbit/s，完成未确认或发生 MAC 错误时回到 6 Mbit/s。OFDM 发送完成但未确认时，重试由硬件退避调度，省去额外的 1 ms 软件等待。重试沿用原序列和 CCMP 包编号，继续重试受 18 ms 队列时限约束。到期的 Beacon 优先使用空闲硬件队列，最多等待约 2.5 ms。

STA 保留四个待发位置，按加密包编号的顺序逐帧提交和重试。长单播加密帧可以在独立的 MAC 硬件队列中等待，期间系统继续读取接收 DMA，AP 可以向自己的硬件队列提交帧。STA 在对端通告支持且连续确认四次首发后尝试 12 Mbit/s。首发未确认时，后续新帧的首发速率恢复到 6 Mbit/s。在 STA 单模式下，当前帧等待超时后以 6 Mbit/s 再试，MAC 完成但未确认时按对端通告回退至 2 或 1 Mbit/s CCK。重试沿用原帧序列号和 CCMP 包编号。测速按固定的目标间隔调度，繁忙时跳过错过的发送时隙。

双模式的 AP 单播 OFDM 和 STA OFDM 使用各自的硬件发送队列，等待期间继续处理 RX DMA。STA 的 OFDM 重试使用 6 Mbit/s，每次最多等待约 3 ms。第一次 OFDM 重试超时后可再尝试一次 OFDM，完成未确认或最后一次 OFDM 重试失败后可回退至 2 或 1 Mbit/s CCK。CCK 回退与 AP 协调使用共享队列。测速日志记录队列满载、错过的发送时隙及额外重试的确认数。400 ms 收包窗口截止后另观察 1 秒，迟到的回包单独报告。

CCMP 会话数据通过寄存器调用芯片的 AES 外设，自检失败时使用软件计算。双模式测速中的 `WIFI_AP_QUEUE` 记录入队、休眠期间入队、队列满载、队列峰值、延后重试、重试丢弃、额外重试确认、已生成的 ICMP 回复和最长队列停留时间。`WIFI_TX_STATS` 按首发和重传分别记录已确认、完成未确认、等待超时和 MAC 错误。`p95_ms` 统计成功收到的回显回复。

同一行还记录 AP 收到的受保护帧数、接收拒绝数、CCMP 重放和 MIC 拒绝数、MAC 确认的发送帧数以及队列中的待发帧数。这些计数覆盖测试期间的其他流量，ICMP 回显丢包率按测试端的唯一回包统计。

### 6 毫秒档复测

当前版本在信道 4 的首组三轮并发测试中，STA 丢包为 1.53%，按计划发送数计算的未回包比例为 3.20%。AP 丢包为 1.40%，三轮 P95 分别为 22.01、23.77 和 19.68 ms。同一镜像的再次复测中，STA 丢包为 1.76%，AP 丢包为 3.35%，AP 三轮 P95 分别为 34.25、24.70 和 19.01 ms。同一上游的最新 ESP-IDF 5.5.4 对照中，STA 和 AP 的丢包分别为 3.10% 和 0.30%。

同一块板在信道 4 上，以 6 毫秒为目标发包间隔。每档统计 8 秒内发送的 300 字节 ICMP 请求，另给回复 400 毫秒到达时间。表格各列依次为有效速率、丢包率和成功回复的 P95 往返时延。

| 模式 | 优化前 | 优化后 | ESP-IDF 5.5.4 对照 |
| --- | --- | --- | --- |
| AP 单模式 | 91.2 kbit/s / 73.0% / 191.4 ms | 251.7 kbit/s / 23.0% / 77.5 ms | 122.7 kbit/s / 63.2% / 1093.2 ms |
| STA 单模式 | 133.2 kbit/s / 9.6% / 50 ms | 250.2 kbit/s / 30.6% / 32 ms | 363.0 kbit/s / 7.2% / 205.1 ms |
| 并发 AP | 59.1 kbit/s / 82.4% / 86.8 ms | 273.6 kbit/s / 22.4% / 148.7 ms | 346.8 kbit/s / 1.2% / 51.7 ms |
| 并发 STA | 13.2 kbit/s / 83.9% / 51 ms | 227.7 kbit/s / 20.3% / 45 ms | 372.0 kbit/s / 4.5% / 91.1 ms |

并发 AP 的往返时延中位数从 40.3 降到 16.6 毫秒，P95 从 86.8 升到 148.7 毫秒。STA 单模式在同一目标间隔下实际发包数从 491 增到 1201，收到的回复从 444 增到 834。官方对照使用 HT20 和自动速率选择。

### 6 毫秒并发发送队列复测

使用同一信道、负载、发送窗口和收包宽限重测冻结的旧镜像和当前镜像。表格每格依次为 ICMP 有效速率、丢包率和成功回复的 P95。ESP-IDF 5.5.4 数据沿用上一轮同方法对照。

| 模式 | 优化前 | 该轮配置 | ESP-IDF 5.5.4 |
| --- | --- | --- | --- |
| AP 单模式 | 235.2 kbit/s / 32.6% / 261.6 ms | 242.4 kbit/s / 30.3% / 181.8 ms | 122.7 kbit/s / 63.2% / 1093.2 ms |
| STA 单模式 | 261.3 kbit/s / 27.5% / 26.0 ms | 178.8 kbit/s / 48.5% / 35.0 ms | 363.0 kbit/s / 7.2% / 205.1 ms |
| 双模式仅 AP 发流量 | 293.7 kbit/s / 17.3% / 42.0 ms | 283.5 kbit/s / 20.3% / 33.4 ms | 333.6 kbit/s / 4.5% / 103.8 ms |
| 并发 AP | 262.5 kbit/s / 25.1% / 118.9 ms | 298.5 kbit/s / 15.5% / 40.8 ms | 346.8 kbit/s / 1.2% / 51.7 ms |
| 并发 STA | 231.6 kbit/s / 16.2% / 43.0 ms | 237.0 kbit/s / 16.5% / 20.0 ms | 372.0 kbit/s / 4.5% / 91.1 ms |

旧版双模式的另一次复测中，AP 为 267.0 kbit/s、23.9% 丢包和 235.1 ms P95，STA 为 220.8 kbit/s、22.4% 丢包和 46.0 ms P95。该轮并发 AP 尾延迟和丢包均下降，STA 并发丢包落在两次旧版复测的波动范围内。两侧丢包率仍高于官方对照。

该轮对双模式的大单播加密帧使用随机退避，首发和重传分别在 0–15 和 0–31 个时隙内抽取，首发等待窗口为 2.5 ms。监听板在各并发窗口内各采样约 6 秒，AP 数据帧的 Retry 比例由 163/723 降至 82/748，STA 由 127/583 降至 76/602。该轮 AP 发生 27 次队列满载，108 个入队帧耗尽重试，已离队帧最长停留 88 ms。空口采样和队列计数各自描述所观测的帧，ICMP 丢包率统计完整往返。

本组对照中，将 AP 首发窗口从 1.8 ms 延长到 2.5 ms 后，AP 丢包由 18.0% 降至 15.5%，STA 由 20.3% 降至 16.5%，AP P95 由 44.8 ms 降至 40.8 ms。

### 6 毫秒丢包多轮复测

信道 4、300 字节 ICMP、6 ms 目标发包间隔、8 秒发送窗口和 400 ms 收包宽限。有效速率和 P95 取各轮中位数，丢包率按各轮合计发包和唯一回复计算。P95 统计成功的回显回复。

使用带 ICMP 计数的同一个上游复测时，前一版 STA 单模式三轮合计丢包 54.6%。其中一轮，上游在约 8 秒内记录 998 个请求和 998 次回复提交，STA 在整轮收到 617 个唯一回显。第一次基线复测的三轮合计丢包为 12.4%，表明射频测试存在显著批次波动。

STA 单模式将 MAC 等待超时后的第一轮重试留在 OFDM，MAC 完成未确认时回退至 CCK，并在关联时通告最高 24 Mbit/s 的传统 OFDM 速率。限速对照中，未限制速率的两轮合计丢包为 55.7%，限制后三轮分别为 35.8%、36.4% 和 42.5%。这三轮的 CCMP 统计共拒绝 700 个重复或较旧包编号的帧，MIC 失败为零。

表格各格依次为有效速率、丢包率和 P95。AP 单模式前后各三轮，STA 单模式的旧固件和当前固件各三轮。双模式在同一组先测旧版两轮，再测当前配置三轮。ESP-IDF 5.5.4 在相同实验上游各测三轮。

| 模式 | 旧固件 | 该轮配置 | ESP-IDF 5.5.4 |
| --- | --- | --- | --- |
| AP 单模式 | 280.2 kbit/s / 19.3% / 82.9 ms | 192.3 kbit/s / 43.4% / 131.3 ms | 294.0 kbit/s / 21.5% / 43.8 ms |
| STA 单模式 | 183.0 kbit/s / 54.6% / 32.0 ms | 245.7 kbit/s / 38.2% / 16.0 ms | 375.3 kbit/s / 4.8% / 141.0 ms |
| 双模式仅 AP 发流量 | 249.3 kbit/s / 28.6% / 29.1 ms | 311.7 kbit/s / 11.0% / 34.3 ms | 288.3 kbit/s / 32.5% / 427.7 ms |
| 并发 AP | 279.3 kbit/s / 20.7% / 37.2 ms | 328.8 kbit/s / 12.1% / 31.2 ms | 312.9 kbit/s / 17.5% / 51.6 ms |
| 并发 STA | 225.4 kbit/s / 21.6% / 23.0 ms | 256.8 kbit/s / 15.9% / 20.0 ms | 372.6 kbit/s / 6.8% / 59.0 ms |

并发 AP 的三轮 P95 分别为 74.4、29.5 和 31.2 毫秒，第一轮超过 50 毫秒。队列满载从旧版每轮 14、25 次变为 35、1、2 次，重试丢弃从每轮 99、105 个变为 131、76、65 个。第一轮仍累积了明显排队，已离队帧最长停留 209 毫秒。ESP-IDF 并发 AP 的逐轮丢包分别为 50.8%、0.4% 和 0.7%，合计值受第一轮影响较大。AP 单模式的前后结果来自不同批次，其丢包和延迟本轮都升高。

### 6 毫秒性能对照

对照沿用信道 4、300 字节 ICMP、6 ms 目标发包间隔、8 秒发送窗口和 400 ms 收包宽限。速率和 P95 取各轮中位数，丢包率按各轮合计。此处的速率是 ICMP 有效载荷速率。

另将 ESP-IDF STA 限制在 802.11b/g 做寄存器和收发对照，成功完成的一轮发送 1325 个请求并收到 1324 个回显。该对照用于定位传统速率下的 MAC 队列行为，表格使用原先 HT20 配置的三轮对照。

| 模式 | 本轮优化前 | 最终配置 | ESP-IDF 5.5.4 |
| --- | --- | --- | --- |
| AP 单模式 | 192.3 kbit/s / 43.4% / 131.3 ms | 327.3 kbit/s / 8.4% / 27.3 ms | 294.0 kbit/s / 21.5% / 43.8 ms |
| STA 单模式 | 313.8 kbit/s / 18.2% / 15.5 ms | 383.1 kbit/s / 3.5% / 37.0 ms | 375.3 kbit/s / 4.8% / 141.0 ms |
| 双模式仅 AP 发流量 | 325.5 kbit/s / 8.7% / 25.6 ms | 327.6 kbit/s / 7.6% / 21.0 ms | 288.3 kbit/s / 32.5% / 427.7 ms |
| 并发 AP | 318.4 kbit/s / 9.9% / 39.8 ms | 327.9 kbit/s / 9.6% / 21.8 ms | 312.9 kbit/s / 17.5% / 51.6 ms |
| 并发 STA | 251.8 kbit/s / 8.9% / 24.5 ms | 342.9 kbit/s / 11.0% / 34.0 ms | 372.6 kbit/s / 6.8% / 59.0 ms |

最终配置各测三轮。优化前的 AP 单模式数据来自上一批三轮复测，其余优化前数据来自本轮的两轮复测。并发 STA 的中位有效速率达到官方对照的 92%，丢包高 4.2 个百分点。最终配置的并发 AP P95 范围为 21.1–38.9 毫秒，三轮均未发生 AP 队列满载。官方并发 AP 有两轮丢包低于 1%，其合计值受单轮高丢包影响。本节结果适用于这里的信道、设备和 ICMP 负载。
