// Panels on MIPI DSI (the ESP32-P4 boards): the EK79007 1024x600 on Elecrow's
// 9" CrowPanel Advanced. Timing and setup as in Elecrow's demo BSP
// (bsp_display.c): two lanes at 900 Mbps, a 51 MHz pixel clock, RGB565.
//
// The DSI controller scans two frame buffers in PSRAM straight to the panel.
// LVGL draws into them directly (direct mode) and swaps them on vsync, so
// there is no copy and no tearing.
#include "board_def.h"
#include "sdkconfig.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_ldo_regulator.h"
#include <string.h>
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_ek79007.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_private/periph_ctrl.h"
#include "hal/mipi_dsi_ll.h"
#include "hal/mipi_dsi_host_ll.h"
#include "hal/mipi_dsi_phy_ll.h"
#include "hal/mipi_dsi_brg_ll.h"
#include "soc/mipi_dsi_bridge_struct.h"
#include "hal/dw_gdma_ll.h"
#include "soc/mipi_dsi_host_struct.h"

static const char *TAG = "board";

#define DSI_PHY_LDO_CHAN   3        // VDD_MIPI_DPHY
#define DSI_PHY_LDO_MV     2500
#define BL_FREQ_HZ         30000    // as Elecrow's demo: no audible whine from the boost converter
#define BL_BITS            LEDC_TIMER_11_BIT
// The panel draws most of the board's 8-10 W. Full brightness is rarely
// needed indoors; 80% is still bright and runs cooler.
#define BL_PERCENT         80       // the default level, until the hub says otherwise

const board_info_t *board(void) { return &BOARD.info; }
int board_boot_button(void) { return 0; }

static void backlight_init(void)
{
    const ledc_timer_config_t t = {
        .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = BL_BITS,
        .timer_num = LEDC_TIMER_0, .freq_hz = BL_FREQ_HZ, .clk_cfg = LEDC_AUTO_CLK,
    };
    const ledc_channel_config_t c = {
        .gpio_num = BOARD.bl, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = LEDC_CHANNEL_0,
        .timer_sel = LEDC_TIMER_0, .duty = 0,
    };
    ledc_timer_config(&t);
    ledc_channel_config(&c);
}

static int s_level = BL_PERCENT;

static void set_duty(int pct)
{
    const uint32_t full = (1u << BL_BITS) - 1;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, full * (uint32_t)pct / 100);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

void board_backlight(bool on) { set_duty(on ? s_level : 0); }

void board_backlight_level(int pct)
{
    s_level = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    set_duty(s_level);
}

int board_backlight_get(void) { return s_level; }

static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_handle_t s_panel;

void board_backlight_cycle(void)
{
    backlight_init();                   // in case the PWM itself was knocked out
    set_duty(0);
    vTaskDelay(pdMS_TO_TICKS(500));
    set_duty(s_level);
    ESP_LOGW(TAG, "backlight cycled (%d%%)", s_level);
}

esp_err_t board_lcd_wake(void)
{
    if (!s_io) return ESP_ERR_INVALID_STATE;
    esp_err_t err = esp_lcd_panel_io_tx_param(s_io, 0x11, NULL, 0);        // sleep out
    vTaskDelay(pdMS_TO_TICKS(120));
    if (err == ESP_OK) err = esp_lcd_panel_io_tx_param(s_io, 0x29, NULL, 0);   // display on
    ESP_LOGW(TAG, "LCD wake: %s", esp_err_to_name(err));
    return err;
}

esp_err_t board_screen_copy(lv_display_t *d, void *dst, size_t len)
{
    void *fb0 = NULL, *fb1 = NULL;
    if (!s_panel || esp_lcd_dpi_panel_get_frame_buffer(s_panel, 2, &fb0, &fb1) != ESP_OK) return ESP_ERR_INVALID_STATE;
    // LVGL draws into the active buffer; after each frame it hands that one
    // to the panel and switches, so the other one is what is showing.
    const lv_draw_buf_t *act = lv_display_get_buf_active(d);
    const void *shown = act && act->data == fb0 ? fb1 : fb0;
    const size_t fb = (size_t)BOARD.info.w * BOARD.info.h * 2;
    if (!shown || len < fb) return ESP_ERR_INVALID_SIZE;
    memcpy(dst, shown, fb);
    return ESP_OK;
}

// The panel and the reads and writes to it, one at a time (the check below,
// the web page's buttons).
static SemaphoreHandle_t s_lcd_lock;

// Reset the panel and send it its setup again: the EK79007 driver's own
// commands (its vendor_specific_init_default, which this board uses), then
// display on. Not esp_lcd_panel_init(): after the commands that also sets up
// the DSI host's DPI side again, reprogramming the DMA channel that is
// scanning the frame buffers out, and that crashed the board (a core dump
// from 0.12.0, in dw_gdma_channel_use_link_list). The host side never
// stopped; only the panel lost its state.
static esp_err_t lcd_reinit_locked(void)
{
    static const struct { uint8_t cmd, val; } setup[] = {
        {0x80, 0x8B}, {0x81, 0x78}, {0x82, 0x84}, {0x83, 0x88}, {0x84, 0xA8}, {0x85, 0xE3}, {0x86, 0x88},
    };
    // As at start: the panel set up in command mode, then the video stream
    // started. (Setting it up with the video still running left it black.)
    mipi_dsi_host_ll_enable_video_mode(&MIPI_DSI_HOST, false);
    esp_err_t err = esp_lcd_panel_reset(s_panel);
    for (size_t i = 0; err == ESP_OK && i < sizeof setup / sizeof setup[0]; i++)
        err = esp_lcd_panel_io_tx_param(s_io, setup[i].cmd, &setup[i].val, 1);
    if (err == ESP_OK) err = esp_lcd_panel_io_tx_param(s_io, 0x11, NULL, 0);   // sleep out
    vTaskDelay(pdMS_TO_TICKS(120));
    if (err == ESP_OK) err = esp_lcd_panel_io_tx_param(s_io, 0x29, NULL, 0);   // display on
    mipi_dsi_host_ll_enable_video_mode(&MIPI_DSI_HOST, true);
    mipi_dsi_host_ll_set_clock_lane_state(&MIPI_DSI_HOST, MIPI_DSI_LL_CLOCK_LANE_STATE_AUTO);
    // and the bridge's DPI output on again, its settings taken at the next
    // frame (the end of IDF's dpi_panel_init, without its DMA part)
    mipi_dsi_brg_ll_enable_dpi_output(&MIPI_DSI_BRIDGE, true);
    mipi_dsi_brg_ll_update_dpi_config(&MIPI_DSI_BRIDGE);
    ESP_LOGW(TAG, "LCD reinit: %s", esp_err_to_name(err));
    return err;
}

esp_err_t board_lcd_reinit(void)
{
    if (!s_panel || !s_lcd_lock) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_lcd_lock, portMAX_DELAY);
    const esp_err_t err = lcd_reinit_locked();
    xSemaphoreGive(s_lcd_lock);
    return err;
}

// The 9" panel has gone black with the board still running: the backlight on,
// frames still sent, touch working. Sleep-out and display-on didn't help;
// only a reset and the panel's init again brought it back. The panel can't be
// asked whether it is showing: IDF's DSI read switches the host out of video
// mode for good, which itself blanks the screen. So the display asks for a
// refresh (board_lcd_refresh) at the first touch after a quiet spell, and a
// task of its own does it, off the LVGL task.
static board_lcd_state_t s_lcd;
static TaskHandle_t s_refresher;

static void lcd_refresh_task(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        xSemaphoreTake(s_lcd_lock, portMAX_DELAY);
        lcd_reinit_locked();
        xSemaphoreGive(s_lcd_lock);
        s_lcd.fixes++;
        s_lcd.last_fix_s = (uint32_t)(esp_timer_get_time() / 1000000);
    }
}

void board_lcd_refresh(void) { if (s_refresher) xTaskNotifyGive(s_refresher); }

board_lcd_state_t board_lcd_state(void) { return s_lcd; }

static esp_err_t lcd_init(esp_lcd_panel_io_handle_t *io, esp_lcd_panel_handle_t *panel)
{
    // The DSI PHY runs from one of the chip's own LDOs.
    static esp_ldo_channel_handle_t ldo;
    const esp_ldo_channel_config_t lc = { .chan_id = DSI_PHY_LDO_CHAN, .voltage_mv = DSI_PHY_LDO_MV };
    esp_err_t err = esp_ldo_acquire_channel(&lc, &ldo);
    if (err != ESP_OK) return err;

    // A restart in software (a crash, an update, the web page) leaves the
    // DSI host and its PHY powered and the frame DMA as they were, and IDF
    // only powers them on: the board then came up with the old frame on the
    // glass, the DMA never finishing a frame, and LVGL waiting for it for
    // good (a core dump from 0.12.3: taskLVGL in lvgl_port_flush_callback,
    // main in lvgl_port_lock). Switch them off and reset them first.
    PERIPH_RCC_ATOMIC() {
        mipi_dsi_ll_enable_bus_clock(0, true);
        dw_gdma_ll_enable_bus_clock(0, true);
    }
    mipi_dsi_host_ll_power_on_off(&MIPI_DSI_HOST, false);
    mipi_dsi_phy_ll_power_on_off(&MIPI_DSI_HOST, false);
    PERIPH_RCC_ATOMIC() {
        dw_gdma_ll_reset_register(0);
        mipi_dsi_ll_reset_register(0);
    }
    vTaskDelay(pdMS_TO_TICKS(5));

    esp_lcd_dsi_bus_handle_t bus;
    const esp_lcd_dsi_bus_config_t bc = {
        .bus_id = 0, .num_data_lanes = 2,
        .phy_clk_src = MIPI_DSI_PHY_CLK_SRC_DEFAULT, .lane_bit_rate_mbps = 900,
    };
    if ((err = esp_lcd_new_dsi_bus(&bc, &bus)) != ESP_OK) return err;
    const esp_lcd_dbi_io_config_t dbi = { .virtual_channel = 0, .lcd_cmd_bits = 8, .lcd_param_bits = 8 };
    if ((err = esp_lcd_new_panel_io_dbi(bus, &dbi, io)) != ESP_OK) return err;

    const esp_lcd_dpi_panel_config_t dpi = {
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = 51,
        .virtual_channel = 0,
        .pixel_format = LCD_COLOR_PIXEL_FORMAT_RGB565,
        .num_fbs = 2,
        .video_timing = {
            .h_size = BOARD.info.w, .v_size = BOARD.info.h,
            .hsync_pulse_width = 70, .hsync_back_porch = 160, .hsync_front_porch = 160,
            .vsync_pulse_width = 10, .vsync_back_porch = 23, .vsync_front_porch = 12,
        },
        .flags.use_dma2d = true,
    };
    ek79007_vendor_config_t vendor = { .mipi_config = { .dsi_bus = bus, .dpi_config = &dpi } };
    const esp_lcd_panel_dev_config_t pc = {
        .reset_gpio_num = BOARD.rst,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = &vendor,
    };
    if ((err = esp_lcd_new_panel_ek79007(*io, &pc, panel)) != ESP_OK) return err;
    esp_lcd_panel_reset(*panel);
    return esp_lcd_panel_init(*panel);
}

lv_display_t *board_display_start(void)
{
    backlight_init();
    board_backlight(false);
    if (BOARD.audio && BOARD.a_en >= 0) {     // the speaker's amplifier off until something plays
        const gpio_config_t g = { .pin_bit_mask = 1ULL << BOARD.a_en, .mode = GPIO_MODE_OUTPUT };
        gpio_config(&g);
        gpio_set_level(BOARD.a_en, BOARD.a_en_low);
    }

    esp_lcd_panel_io_handle_t io;
    esp_lcd_panel_handle_t panel;
    esp_err_t err = lcd_init(&io, &panel);
    if (err != ESP_OK) { ESP_LOGE(TAG, "LCD: %s", esp_err_to_name(err)); return NULL; }
    s_io = io;
    s_panel = panel;
    s_lcd_lock = xSemaphoreCreateMutex();
    xTaskCreate(lcd_refresh_task, "lcdfix", 3072, NULL, 2, &s_refresher);
    const lvgl_port_display_cfg_t dc = {
        .io_handle = io,
        .panel_handle = panel,
        .control_handle = panel,
        .buffer_size = BOARD.info.w * BOARD.info.h,
        .double_buffer = true,
        .hres = BOARD.info.w,
        .vres = BOARD.info.h,
        .color_format = LV_COLOR_FORMAT_RGB565,
        // sw_rotate: the EK79007 cannot swap axes, and this stops esp_lvgl_port asking it to.
        .flags = { .buff_spiram = true, .direct_mode = true, .sw_rotate = true },
    };
    const lvgl_port_display_dsi_cfg_t dsi = { .flags = { .avoid_tearing = true } };
    lv_display_t *d = lvgl_port_add_disp_dsi(&dc, &dsi);
    if (!d) ESP_LOGE(TAG, "LVGL display: could not add the DSI panel");
    return d;
}

// A video frame straight to the screen, while LVGL is held off
// (display/player.c): the DPI panel copies it into the frame buffer that is
// showing with DMA2D, in a few ms (LVGL's software copy of a full-screen
// image took ~140 ms). The copy runs on after this returns; the caller keeps
// px untouched until its next frame, 50 ms on.
void board_video_draw(int x, int y, int w, int h, const uint16_t *px)
{
    if (!s_panel || !s_lcd_lock || w <= 0 || h <= 0) return;
    if (xSemaphoreTake(s_lcd_lock, 0) != pdTRUE) return;     // the panel is being set up again: skip one
    esp_lcd_panel_draw_bitmap(s_panel, x, y, x + w, y + h, px);
    xSemaphoreGive(s_lcd_lock);
}
void board_video_draw_done(void) {}
bool board_video_byteswap(void) { return false; }   // unused: the 9"'s video goes through LVGL
