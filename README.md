# ESP32-S3 二轮差速底盘（ESP-IDF）

ESP32-S3 + Bus Servo Adapter A + 两个 ST3215/STS3215 总线舵机，手机网页遥控 + TCP 调试接口。
基于 **ESP-IDF 6.0.1**，默认目标为 ESP32-S3、**16 MB Flash**，日志走原生 USB-Serial/JTAG。其他 Flash 容量请在 `idf.py menuconfig` 中调整。

## 手机直接遥控

1. 手机连接 Wi-Fi **chassis**，密码 **12345678**。提示没有互联网时选择仍然连接。
2. 在浏览器地址栏输入 **http://192.168.4.1**（使用 HTTP）。页面不需要联网下载资源，也不需要安装 App。
3. 点击 **启用遥控**，按住圆形摇杆移动：上前进、下后退、左右转向，松手停车。
4. 默认速度上限 **10%**，可以拖动滑条调整；点击 **急停** 会停止双轮并解除控制，重新点击启用才能继续。

切换到后台、离开页面或网络中断会解除控制，回到页面不会自动恢复运动。
600 ms 没有收到有效网页控制/心跳时，开发板自行停车并使旧会话失效。
同一时间只接受一个网页或 TCP 控制端：如果显示已被占用，先关闭其他手机页面的遥控或断开 TCP 调试工具。
页面实时显示左右轮的电压、温度、位置和反馈速度。

## 代码结构

| 文件 | 功能 |
|---|---|
| `main/servo.c/.h` | UART1、1 Mbps、舵机协议、完整应答及错误检查 |
| `main/drive.c/.h` | 差速混控、速度斜坡、超时/故障停车、状态缓存 |
| `main/command.c/.h` | 严格指令解析，拒绝缺参、数字溢出、尾随垃圾 |
| `main/net.c/.h` | Wi-Fi 热点、TCP 服务器、遥测 |
| `main/main.c` | 单任务串行访问总线，约 10 ms 控制循环、100 ms 状态轮询 |
| `main/index.html` | 嵌入固件的离线手机遥控页面 |
| `main/web.c/.h` | HTTP 服务、控制权互斥、指令邮箱及状态快照 |
| `main/remote.c/.h` | 网页会话、600 ms 租约、序号和停车优先级 |
| `tools/chassis_smoke.py` | TCP 零速检查和可选低速台架测试 |
| `tools/web_smoke.py` | HTTP 协议检查及可选真实网页低速试转 |
| `tests/` | 真实 C 源码配合模拟 UART/时钟的主机回归测试 |

## 接线与舵机配置

| ESP32-S3 | 适配板 MCU 串口侧 |
|---|---|
| GPIO17 / UART1 TX | RX |
| GPIO18 / UART1 RX | TX |
| GND | GND |

- 两台舵机接适配板总线，左轮 ID **1**、右轮 ID **2**，波特率 **1 Mbps**，工作模式 **1（轮式）**。
- 适配板选择 MCU UART 控制模式，跳帽位置按对应硬件版本手册确认。
- 舵机由适配板外接电源供电，电压按舵机铭牌选择；不要用 ESP32 的 3.3V 引脚供电。
- GPIO19/20 留给原生 USB。
- 启动只读取核验 ID/模式，不修改舵机 EEPROM；先写零速，再使能扭矩。

## 遥控协议

热点：`chassis` / `12345678`；TCP：`192.168.4.1:8888`。ASCII 指令，以 `\n` 结束。

| 指令 | 含义 |
|---|---|
| `J <x> <y>` | x 前进正，y 右转正，各 ±100；应用左右轮镜像方向 |
| `W <l> <r>` | 舵机原始速度，步/秒，限幅 ±3400；**不应用镜像方向** |
| `T <ms>` | 指令超时，50～5000 ms，默认 600 ms |
| `S` | 立即下发双轮零速，跳过软件减速斜坡 |
| `?` | 返回最近一次（约 100 ms 周期）舵机状态 |

默认安装方向下，`W 150 -150` 对应低速直行；实际前后方向须实车确认。
合法控制指令返回 `ok`；无效指令返回 `err command`；故障期间运动指令返回 `err fault`。
超长行整行丢弃，不执行被截断的前缀。

App 需周期发送 `J` 或 `W`（约 100 ms），否则 600 ms 超时下发零速；TCP 断开也下发零速。
查询、无效指令和修改超时不会刷新运动心跳。零速下发后，机械停止时间仍取决于舵机内部加速度和负载。

遥测示例：`P 100 200 SP 0 0 V 120 T 25 V2 120 T2 26 F 0 OK 3`。
`P` 为位置，`SP` 为原始有符号速度，`V/V2` 为 0.1 V，`T/T2` 为 ℃。
`OK` 是本轮读数有效位：1=左、2=右、3=双轮；无效的速度显示 0，必须结合 `OK` 判断。

`F` 为故障位。纯通信故障可自动恢复；其他故障修复原因后需复位 ESP32：

| 位值 | 原因 |
|---|---|
| 1 / 2 | 左 / 右舵机读取失败；纯通信故障恢复后自动清除 |
| 4 / 8 | 左 / 右舵机温度 ≥65℃ |
| 16 / 32 | 左 / 右舵机不是轮式模式 |
| 64 | UART 错误、零速目标或扭矩使能校验不通过 |
| 128 | 舵机返回未放行的错误状态，同时附带对应轮的 1/2 位 |

读取超时或坏帧会重试一次。仍失败时立即停车，解除网页会话并断开 TCP 控制连接。
双轮反馈连续正常至少 500 ms、至少 5 次检测后，重新检查轮式模式、写入并回读零速目标、设置加速度并启用/回读扭矩。
全部通过才清除纯通信故障。舵机晚于 ESP32 上电也可走此流程；旧运动指令不会恢复，手机需重新点击「启用遥控」。
过温、模式错误、UART/校验错误和未放行的舵机报警不会自动清除。

通信故障会向双轮发送零速。若故障舵机的总线已经断开，零速指令可能无法送达，软件不能保证该轮物理停止。

### 可选台架配置：放行电压报警

`CONFIG_CHASSIS_ALLOW_VOLTAGE_ALARM` 默认关闭，可在 `idf.py menuconfig` → `Chassis bench configuration` 中配置。
只将校验正确的应答中 `0x01` 电压报警放行；其他错误位、通信失败、过温、模式检查和停车逻辑仍有效。
启用时 `F 0 OK 3` 表示主控允许控制，不代表舵机电压报警消失。USB 日志会显示 `BENCH` 提示。
该开关不写舵机 EEPROM，不修改内部电压阈值；舵机自身仍可能拒绝驱动电机。
本机 `sdkconfig` 不提交到仓库；全新克隆会根据 `sdkconfig.defaults` 和 Kconfig 默认值生成配置。

## 编译、烧录和调试

安装并激活 ESP-IDF 6.0.1，或在 VS Code 的 ESP-IDF 扩展终端中执行：

```bash
git clone https://github.com/An-OrangeMan/esp32_chassis_idf.git
cd esp32_chassis_idf
idf.py set-target esp32s3
idf.py build
idf.py -p COMx flash monitor
```

将 `COMx` 替换为设备的实际端口；Linux 下通常类似 `/dev/ttyACM0`。
若旧固件使用 USB CDC 导致自动下载失败：按住 BOOT，按一下 RESET/EN，再松开 BOOT；重新检查端口。
启动时检查每台舵机的模式，每秒打印位置、速度、电压、温度和故障码；读取重试日志区分超时、坏校验、舵机状态和 UART 错误。

电脑连上 `chassis` 热点后运行：

```powershell
python tools/chassis_smoke.py              # 零速、遥测、非法指令测试
python tools/chassis_smoke.py --speed 150  # 轮子离地：逐轮短时正反转、超时、断连
```

主机回归测试不需要开发板：

```powershell
python -m pip install --target tools/.host-toolchain ziglang==0.17.1
python tests/run_host_tests.py
python tests/run_host_tests.py --allow-voltage-alarm
```

上述 C 回归测试使用 Windows 主机和项目目录下的 Zig 工具包。
网页浏览器回归测试也面向 Windows，使用安装在默认位置的 Microsoft Edge，无需开发板：

```powershell
python -m pip install --target tools/.web-test-deps playwright
python tests/test_web_ui.py
```

电脑连上 chassis 后，验证开发板上的 HTTP 服务：

```powershell
python tools/web_smoke.py          # 不转动：会话、序号、超时、急停、TCP 互斥
python tools/web_smoke.py --motion # 通过真实网页短时低速试转，需上述浏览器依赖
```

HTTP 任务仅更新受保护的指令邮箱，舵机串口仍由主控制循环独占访问。
状态查询读取缓存，不额外访问舵机总线。停止指令清除未执行的运动指令；递增序号拒绝迟到的旧指令。

## 仓库文件约定

- 提交固件源码、嵌入网页、测试脚本、`sdkconfig.defaults` 及文档。
- `build/`、本机 `sdkconfig`、编辑器配置、调试日志、Python 缓存和下载的测试依赖由 `.gitignore` 排除。
- 首次编译会重新生成构建目录和本机配置；运行测试前按上述命令安装对应依赖。
- 设计说明见 [网页遥控架构](docs/architecture.md)，已验证范围见 [验证记录](docs/validation.md)。

## 待标定

- `main/drive.h`：轮径暂定 65 mm，左轮方向 +1、右轮方向 -1。
- `J` 是摇杆到左右轮速的混控；目前不含轮距、`v/ω` 接口和里程计。
- 速度上限 3400 步/秒是当前配置值，需按实车负载验证。
- 热点名、密码、端口在 `main/net.c`。
