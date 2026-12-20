// Panels on a 16-bit RGB parallel bus (the 7" CrowPanel ESP32-S3).
//
// The S3 scans the picture out of two frame buffers in PSRAM. LVGL draws
// straight into the one not showing and swaps them at the next frame
// (esp_lvgl_port's avoid_tearing), so there are no separate draw buffers.
// Bounce buffers in internal RAM sit between PSRAM and the LCD peripheral:
// without them, Wi-Fi and flash traffic starve the scan-out and the picture
// shifts sideways. The program runs from PSRAM (sdkconfig:
// SPIRAM_XIP_FROM_PSRAM), so flash writes need not stop the cache, and the
// scan-out keeps going through them.
#include "board_def.h"
#include "sdkconfig.h"
#include <string.h>
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_lcd_panel_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"

static const char *TAG = "board";

#define BOUNCE_LINES 10             // each of the two bounce buffers, in internal RAM

const board_info_t *board(void) { return &BOARD.info; }
int board_boot_button(void) { return -1; }     // GPIO 0 is the panel's PCLK

// ---------------------------------------------------------------- backlight

static int s_level = 100;

static void backlight_init(void)
{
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
}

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

// ---------------------------------------------------------------- panel

static esp_lcd_panel_handle_t s_panel;

static esp_err_t lcd_init(esp_lcd_panel_handle_t *panel)
{
    esp_lcd_rgb_panel_config_t pc = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .timings = {
            .pclk_hz = BOARD.pclk_mhz * 1000 * 1000,
            .h_res = BOARD.info.w,
            .v_res = BOARD.info.h,
            .hsync_front_porch = BOARD.hfp, .hsync_pulse_width = BOARD.hpw, .hsync_back_porch = BOARD.hbp,
            .vsync_front_porch = BOARD.vfp, .vsync_pulse_width = BOARD.vpw, .vsync_back_porch = BOARD.vbp,
            .flags = { .pclk_active_neg = BOARD.pclk_neg },
        },
        .data_width = 16,
        .bits_per_pixel = 16,
        .num_fbs = 2,
        .bounce_buffer_size_px = BOARD.info.w * BOUNCE_LINES,
        .hsync_gpio_num = BOARD.hsync,
        .vsync_gpio_num = BOARD.vsync,
        .de_gpio_num = BOARD.de,
        .pclk_gpio_num = BOARD.pclk,
        .disp_gpio_num = -1,
        .flags = { .fb_in_psram = 1 },
    };
    for (int i = 0; i < 16; i++) pc.data_gpio_nums[i] = BOARD.data[i];
    esp_err_t err = esp_lcd_new_rgb_panel(&pc, panel);
    if (err != ESP_OK) return err;
    if ((err = esp_lcd_panel_reset(*panel)) != ESP_OK) return err;
    return esp_lcd_panel_init(*panel);
}

lv_display_t *board_display_start(void)
{
    backlight_init();
    board_backlight(false);

    esp_lcd_panel_handle_t panel;
    esp_err_t err = lcd_init(&panel);
    if (err != ESP_OK) { ESP_LOGE(TAG, "LCD: %s", esp_err_to_name(err)); return NULL; }
    s_panel = panel;
    const lvgl_port_display_cfg_t dc = {
        .panel_handle = panel,
        .buffer_size = BOARD.info.w * BOARD.info.h,
        .double_buffer = true,
        .hres = BOARD.info.w,
        .vres = BOARD.info.h,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .flags = { .buff_spiram = true, .direct_mode = true },
    };
    const lvgl_port_display_rgb_cfg_t rgb = { .flags = { .bb_mode = true, .avoid_tearing = true } };
    lv_display_t *d = lvgl_port_add_disp_rgb(&dc, &rgb);
    if (!d) ESP_LOGE(TAG, "LVGL display: could not add the RGB panel");
    return d;
}

// The frame on the glass: LVGL draws into the active buffer and hands it to
// the panel when the frame is done, so the other one is what is showing.
esp_err_t board_screen_copy(lv_display_t *d, void *dst, size_t len)
{
    void *fb0 = NULL, *fb1 = NULL;
    if (!s_panel || esp_lcd_rgb_panel_get_frame_buffer(s_panel, 2, &fb0, &fb1) != ESP_OK) return ESP_ERR_INVALID_STATE;
    const lv_draw_buf_t *act = lv_display_get_buf_active(d);
    const void *shown = act && act->data == fb0 ? fb1 : fb0;
    const size_t fb = (size_t)BOARD.info.w * BOARD.info.h * 2;
    if (!shown || len < fb) return ESP_ERR_INVALID_SIZE;
    memcpy(dst, shown, fb);
    return ESP_OK;
}

// Video, drawn past LVGL (video.c, while the player holds LVGL off): the
// driver copies the band into the frame buffer being shown. Its pixels are
// in the CPU's byte order (board_video_byteswap() is false here).
void board_video_draw(int x, int y, int w, int h, const uint16_t *px)
{
    if (!s_panel || w <= 0 || h <= 0) return;
    if (!lvgl_port_lock(200)) return;
    esp_lcd_panel_draw_bitmap(s_panel, x, y, x + w, y + h, px);
    lvgl_port_unlock();
}

void board_video_draw_done(void) {}      // the copy above is done when it returns
bool board_video_byteswap(void) { return false; }

// The DSI panel's recovery calls: nothing to do on an RGB panel, which is
// driven by the S3 every frame and has no controller to lose its state.
esp_err_t board_lcd_wake(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t board_lcd_reinit(void) { return ESP_ERR_NOT_SUPPORTED; }
board_lcd_state_t board_lcd_state(void) { return (board_lcd_state_t){ 0 }; }
void board_lcd_refresh(void) {}
