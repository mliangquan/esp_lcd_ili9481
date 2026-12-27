# ILI9481 8 位并口（I80）示例

在 ESP32-WROVER-IB 上通过 8 位 Intel 8080 并口驱动 320×480 的 ILI9481 屏，使用仓库根目录的
`esp_lcd_ili9481` 组件。ESP32 上用 I2S 外设模拟 8080 总线，对应 `esp_lcd_new_i80_bus()` /
`esp_lcd_new_panel_io_i80()`。

**实测状态**：纯色、彩条、棋盘、逐像素渐变、四种旋转方向、显示开关/休眠全部正常；
全屏刷新 **12.2 fps**（10 MHz WR 时钟，总线 48 ms/帧 ≈ 6.4 MB/s，CPU 填充 34 ms/帧）。

## 目录结构

```
examples/ili9481_i80/
├── CMakeLists.txt          # 工程入口，把仓库根目录加入组件搜索路径
├── sdkconfig.defaults      # 16 MB Flash / 240 MHz / -O2 / FreeRTOS 1000 Hz
├── README.md
└── main/
    ├── CMakeLists.txt
    ├── Kconfig.projbuild   # 引脚、时钟、颜色选项（idf.py menuconfig）
    ├── ili9481_i80_test_main.c    # 测试程序（默认）
    └── ili9481_gpio_test_main.c   # GPIO / 接线自检固件（menuconfig 切换）
```

## 接线（默认配置）

| LCD   | ESP32-WROVER-IB | 说明 |
|-------|-----------------|------|
| WR    | GPIO18          | 写选通（PCLK），8080 总线 twc ≥ 100 ns → 最高 10 MHz |
| CS    | GPIO4           | 片选 |
| DC/RS | GPIO5           | 命令/数据选择 |
| D0    | GPIO19          | 数据线 bit0 |
| D1    | GPIO21          | 数据线 bit1 |
| D2    | GPIO25          | 数据线 bit2，**不要用 GPIO0**（见下） |
| D3    | GPIO22          | 数据线 bit3 |
| D4    | GPIO23          | 数据线 bit4 |
| D5    | GPIO33          | 数据线 bit5 |
| D6    | GPIO32          | 数据线 bit6 |
| D7    | GPIO27          | 数据线 bit7 |
| RD    | 3.3 V / IOVCC   | **必须拉高**，见下 |
| RST   | 与 ESP32 EN 相连 | 面板随 ESP32 一起硬件复位；也可改接独立 GPIO（`EXAMPLE_PIN_NUM_RST`） |
| BL    | 未接（-1）      | 可用 `EXAMPLE_PIN_NUM_BK_LIGHT` 控制 |

### 三个必须注意的硬件要求

1. **RD (RDX) 必须接 3.3V/IOVCC**。规格书引脚说明：*Read control pin for the DBI interface.
   If not used, please connect this pin to IOVCC.* 悬空时 DBI 的读写控制不确定，典型现象是
   "命令能执行（显示开关/反色/休眠都有反应），但显存数据全是乱的或根本不显示"。
   注意 SPI 模式（IM=101/111）不使用 RD，所以"SPI 能亮、并口不正常"往往就是这一条。
2. **D2 不要接 GPIO0**。GPIO0 是启动模式 strapping 脚（模块上通常还接着 BOOT 按键/上拉），
   实测无法输出有效的高低电平，会导致整块屏完全无图像。本示例默认使用 GPIO25。
3. **IM[2:0] 设为 `011`**（DBI Type B 8-bit，DB[7:0]）。规格书的 IM 表只有 DBI 变体
   （000/001/010/011 与串行 101/111），没有 RGB 选项。

另外：**面板只需初始化一次**。软件复位（01h）会把 ILI9481 打回 sleep-in/显示关闭状态，
之后再初始化而不做硬件复位，屏幕会一直全黑——所以测试程序只创建一个面板句柄。

## 编译与烧录

```bash
source ~/.espressif/v5.5.5/esp-idf/export.sh
cd examples/ili9481_i80
idf.py set-target esp32
idf.py menuconfig      # 可选：确认引脚/时钟/颜色选项
idf.py -p /dev/ttyUSB0 flash monitor
```

## 运行后能看到什么

1. **纯色**：红 → 绿 → 蓝 → 白 → 黑（各 1 s）
2. **几何图案**：8 条竖彩条 → 16×16 棋盘 → 逐像素渐变（各 3 s）
3. **四种旋转**（各 2 s）：红方块为坐标原点、蓝条沿 +Y、绿条沿 +X，红块应依次落在不同角
4. **显示开关与休眠**：DISPOFF/DISPON、SLPIN/SLPOUT
5. **动画 + 帧率**：全屏动画，每 3 s 打印 fps 与带宽

## 初始化序列与旋转（实际生效的值）

初始化（组件默认值，来自实测可用的参考驱动）：

```
11 (SLPOUT, 120ms) -> D0=07 42 18 -> D1=00 07 10 -> D2=01 02
                   -> C0=10 3B 00 02 11 -> C5=03
                   -> C8=00 22 37 20 04 00 04 55 77 02 04 00
                   -> 36=MADCTL -> 3A=0x55 (16bpp) -> 21h INVON -> 29h DISPON
```

旋转用 ILI9481 的 **B1(HF)/B0(VF)/B5(MV)** 位实现，esp_lcd 标准旋转序列对应的 MADCTL：

| 旋转 | `swap_xy` | `mirror_x` | `mirror_y` | MADCTL |
|------|-----------|------------|------------|--------|
| 0°   | 0 | 0 | 0 | 0x0A |
| 90°  | 1 | 1 | 0 | 0x28 |
| 180° | 0 | 1 | 1 | 0x09 |
| 270° | 1 | 0 | 1 | 0x2B |

## 实测性能

| 方案 | 帧率 | 总线 | CPU 填充 |
|------|------|------|----------|
| **8 位并口 I80**（10 MHz，16 行/次） | **12.2 fps** | 48 ms/帧（6.4 MB/s） | 34 ms/帧 |
| SPI（20 MHz，32 行/次，见 `examples/ili9481_spi`） | 6.1 fps | 134 ms/帧 | 31 ms/帧 |

* **`CONFIG_FREERTOS_HZ=1000` 很关键**：默认 100 Hz 会把每个传输完成后的任务唤醒量化到
  10 ms，并口只有 9.1 fps、SPI 只有 1.7 fps（8 行条带）。
* `CONFIG_COMPILER_OPTIMIZATION_PERF=y`（-O2）把 CPU 填充从 55 ms/帧降到约 34 ms/帧。
* WR 时钟已取规格上限 10 MHz，提高收益有限且超规格。

## 排查指南

| 现象 | 处理 |
|------|------|
| 完全无图像，但命令有效（显示开关/反色有反应） | 检查 RD 是否拉高、D2 是否接在 GPIO0、IM 是否为 `011` |
| 形状正确但颜色不对（红→蓝、绿→品红） | 切换 `EXAMPLE_LCD_SWAP_COLOR_BYTES`（本模块需要 y） |
| 颜色像负片 | 切换 `EXAMPLE_LCD_INVERT_COLOR`（本模块需要 y） |
| 红蓝互换 | 切换 `EXAMPLE_LCD_USE_BGR` |
| 初始化过一次后屏幕全黑 | 软件复位后未做硬件复位，面板会一直黑；避免重复初始化 |
| 帧率明显偏低 | 确认 `CONFIG_FREERTOS_HZ=1000` 与 `-O2` |
| `the color data transfer did not finish in time` | 总线未正常输出，检查 WR/CS/DC 与数据线接线 |

## GPIO / 接线自检固件

menuconfig → `ILI9481 8-bit I80 example configuration` → **Firmware to build** →
*GPIO / bus wiring test (for an oscilloscope)*

该固件不初始化 LCD 控制器，只驱动总线引脚，四个阶段循环，方便用示波器/万用表逐根核对：

| 阶段 | 内容 | 怎么测 |
|------|------|--------|
| 1 | 逐个引脚：高 1 s → 低 1 s | 万用表量模组对应脚，应为 3.3 V / 0 V |
| 2 | 逐个引脚：5 个 50 ms 快脉冲（起始标记）+ 4 Hz 方波 | 示波器触发上升沿，看模组对应脚是否跟随 |
| 3 | D0..D7 walking-one（800 ms/步，3 轮） | 核对数据线顺序 |
| 4 | 8080 写时序：500 kHz WR 突发 ×3；随后每秒一次单周期写（WR 低 20 µs，数据前后各保持 1 s） | 看 WR 脉宽、数据建立/保持、DC/CS 时序 |

## 关于 PSRAM 与 DMA

ESP32（LX6）的 DMA **不能访问 PSRAM**，因此绘图缓冲必须放在内部 RAM，本示例按 16 行条带
分块刷屏（`esp_lcd_i80_alloc_draw_buffer()` 也会拒绝 `MALLOC_CAP_SPIRAM`）。后续接 LVGL 时，
LVGL 的绘制缓冲同样要放在内部内存，或使用小缓冲配合局部刷新。
`CONFIG_SPIRAM` 默认关闭；本示例用不到 PSRAM。

## menuconfig 可调项

`idf.py menuconfig` → `ILI9481 8-bit I80 example configuration`：

* 固件选择（测试程序 / GPIO 接线自检）
* 分辨率、WR 时钟、每次事务的行数
* WR / CS / DC / RST / BL 与 D0-D7 引脚
* 颜色元素顺序（BGR/RGB）、是否反相、是否交换像素字节、是否跑四方向测试
