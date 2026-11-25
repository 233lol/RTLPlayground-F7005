# orgin.bin 原厂固件分析记录

分析对象：仓库根目录的 `orgin.bin`（512 KB flash dump）。

## 硬件（用户提供）

- PCB 丝印：`7005`
- 端口：4 × RJ45 2.5GBASE-T + 2 × SFP/SFP+
- Flash：`T25S40`（512 KB / 4 Mbit）

## 原厂固件特征

- Realtek 8051 测试/非管理型固件，串口 banner 为 `RTL8371B start`，
  prompt 为 `RTL8371B:`，与 `2G5F4_10G2_V1.01` 一类板子相同。
- 固件自动识别 RTL8372 / RTL8373（代码中有 `init_8372N_QC` 等分支）。
  该板是 4+2 布局，按同系列板推断为 RTL8372。

## LED mux 还原

原厂固件里存在多组 LED 初始化代码（对应多种板型）。其中和 4+2 板
（FG-4GT-2SX 系列）对应的一组还原结果为：

```
0c 0d 0e 10 11 12 14 00 15 16 18 00 19 00 00 1a
00 00 1c 00 00 1d 00 00 1e 20 21 22
```

对比 v6.2 中 `MACHINE_FG_4GT_2SX_V2_0` 的 `led_mux`：

```
0c 0d 0e 10 11 12 14 3f 15 16 18 0e 19 11 12 1a
15 16 1c 19 1a 1d 1d 1e 1e 20 21 22
```

前 7 个值和最后 3 个值完全一致，说明 PCB 7005 的 LED 走线与
FG-4GT-2SX / Ruiying RY-4GT-2SX 属于同一系列。未写入的 pad（原厂值 0）
在 v6.2 目标里填了其它值，实际以硬件测试为准。

## 原厂 LED 相关寄存器

| 寄存器 | 名称 | 原厂值（4+2 代码路径） |
|---|---|---|
| 0x6548 | LED1_0_SET0 | 0x01740141 |
| 0x6540 | LED1_0_SET1 | 0x01550140 / 0x01750140 |
| 0x654C | LED_PORT_SET_SEL | 0x00010040 |
| 0x65DC | LED_GLB_IO_EN | 0x3f24977f（最终） |
| 0x7F8C | PIN_MUX_0 | 0x30db6880 |
| 0x6520 | LED_MODE | 0x00000420 |
| 0x65F8 | LED_RLDP_1 | 0x00000003 |
| 0x65FC | LED_RLDP_2 | 0x33333333 |

v6.2 里 FG 目标的 `machine_custom_init()` 用的是 `0x7624155b`；
如果新固件 LED 表现异常，可以改成上面的 `0x3f24977f` 再试。

## Flash 注意事项

T25S40 在部分板子上不能用 DIO 模式读取（参考
`firmware/doc/devices/2G5F4_10G2_V1.01.md`）。因此新目标增加了
`flash_sio = 1`，启动时调用 `flash_init(0)`，用 single-IO 方式读 flash。

## 新目标

- 目标名：`MACHINE_F7005`
- 机器名：`PCB-7005 4GT-2SX`
- 端口映射、SFP SerDes/I2C、LED 配置：沿用 `FG_4GT_2SX_V2_0`
  （4 × RJ45 + 2 × SFP+，SFP detect `GPIO38` / `GPIO37`）
- 新增：`flash_sio = 1`

编译：

```bash
make MACHINE=F7005
```

输出：`output/F7005/rtlplayground-*.bin`

## 待硬件验证

1. SFP 插入检测引脚是否真的是 GPIO38 / GPIO37。
   若左/右 SFP 检测不到模块，可尝试 `2G5F4_10G2` 的
   `GPIO30_ACL_BIT3_EN` / `GPIO50_I2C_SCL2_UART1_TX`。
2. LED 是否按预期亮；若不对，把 `.led_mux` 换成上面的原厂还原值，
   或把 `machine_custom_init()` 的 `0x7624155b` 换成 `0x3f24977f`。
3. 用 512 KB 镜像整片烧录并校验，再上电。
