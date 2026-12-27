// The boards this firmware knows, one of which is built in (menuconfig:
// Home Automation Display -> Board). Pins and quirks come from each maker's
// schematics and demo code.
#include "board_def.h"
#include "sdkconfig.h"

// The board's id, also written into the image as "HADBOARD:<id>" (below), so
// an over-the-air update can tell which board an image was built for.
#define BOARD_ID_CYD28          "cyd28"
#define BOARD_ID_ST7796R        "st7796r"
#define BOARD_ID_SUNTON35C      "sunton35c"
#define BOARD_ID_CROWPANEL_P4_9 "crowpanel_p4_9"
#define BOARD_ID_CROWPANEL_S3_7 "crowpanel_s3_7"

#if CONFIG_HAD_BOARD_CYD28
#define BOARD_ID BOARD_ID_CYD28
// ESP32-2432S028R "Cheap Yellow Display" and clones (ELEGOO E32R28T).
// ILI9341 240x320, XPT2046 resistive touch on pins of its own.
const board_def_t BOARD = {
    .info = { BOARD_ID_CYD28, "2.8\" Cheap Yellow Display", 320, 240 },
    .lcd = LCD_ILI9341, .sclk = 14, .mosi = 13, .miso = -1, .cs = 15, .dc = 2, .rst = -1,
    .pclk_mhz = 40, .bgr = true, .swap_xy = true,
    .bl = 21,
    .touch = TOUCH_XPT2046_GPIO, .t_sclk = 25, .t_mosi = 32, .t_miso = 39, .t_cs = 33, .t_irq = 36,
};

#elif CONFIG_HAD_BOARD_ST7796R || CONFIG_HAD_BOARD_SUNTON35C
// Sunton ESP32-3248S035R/C and ELEGOO / LCDwiki E32R35T, E32R40T: the same
// wiring. ST7796 320x480 (landscape: rows and columns swapped), reset tied to
// EN, backlight through a transistor on 27. Sunton's demo, LCDwiki's init and
// ESP3D-TFT all agree on BGR with no inversion.
#define ST7796_PANEL \
    .lcd = LCD_ST7796, .sclk = 14, .mosi = 13, .miso = 12, .cs = 15, .dc = 2, .rst = -1, \
    .pclk_mhz = 40, .bgr = true, .swap_xy = true, .bl = 27

#if CONFIG_HAD_BOARD_ST7796R
#define BOARD_ID BOARD_ID_ST7796R
// The resistive ones: XPT2046 on the LCD's SPI bus, CS 33, pen IRQ 36.
const board_def_t BOARD = {
    .info = { BOARD_ID_ST7796R, "3.5\"/4.0\" ST7796 (resistive)", 480, 320 },
    ST7796_PANEL,
    .touch = TOUCH_XPT2046_SPI, .t_cs = 33, .t_irq = 36,
};
#else
#define BOARD_ID BOARD_ID_SUNTON35C
// The capacitive one: GT911 on I2C. Its INT pin is not reliably connected,
// so it is polled, and touch.c asks both of its possible addresses.
const board_def_t BOARD = {
    .info = { BOARD_ID_SUNTON35C, "3.5\" Sunton ESP32-3248S035C", 480, 320 },
    ST7796_PANEL,
    .touch = TOUCH_GT911, .t_sda = 33, .t_scl = 32, .t_int = -1, .t_rst = 25,
    .t_x_max = 320, .t_y_max = 480, .t_swap_xy = true,
};
#endif

#elif CONFIG_HAD_BOARD_CROWPANEL_P4_9
#define BOARD_ID BOARD_ID_CROWPANEL_P4_9
// Elecrow CrowPanel Advanced 9" ESP32-P4 HMI. EK79007 1024x600 on two MIPI
// DSI lanes (board_dsi.c), already landscape. GT911 touch on I2C, reporting
// screen coordinates. Backlight: the boost converter's enable on GPIO 31.
// From Elecrow's demos and schematics (github.com/Elecrow-RD, V1.0-V1.2).
const board_def_t BOARD = {
    .info = { BOARD_ID_CROWPANEL_P4_9, "9\" CrowPanel Advanced ESP32-P4", 1024, 600 },
    .lcd = LCD_EK79007, .rst = 41, .bl = 31,
    .touch = TOUCH_GT911, .t_sda = 45, .t_scl = 46, .t_int = 42, .t_rst = 40,
    .t_x_max = 1024, .t_y_max = 600,
    // The speaker: an I2S amplifier, as in Elecrow's speaker example for the
    // 7/9/10.1" boards (example/V1.2/Micropython/speaker.py). Its enable on
    // GPIO 30 is active low: the example writes `not state`.
    .audio = true, .a_bclk = 22, .a_ws = 21, .a_dout = 23, .a_en = 30, .a_en_low = true, .a_max = 42,
};

#elif CONFIG_HAD_BOARD_CROWPANEL_S3_7
#define BOARD_ID BOARD_ID_CROWPANEL_S3_7
// Elecrow CrowPanel 7.0" ESP32-S3 HMI (ESP32-S3-WROOM-1-N4R8: 4 MB flash, 8 MB
// octal PSRAM). 800x480 on a 16-bit RGB parallel bus (board_rgb.c), already
// landscape. GT911 touch on I2C 19/20 (its INT is not wired to the S3): reset
// by a PCA9557 expander on the older boards, by GPIO 38 on V3.0. Backlight on
// GPIO 2. From Elecrow's V3.0 ESP-IDF example
// (github.com/Elecrow-RD/CrowPanel-7.0-HMI-ESP32-Display-800x480).
const board_def_t BOARD = {
    .info = { BOARD_ID_CROWPANEL_S3_7, "7\" CrowPanel ESP32-S3", 800, 480 },
    .lcd = LCD_RGB, .pclk_mhz = 15, .rst = -1,
    .de = 41, .vsync = 40, .hsync = 39, .pclk = 0,
    .data = { 15, 7, 6, 5, 4,  9, 46, 3, 8, 16, 1,  14, 21, 47, 48, 45 },
    .hfp = 40, .hpw = 48, .hbp = 40, .vfp = 1, .vpw = 31, .vbp = 13, .pclk_neg = true,
    .bl = 2,
    .touch = TOUCH_GT911, .t_sda = 19, .t_scl = 20, .t_int = -1, .t_rst = 38, .t_pca9557 = true, .t_i2c_khz = 100,
    .t_x_max = 800, .t_y_max = 480,
};

#else
#error "No board entry for the board chosen in menuconfig"
#endif

// ota.c refuses an image without this board's tag; the hub reads it to know
// which board an uploaded image is for.
__attribute__((used)) const char had_board_tag[] = "HADBOARD:" BOARD_ID;
