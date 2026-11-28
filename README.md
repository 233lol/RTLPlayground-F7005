# RTLPlayground-F7005

面向 **NPA AP-7024-2.5G**（PCB 型号 **F7005-2.5GPOE-V1.0**）的 RTLPlayground
固件移植版本。基于 RTL8372 的 4 × 2.5G RJ45 + 2 × SFP+ 非管理型交换机，
刷入后可获得 Web 管理界面、串口命令行、VLAN、LAG、IGMP、SFP 诊断等功能。

## 项目来源与致谢

本项目是从以下两个项目修改而来的衍生版本，并非从零编写：

| 项目 | 说明 |
|------|------|
| [RTLPlayground/firmware](https://github.com/RTLPlayground/firmware) | 上游主线固件，提供 RTL8372/RTL8373 的驱动、Web UI、CLI、协议栈与构建系统 |
| [zakozako2233/RTLPlayground-FG4GT2SX](https://github.com/zakozako2233/RTLPlayground-FG4GT2SX) | 面向 FG-4GT-2SX（Ruiying RY-4GT-2SX）4+2 板型的适配分支，本项目的 LED 与端口布局参考自此 |

本仓库的增量工作主要是新增 `MACHINE_F7005` 目标，使其适配 NPA AP-7024-2.5G
的 PCB（`F7005-2.5GPOE-V1.0`），并保留上游的全部功能。

- 上游代码版权归 The RTLPlayground Contributors 所有，遵循 MIT License。
- FG-4GT-2SX 分支的适配工作归其作者所有。
- 本项目同样以 MIT License 发布，见 [LICENSE](LICENSE)。

如果本项目对你有帮助，请优先给上游项目点 Star，并向上游提交通用改进。

## 支持的硬件

| 项目 | 内容 |
|------|------|
| 整机型号 | NPA AP-7024-2.5G |
| PCB 丝印 | `F7005-2.5GPOE-V1.0`（板载标识 `7005`） |
| 交换芯片 | Realtek RTL8372 |
| RJ45 | 4 × 2.5GBASE-T（10/100/1000/2500 Mbps） |
| 光口 | 2 × SFP/SFP+（1G / 2.5G / 10G 模块） |
| Flash | T25S40，512 KB / 4 Mbit |
| 串口 | UART，8N1 @ 115200 baud |
| PoE | 硬件带 PoE 供电；固件不提供 PoE 配置（与上游一致） |

硬件细节、原厂固件分析、实测 GPIO/I2C 引脚请见
[STOCK-ANALYSIS.md](STOCK-ANALYSIS.md)。

> [!IMPORTANT]
> 本项目只针对上述板型验证。即使外观相同的交换机，内部走线也可能不同。
> 刷机前务必确认 PCB 丝印，并备份原厂固件。

## 相对上游的改动

- 新增 `MACHINE_F7005` 构建目标（`machine.c` / `machine_init.c`）。
- Flash 使用 **single-IO 读取**（`flash_sio = 1`），解决 T25S40 在 DIO 模式下
  无法正常读取的问题。
- SFP 插入检测：左 SFP `GPIO38`，右 SFP `GPIO37`（实测值）。
- SFP EEPROM I2C：左 SFP 使用 `SDA0 = GPIO47` / `SCL0 = GPIO46`，
  右 SFP 使用 `SDA1 = GPIO49` / `SCL1 = GPIO48`，并带总线自动回退。
- LED 配置沿用 FG-4GT-2SX 系列（4+2 板型）的 LED mux，并恢复了原厂的
  LED 全局使能值；RJ45 绿灯/黄灯已实测正常。
- `Makefile` 默认目标改为 `MACHINE=F7005`，也可用 `make MACHINE=...` 选择其它板型。
- 默认管理地址写入 `config.txt`（`192.168.1.70`），方便首次上电即访问。
- Web UI 支持 UTF-8（中文）端口名与 VLAN 名。

## 功能特性

- 现代化 Web 管理界面（浅色 / 深色主题，中/英/日界面）
- 串口命令行，可配置全部功能并查看详细状态
- 端口速率、双工、EEE、MTU/Jumbo Frame 配置
- VLAN（802.1Q）、PVID、入口过滤
- 链路聚合（LAG / LACP）、端口镜像、端口隔离
- IGMP Snooping（组播）
- STP（简化实现，启用前请阅读 [doc/stp.md](doc/stp.md)）
- SFP 模块信息：厂商、型号、温度、电压、RX/TX 光功率
- 每端口收发包统计
- 配置保存到 Flash、Web 界面升级固件
- DHCP 客户端、Syslog

界面预览：

<img width="1673" height="977" alt="GUI" src="doc/images/gui.png" />

## 编译

### 依赖（Debian 12/13）

需要 **sdcc 4.5**（Ubuntu 24.04 自带的版本过旧）：

```bash
sudo apt install make gcc sdcc xxd python-is-python3 libjson-c-dev zlib1g-dev
```

### 编译固件

本仓库默认就编译 F7005 目标：

```bash
make
```

等价于：

```bash
make MACHINE=F7005
```

输出文件：

```
output/F7005/rtlplayground-v<version>-<git-hash>-F7005.bin
```

### 使用 Docker（可选）

```bash
docker build -t rtlplayground-dev .
docker run --rm -v $(pwd):/workspace rtlplayground-dev make MACHINE=F7005
```

生成物同样出现在宿主机的 `output/` 目录。

### 编译 OEM 升级镜像（可选）

仅当设备运行的是**带 Web 升级页面的原厂管理型固件**时才需要：

```bash
cd installer
make
```

输出 `installer/output/rtlplayground_oem_upgrade.bin`。
AP-7024-2.5G 是非管理型设备，通常应直接刷写芯片，见下一节。

## 刷机

### 方式一：直接刷写 Flash（推荐，也是救砖唯一方式）

> [!IMPORTANT]
> 需要 SOIC-8 夹子（或拆焊后用 SOIC 转接座）和编程器（IMSProg、Flashrom 等）。
> 使用 `output/F7005/rtlplayground-*.bin`。

1. 断开交换机电源，打开外壳。
2. 将夹子夹到 Flash 芯片上（红线对准 Pin 1，芯片上有圆点标记）。
3. 连接编程器 USB，交换机电源灯会亮起；不亮请检查接线。
4. **先完整备份（dump）原厂固件并妥善保存。**
5. 擦除芯片。
6. 写入 `rtlplayground-*.bin`。
7. 取下夹子，上电。

> [!CAUTION]
> 拆机会失去保修。混接 GND/3.3V 一般不会烧板，但接反电源或带电插拔仍有风险。
> 没有备份就不要刷。

### 方式二：通过原厂 Web 界面升级（仅限管理型固件）

如果设备原厂固件带固件升级页面，可上传 `installer/output/rtlplayground_oem_upgrade.bin`。
该镜像只能用于**原厂 Web 界面**，不能用于已经运行 RTLPlayground 的设备，
也不能用于非管理型固件。

### 方式三：在 RTLPlayground 内升级

Web 界面 → Firmware update，上传 `output/F7005/rtlplayground-*.bin` 即可。
以后升级都走这个方式。

## 首次启动与默认配置

编译时 `config.txt` 会被写入固件，当前默认值：

```
ip 192.168.1.70
gw 192.168.1.1
netmask 255.255.255.0
```

- Web 管理地址：<http://192.168.1.70>
- 默认密码：`admin`（可在配置中使用 `passwd <新密码>` 修改）
- 串口：8N1 @ 115200

修改 `config.txt` 后重新 `make`，即可让设备首次启动就使用你的网络配置；
也可以在 Web UI 的 System → Startup Configuration 中修改并保存到 Flash。

### 常用配置命令

```
ip 192.168.1.70          # 管理 IP
gw 192.168.1.1           # 网关
netmask 255.255.255.0    # 子网掩码
passwd mypassword        # 修改 Web 密码
port 1 name uplink       # 端口命名
port 1 1g                # 强制端口速率
igmp on                  # 开启 IGMP Snooping
```

## 串口命令行

连接 UART 后可以看到启动日志并进入命令行，常用命令：

```
stat        # 端口状态与收发包统计
sfp         # SFP 模块信息
port ...    # 端口配置
vlan ...    # VLAN 配置
lag ...     # 链路聚合
mirror ...  # 端口镜像
```

配置的保存请使用 Web 界面（System → Save to Flash）。

更多命令请阅读 [cmd_parser.c](cmd_parser.c)。

## 已知限制与注意事项

- 不提供 PoE 配置功能；PoE 由硬件自动工作。
- DHCP 服务器、专有环路防护协议等上游未完成的功能同样缺失。
- STP 为简化实现，远程管理交换机时请谨慎启用。
- LED 配置参考 FG-4GT-2SX 系列，若你的板子 LED 行为异常，可参考
  [STOCK-ANALYSIS.md](STOCK-ANALYSIS.md) 调整 `led_mux` 与 LED 全局使能寄存器。
- 修改 `machine.c` 中的端口映射前，请先用 `stat` / `gpio` 命令确认实际走线。

## 更多文档

- [支持设备列表](doc/supported_devices.md)
- [RTL8372/3 硬件功能](doc/hardware.md)
- [SFP+ 光口](doc/sfp.md)
- [VLAN](doc/vlan.md)
- [链路聚合](doc/link_aggregation.md)
- [IGMP](doc/igmp.md)
- [STP](doc/stp.md)
- [GPIO](doc/gpio.md)
- [Ghidra 分析](doc/ghidra.md)
- [原厂固件分析记录](STOCK-ANALYSIS.md)

## License

MIT License，见 [LICENSE](LICENSE)。上游版权归 The RTLPlayground Contributors。
