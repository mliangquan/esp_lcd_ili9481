# ILI9481 SPI 示例

在 ESP32-WROVER-IB 上通过 SPI 驱动 320×480 的 ILI9481 屏，使用仓库根目录的 `esp_lcd_ili9481`
组件 + `esp_lcd_new_panel_io_spi()`。

**实测状态**：纯色、彩条、棋盘、逐像素渐变、四种旋转方向、显示开关/休眠全部正常；
全屏刷新 **6.1 fps**（20 MHz SPI，总线 134 ms/帧，CPU 填充 31 ms/帧）。

## 目录结构

```
examples/ili9481_spi/
├── CMakeLists.txt          # 工程入口，把仓库根目录加入组件搜索路径
├── sdkconfig.defaults      # 16 MB Flash / 240 MHz / -O2 / FreeRTOS 1000 Hz
├── README.md
└── main/
    ├── CMakeLists.txt
    ├── Kconfig.projbuild   # 引脚、SPI 时钟、颜色选项（idf.py menuconfig）
    └── ili9481_spi_test_main.c
```

## 接线（默认配置）

| LCD   | ESP32-WROVER-IB | 说明 |
|-------|-----------------|------|
| SCLK  | GPIO14          | SPI 时钟 |
| MOSI  | GPIO13          | SPI 数据（SDA/DIN） |
| CS    | GPIO15          | 片选 |
| DC/RS | GPIO4           | 命令/数据选择 |
| RST   | 未接（-1）      | 驱动使用软件复位 01h；也可接 GPIO 并设置 `EXAMPLE_PIN_NUM_RST` |
| BL    | 未接（-1）      | 可用 `EXAMPLE_PIN_NUM_BK_LIGHT` 控制 |

本示例不读寄存器，因此 MISO 未使用。

## 编译与烧录

```bash
source ~/.espressif/v5.5.5/esp-idf/export.sh
cd examples/ili9481_spi
idf.py set-target esp32
idf.py menuconfig      # 可选：确认引脚/时钟/颜色选项
idf.py -p /dev/ttyUSB0 flash monitor
```

## 实测可用的驱动配置

| 项目 | 值 |
|------|-----|
| 接口 | SPI mode 0，8 bit 命令 / 8 bit 参数（SCLK 上升沿锁存）|
| 像素格式 | `3Ah = 0x55`（16 bpp RGB565）|
| 元素顺序 | `MADCTL` 的 BGR 位置 1（`0x08`）|
| 反色 | 必须送 `21h` INVON（`EXAMPLE_LCD_INVERT_COLOR=y`）|
| 像素字节序 | 高字节先发（`EXAMPLE_LCD_SWAP_COLOR_BYTES=y`）|
| SPI 时钟 | 20 MHz（规格书串口上限 10 MHz，实测 20 MHz 稳定）|

初始化序列（组件默认值，来自实测可用的参考驱动）：

```
11 (SLPOUT) -> D0=07 42 18 -> D1=00 07 10 -> D2=01 02
            -> C0=10 3B 00 02 11 -> C5=03
            -> C8=00 22 37 20 04 00 04 55 77 02 04 00
            -> 36=MADCTL -> 21h INVON -> 3A=0x55 (16bpp) -> 29h DISPON
```

旋转用 ILI9481 的 **B1(HF)/B0(VF)/B5(MV)** 位实现，esp_lcd 标准旋转序列对应的 MADCTL：

| 旋转 | `swap_xy` | `mirror_x` | `mirror_y` | MADCTL |
|------|-----------|------------|------------|--------|
| 0°   | 0 | 0 | 0 | 0x0A |
| 90°  | 1 | 1 | 0 | 0x28 |
| 180° | 0 | 1 | 1 | 0x09 |
| 270° | 1 | 0 | 1 | 0x2B |

## 运行后能看到什么

1. **纯色**：红 → 绿 → 蓝 → 白 → 黑（各 1 s）
2. **几何图案**：8 条竖彩条 → 16×16 棋盘 → 逐像素渐变（各 3 s）
3. **四种旋转**（各 2 s）：红方块为坐标原点、蓝条沿 +Y、绿条沿 +X
4. **显示开关与休眠**：DISPOFF/DISPON、SLPIN/SLPOUT
5. **动画 + 帧率**：全屏动画，每 3 s 打印 fps 与带宽

## 实测性能

| 配置 | 帧率 | SPI 传输 | CPU 填充 |
|------|------|----------|----------|
| **20 MHz，32 行/次（默认）** | **6.1 fps** | 134 ms/帧 | 31 ms/帧 |
| 20 MHz，64 行/次 | 6.3 fps | 127 ms/帧 | 31 ms/帧 |
| 20 MHz，8 行/次 | 5.6 fps | 149 ms/帧 | 31 ms/帧 |
| 20 MHz，16 行/次（FreeRTOS 100 Hz） | 3.3 fps | — | — |
| 20 MHz，8 行/次（FreeRTOS 100 Hz） | 1.7 fps | — | — |

* **`CONFIG_FREERTOS_HZ=1000` 是关键**：默认 100 Hz 会把每个 SPI 事务完成后的任务唤醒量化到
  10 ms，8 行条带时帧率从 1.7 fps 提升到 5.6 fps。改到 1000 Hz 后传输达到理论带宽的约 97%
  （307200 B / 20 Mbit/s = 123 ms，实测 127 ms）。
* 提高 SPI 时钟到 40 MHz 在实测硬件上没有进一步收益（受限于 I2S-LCD 之外的其它开销）。
* 与 8 位并口对比：并口 12.2 fps，见 `examples/ili9481_i80`。

## 排查指南

| 现象 | 处理 |
|------|------|
| 颜色像负片 | 切换 `EXAMPLE_LCD_INVERT_COLOR`（本模块需要 y） |
| 红蓝互换 | 切换 `EXAMPLE_LCD_USE_BGR` |
| 形状对但颜色不对（红→蓝、绿→品红） | 切换 `EXAMPLE_LCD_SWAP_COLOR_BYTES`（本模块需要 y） |
| 花屏/噪点 | 降低 `EXAMPLE_LCD_PIXEL_CLOCK_HZ`（先试 10000000），缩短排线 |
| 帧率明显偏低 | 确认 `CONFIG_FREERTOS_HZ=1000` 与 `-O2` |
| 无显示 | 背光是否点亮；模块 IM[2:0] 是否为串行模式（101/111） |
| `the color data transfer did not finish in time` | SPI 未正常输出，检查 SCLK/MOSI/CS/DC 接线 |

## 关于 PSRAM 与 DMA

ESP32（LX6）的 DMA **不能访问 PSRAM**，绘图缓冲必须放在内部 RAM，本示例按 32 行条带分块
刷屏。后续接 LVGL 时，LVGL 的绘制缓冲同样要放在内部内存，或使用小缓冲配合局部刷新。
`CONFIG_SPIRAM` 默认关闭。

## menuconfig 可调项

`idf.py menuconfig` → `ILI9481 SPI example configuration`：

* 分辨率、SPI 时钟、每次事务的行数
* SCLK / MOSI / CS / DC / RST / BL 引脚
* 颜色元素顺序（BGR/RGB）、是否反相、是否交换像素字节、是否跑四方向测试
