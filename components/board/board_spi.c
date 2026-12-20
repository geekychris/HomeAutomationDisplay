// Panels on SPI (the classic-ESP32 boards): ILI9341 and ST7796.
#include "board_def.h"
#include "sdkconfig.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_st7796.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"

static const char *TAG = "board";

#define LCD_HOST SPI2_HOST
#define LINES 10                    // draw buffer height: two of these, in internal RAM

#ifdef CONFIG_HAD_LCD_INVERT
#define FLIP_INVERT true
#else
#define FLIP_INVERT false
#endif
#ifdef CONFIG_HAD_LCD_MIRROR_X
#define FLIP_MIRROR_X true
#else
#define FLIP_MIRROR_X false
#endif

const board_info_t *board(void) { return &BOARD.info; }
int board_boot_button(void) { return 0; }

// The SPI bus, shared with the touch controller on boards where it sits on it.
esp_err_t board_spi_bus(void)
{
    static bool up;
    if (up) return ESP_OK;
    const spi_bus_config_t bus = {
        .sclk_io_num = BOARD.sclk,
        .mosi_io_num = BOARD.mosi,
        // Only read when touch shares the bus. On the 2.8" board GPIO 12 is
        // MISO, and a strapping pin best left alone.
        .miso_io_num = BOARD.touch == TOUCH_XPT2046_SPI ? BOARD.miso : -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = BOARD.info.w * LINES * 2,
    };
    esp_err_t err = spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO);
    up = err == ESP_OK;
    return err;
}

static esp_err_t lcd_init(esp_lcd_panel_io_handle_t *io, esp_lcd_panel_handle_t *panel)
{
    esp_err_t err = board_spi_bus();
    if (err != ESP_OK) return err;
    const esp_lcd_panel_io_spi_config_t ioc = {
        .dc_gpio_num = BOARD.dc,
        .cs_gpio_num = BOARD.cs,
        .pclk_hz = BOARD.pclk_mhz * 1000 * 1000,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 10,
    };
    if ((err = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &ioc, io)) != ESP_OK) return err;
    const esp_lcd_panel_dev_config_t pc = {
        .reset_gpio_num = BOARD.rst,        // -1 where it is tied to EN
        .rgb_ele_order = BOARD.bgr ? LCD_RGB_ELEMENT_ORDER_BGR : LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    switch (BOARD.lcd) {
    case LCD_ILI9341: err = esp_lcd_new_panel_ili9341(*io, &pc, panel); break;
    case LCD_ST7796:  err = esp_lcd_new_panel_st7796(*io, &pc, panel); break;
    default:          err = ESP_ERR_NOT_SUPPORTED; break;
    }
    if (err != ESP_OK) return err;
    esp_lcd_panel_reset(*panel);
    esp_lcd_panel_init(*panel);
    // Batches of the same board differ: the menuconfig options flip the board's default.
    esp_lcd_panel_invert_color(*panel, BOARD.invert != FLIP_INVERT);
    esp_lcd_panel_disp_on_off(*panel, true);
    return ESP_OK;
}

static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_handle_t s_panel;

lv_display_t *board_display_start(void)
{
    // The backlight on PWM, so it can dim.
    const ledc_timer_config_t t = {
        .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0, .freq_hz = 5000, .clk_cfg = LEDC_AUTO_CLK,
    };
    const ledc_channel_config_t c = {
        .gpio_num = BOARD.bl, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = LEDC_CHANNEL_0,
        .timer_sel = LEDC_TIMER_0, .duty = BOARD.bl_low ? 1023 : 0,
    };
    ledc_timer_config(&t);
    ledc_channel_config(&c);
    board_backlight(false);

    esp_lcd_panel_io_handle_t io;
    esp_lcd_panel_handle_t panel;
    esp_err_t err = lcd_init(&io, &panel);
    s_io = io;
    s_panel = panel;
    if (err != ESP_OK) { ESP_LOGE(TAG, "LCD: %s", esp_err_to_name(err)); return NULL; }
    const lvgl_port_display_cfg_t dc = {
        .io_handle = io,
        .panel_handle = panel,
        .buffer_size = BOARD.info.w * LINES,
        .double_buffer = true,
        .hres = BOARD.info.w,
        .vres = BOARD.info.h,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .rotation = { .swap_xy = BOARD.swap_xy, .mirror_x = BOARD.mirror_x != FLIP_MIRROR_X,
                      .mirror_y = BOARD.mirror_y },
        .flags = { .buff_dma = true, .swap_bytes = true },
    };
    lv_display_t *d = lvgl_port_add_disp(&dc);
    if (!d) ESP_LOGE(TAG, "LVGL display: no memory for draw buffers?");
    return d;
}

// Video, drawn past LVGL (video.c). The panel driver queues the pixels and
// sends them by DMA; its next command waits for them, so the caller can fill
// one buffer while the other goes out. The LVGL lock keeps LVGL's own
// drawing (if any) from interleaving.
void board_video_draw(int x, int y, int w, int h, const uint16_t *px)
{
    if (!s_panel || w <= 0 || h <= 0) return;
    if (!lvgl_port_lock(200)) return;
    esp_lcd_panel_draw_bitmap(s_panel, x, y, x + w, y + h, px);
    lvgl_port_unlock();
}

void board_video_draw_done(void)
{
    if (!s_io || !lvgl_port_lock(200)) return;
    esp_lcd_panel_io_tx_param(s_io, 0x00, NULL, 0);    // NOP, sent once the pixels have gone
    lvgl_port_unlock();
}

bool board_video_byteswap(void) { return true; }

static int s_level = 100;

static void set_duty(int pct)
{
    uint32_t duty = (uint32_t)pct * 1023 / 100;
    if (BOARD.bl_low) duty = 1023 - duty;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

void board_backlight(bool on) { set_duty(on ? s_level : 0); }

void board_backlight_level(int pct)
{
    s_level = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    set_duty(s_level);
}

int board_backlight_get(void) { return s_level; }
void board_backlight_cycle(void) { set_duty(0); vTaskDelay(pdMS_TO_TICKS(500)); set_duty(s_level); }
esp_err_t board_lcd_wake(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t board_screen_copy(lv_display_t *d, void *dst, size_t len) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t board_lcd_reinit(void) { return ESP_ERR_NOT_SUPPORTED; }
board_lcd_state_t board_lcd_state(void) { return (board_lcd_state_t){ 0 }; }
void board_lcd_refresh(void) {}
