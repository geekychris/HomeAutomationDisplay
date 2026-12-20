// One board's wiring. Private to the board component: the rest of the
// firmware sees board.h only.
#pragma once
#include <stdbool.h>
#include "board.h"

typedef enum { LCD_ILI9341, LCD_ST7796, LCD_EK79007, LCD_RGB } lcd_chip_t;   // LCD_RGB: a 16-bit RGB parallel panel (board_rgb.c)

typedef enum {
    TOUCH_XPT2046_GPIO,     // resistive, bit-banged on pins of its own
    TOUCH_XPT2046_SPI,      // resistive, a second device on the LCD's SPI bus
    TOUCH_GT911,            // capacitive, I2C
    TOUCH_FT6336,           // capacitive, I2C (the FT5x06 family)
} touch_kind_t;

typedef struct {
    board_info_t info;

    // The panel. SPI pins are unused on MIPI DSI boards.
    lcd_chip_t lcd;
    int sclk, mosi, miso, cs, dc, rst;
    int pclk_mhz;
    bool bgr;               // colour order BGR rather than RGB
    bool invert;            // the panel needs its colours inverted
    bool swap_xy, mirror_x, mirror_y;   // native orientation -> landscape
    // RGB parallel panels (LCD_RGB) only: sync pins, the 16 data pins in
    // esp_lcd's order (B0-B4, G0-G5, R0-R4) and the timings.
    int de, vsync, hsync, pclk;
    int data[16];
    int hfp, hpw, hbp, vfp, vpw, vbp;   // porches and sync pulse widths, in pixels and lines
    bool pclk_neg;                      // data sampled on PCLK's falling edge
    int bl;                 // backlight GPIO
    bool bl_low;            // backlight on when the pin is low

    // Touch.
    touch_kind_t touch;
    int t_sclk, t_mosi, t_miso;         // XPT2046_GPIO only
    int t_cs, t_irq;                    // XPT2046 (IRQ low = touched; -1: none)
    int t_sda, t_scl, t_int, t_rst;     // I2C touch (-1: not connected)
    int t_i2c_khz;                      // I2C touch clock (0: 400 kHz)
    int t_x_max, t_y_max;               // I2C touch: its own coordinate range
    bool t_swap_xy, t_mirror_x, t_mirror_y;   // I2C touch -> landscape screen
    bool t_pca9557;         // GT911 reset through a PCA9557 IO expander (0x18) when one answers,
                            // else through t_rst (the 7" CrowPanel: older boards have the expander)

    // Audio out: an I2S amplifier (audio.c). Only boards with a speaker.
    bool audio;
    int a_bclk, a_ws, a_dout;           // I2S
    int a_en;                           // the amplifier's enable, or -1
    bool a_en_low;                      // ... on when the pin is low
    uint8_t a_max;          // loudest output, % of full scale (0: 100). The 9"'s amplifiers upset
                            // the touch controller and backlight above ~45%.
} board_def_t;

extern const board_def_t BOARD;
