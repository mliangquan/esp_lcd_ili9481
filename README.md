# esp_lcd_ili9481

ESP-IDF 的 **ILI9481** LCD 面板驱动组件，由DeepSeek按 `esp_lcd` 的 vendor panel driver 规范实现，
与官方 `esp_lcd_panel_st7789`、`esp_lcd_panel_nt35510` 等驱动结构一致。

| 项目 | 说明 |
|------|------|
| 分辨率 | 320×480（`ILI9481_LCD_H_RES` / `ILI9481_LCD_V_RES`）|
| 像素格式 | 16 bpp RGB565、18 bpp RGB666 |
| 传输 | 与传输层无关：SPI（`esp_lcd_new_panel_io_spi`）、8/16 位并口 I80（`esp_lcd_new_panel_io_i80`）|
| 面板操作 | `reset` / `init` / `del` / `draw_bitmap` / `mirror` / `swap_xy` / `set_gap` / `invert_color` / `disp_on_off` / `disp_sleep` |
| 初始化序列 | 内置实机验证过的默认序列，可用 `ili9481_vendor_config_t` 覆盖 |
| 依赖 | ESP-IDF v5.4 及以上（`rgb_ele_order` 字段），已在 v5.5.5 上验证 |

**实机验证结果**（ESP32-WROVER-IB，320×480 RGB565 全屏刷新）：

| 接口 | 帧率 | 总线时间 | CPU 填充 |
|------|------|----------|----------|
| 8 位并口 I80（10 MHz，16 行/次） | **12.2 fps** | 48 ms/帧（6.4 MB/s） | 34 ms/帧 |
| SPI（20 MHz，32 行/次） | **6.1 fps** | 134 ms/帧 | 31 ms/帧 |

## 目录结构

```
esp_lcd_ili9481/
├── CMakeLists.txt              # 组件注册（REQUIRES esp_lcd，PRIV_REQUIRES esp_driver_gpio）
├── esp_lcd_ili9481.c           # 驱动实现
├── include/esp_lcd_ili9481.h   # 公共 API
└── examples/
    ├── ili9481_i80/            # 8 位并口示例（含 GPIO/接线自检固件）
    └── ili9481_spi/            # SPI 示例
```

## 快速开始

```c
#include "esp_lcd_ili9481.h"

// 1) 总线：SPI（并口则用 esp_lcd_new_i80_bus）
spi_bus_config_t bus_config = {
    .sclk_io_num = 14, .mosi_io_num = 13, .miso_io_num = -1,
    .quadwp_io_num = -1, .quadhd_io_num = -1,
    .max_transfer_sz = 320 * 40 * 2,
};
ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus_config, SPI_DMA_CH_AUTO));

// 2) 面板 IO
esp_lcd_panel_io_handle_t io_handle = NULL;
esp_lcd_panel_io_spi_config_t io_config = {
    .cs_gpio_num = 15,
    .dc_gpio_num = 4,
    .spi_mode = 0,
    .pclk_hz = 20 * 1000 * 1000,
    .trans_queue_depth = 10,
    .lcd_cmd_bits = 8,
    .lcd_param_bits = 8,
};
ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io_config, &io_handle));

// 3) 面板
esp_lcd_panel_handle_t panel = NULL;
esp_lcd_panel_dev_config_t panel_config = {
    .reset_gpio_num = -1,                       // 无复位脚时驱动使用软件复位 01h
    .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR, // 该系列模块为 BGR
    .bits_per_pixel = 16,                       // RGB565
};
ESP_ERROR_CHECK(esp_lcd_new_panel_ili9481(io_handle, &panel_config, &panel));

// 4) 初始化（面板只需初始化一次，见下方“注意事项”）
ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
ESP_ERROR_CHECK(esp_lcd_panel_init(panel));               // 内部会送 SLPOUT/MADCTL/COLMOD/DISPON
ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel, true)); // 该系列模块需要 21h INVON
ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));

// 5) 画图：ILI9481 要求像素“高字节先发”，ESP32 的 RGB565 是小端，需要交换两个字节
uint16_t color = 0xF800;                        // 红色
uint16_t wire_color = (color >> 8) | (color << 8);
esp_lcd_panel_draw_bitmap(panel, x0, y0, x1, y1, framebuffer);
```

并口下也可以把字节交换交给 IO 层（效果等价，二选一即可）：

```c
esp_lcd_panel_io_i80_config_t io_config = {
    ...
    .flags.swap_color_bytes = 1,
};
```

## API

### `esp_lcd_new_panel_ili9481()`

```c
esp_err_t esp_lcd_new_panel_ili9481(const esp_lcd_panel_io_handle_t io,
                                    const esp_lcd_panel_dev_config_t *panel_dev_config,
                                    esp_lcd_panel_handle_t *ret_panel);
```

* `panel_dev_config->bits_per_pixel`：`16`（RGB565）或 `18`（RGB666），其它值返回 `ESP_ERR_NOT_SUPPORTED`
* `panel_dev_config->rgb_ele_order`：`LCD_RGB_ELEMENT_ORDER_BGR`（该系列模块）或 `..._RGB`
* `panel_dev_config->reset_gpio_num`：接复位脚时填 GPIO，`-1` 则使用软件复位（01h）
* `panel_dev_config->vendor_config`：可选，指向 `ili9481_vendor_config_t` 以替换初始化序列
* `panel_dev_config->data_endian` 与 `flags`：**不生效**（ILI9481 没有字节序寄存器）

自定义初始化序列：

```c
static const ili9481_lcd_init_cmd_t my_init_cmds[] = {
    // {cmd, { data }, data_size, delay_ms}
    {0xD0, (uint8_t[]){0x07, 0x42, 0x18}, 3, 0},
    // ...
};
ili9481_vendor_config_t vendor_config = {
    .init_cmds = my_init_cmds,
    .init_cmds_size = sizeof(my_init_cmds) / sizeof(my_init_cmds[0]),
};
panel_config.vendor_config = &vendor_config;
```

### 默认初始化序列

组件的默认序列：

```
11 (SLPOUT, 等 120 ms) -> D0=07 42 18 -> D1=00 07 10 -> D2=01 02
                       -> C0=10 3B 00 02 11 -> C5=03
                       -> C8=00 22 37 20 04 00 04 55 77 02 04 00
                       -> 36 (MADCTL) -> 3A (COLMOD) -> 21h INVON(*)
```

* `init()` 会依次发送：`SLPOUT` → 厂商序列 → `MADCTL` → `COLMOD` → 120 ms → `DISPON`。
* `MADCTL` / `COLMOD` 由 `panel_dev_config` 决定；若自定义序列里也包含 `36h`/`3Ah`，驱动会
  以序列里的值为准，并在 `3Ah` 与 `bits_per_pixel` 冲突时给出警告。
* `MADCTL` 默认值 = `ILI9481_MADCTL_HF | BGR` = `0x0A`。
* (*) `INVON` 由应用调用 `esp_lcd_panel_invert_color(panel, true)` 发送（本系列模块需要）。

### 旋转

ILI9481 用 `MADCTL` 的 **B1(HF)/B0(VF)/B5(MV)** 位实现旋转，因此 esp_lcd 标准旋转序列直接可用：

| 旋转 | `swap_xy` | `mirror_x` | `mirror_y` | MADCTL |
|------|-----------|------------|------------|--------|
| 0°   | 0 | 0 | 0 | 0x0A |
| 90°  | 1 | 1 | 0 | 0x28 |
| 180° | 0 | 1 | 1 | 0x09 |
| 270° | 1 | 0 | 1 | 0x2B |

### 其它

* `esp_lcd_panel_set_brightness()` 返回 `ESP_ERR_NOT_SUPPORTED`（ILI9481 无亮度命令），
  调光请用背光 PWM（如 LEDC）。
* 宏定义：`ILI9481_MADCTL_MY/MX/MV/ML/BGR/HF/VF`、`ESP_LCD_ILI9481_VER_MAJOR/MINOR/PATCH`。

## 示例工程

| 示例 | 内容 |
|------|------|
| [`examples/ili9481_i80`](examples/ili9481_i80) | 8 位并口：纯色 / 彩条 / 棋盘 / 渐变 / 四方向旋转 / 开关休眠 / 帧率；另含 GPIO 接线自检固件 |
| [`examples/ili9481_spi`](examples/ili9481_spi) | SPI：同样的测试内容 |

两个示例都可以直接用 `idf.py set-target esp32 && idf.py flash monitor` 运行，
引脚与时钟在 `menuconfig` 中调整。

## 硬件接线要点（8 位并口）

| 引脚 | 要求 |
|------|------|
| RD (RDX) | **必须接 3.3 V / IOVCC**。规格书要求 8 位并口下未使用时接 IOVCC；悬空会导致"命令能执行、显存数据异常"。SPI 模式不使用 RD。|
| D0..D7 | 不要使用 GPIO0（启动 strapping 脚，实测无法输出有效电平），示例默认 D2 = GPIO25 |
| IM[2:0] | `011` = DBI Type B 8-bit（DB[7:0]）；串行为 101/111 |
| RST | 建议接独立 GPIO（配 `reset_gpio_num`）；若与 ESP32 EN 相连则随 MCU 一起复位 |
| WR 时钟 | 规格上限 10 MHz（twc ≥ 100 ns），实测 10 MHz 稳定 |

SPI 接线见 [`examples/ili9481_spi/README.md`](examples/ili9481_spi/README.md)。

## 注意事项

* **面板只初始化一次**：软件复位（01h）会把 ILI9481 打回 sleep-in/显示关闭状态，之后不做
  硬件复位再初始化，屏幕会一直全黑。驱动不会自动重复初始化。
* **像素字节序**：ILI9481 要求高字节先发；ESP32 的 RGB565 是小端，需要应用层交换字节
  （或并口下设置 `io_config.flags.swap_color_bytes = 1`）。顺序错了表现为形状正确但颜色不对
  （红→蓝、绿→品红）。
* **PSRAM 与 DMA**：ESP32（LX6）的 DMA 不能访问 PSRAM，绘图缓冲必须放在内部 RAM；
  并口驱动内部还会按 `max_transfer_bytes` 再分配一块格式转换缓冲（8 位总线为 2 倍大小）。
* **帧率相关的 IDF 配置**：`CONFIG_FREERTOS_HZ=1000` 与 `CONFIG_COMPILER_OPTIMIZATION_PERF=y`
  对并口/SPI 的刷新率影响很大（详见两个示例的 README）。

## 许可

Apache-2.0，见各源文件头部的 SPDX 标识。
