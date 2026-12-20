// Touch: an XPT2046 resistive controller (with a 3-point calibration kept in
// NVS), or a GT911 / FT6336 capacitive one through esp_lcd_touch.
//
// The XPT2046 either has pins of its own, bit-banged (the 2.8" board, which
// leaves SPI3 for the microSD slot), or is a second device on the LCD's SPI
// bus. A few microseconds per sample, at most every 30 ms, costs nothing.
#include "board_def.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#include <stdlib.h>
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "esp_lcd_touch.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_lcd_touch_ft5x06.h"
#include "esp_lcd_panel_io_interface.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "nvs.h"

static const char *TAG = "touch";

esp_err_t board_spi_bus(void);      // board_spi.c (absent on boards without SPI panels)
// The P4 boards have no SPI panel, so no board_spi.c; their touch is on I2C.
__attribute__((weak)) esp_err_t board_spi_bus(void) { return ESP_ERR_NOT_SUPPORTED; }

// ---------------------------------------------------------------- XPT2046

// Command bytes: start bit, channel, 12-bit differential mode, and PD = 00 so
// the pen interrupt stays enabled between conversions.
#define CMD_X  0xD0
#define CMD_Y  0x90
#define CMD_Z1 0xB0
#define CMD_Z2 0xC0
#define Z_MIN  300                  // below this the plate is barely touched and positions are noise

static spi_device_handle_t s_spi;   // XPT2046_SPI
static float s_cal[6];              // screen = [a b c; d e f] * (raw x, raw y, 1)
static bool  s_have_cal;

static uint16_t xfer_gpio(uint8_t cmd)
{
    for (int i = 7; i >= 0; i--) {
        gpio_set_level(BOARD.t_mosi, (cmd >> i) & 1);
        esp_rom_delay_us(1);
        gpio_set_level(BOARD.t_sclk, 1);
        esp_rom_delay_us(1);
        gpio_set_level(BOARD.t_sclk, 0);
    }
    gpio_set_level(BOARD.t_mosi, 0);
    // One busy clock, then the 12 result bits, MSB first, then padding.
    uint16_t v = 0;
    for (int i = 0; i < 16; i++) {
        gpio_set_level(BOARD.t_sclk, 1);
        esp_rom_delay_us(1);
        v = (v << 1) | gpio_get_level(BOARD.t_miso);
        gpio_set_level(BOARD.t_sclk, 0);
        esp_rom_delay_us(1);
    }
    return (v >> 3) & 0x0FFF;
}

static uint16_t xfer_spi(uint8_t cmd)
{
    spi_transaction_t t = {
        .flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA,
        .length = 24,
        .tx_data = { cmd, 0, 0 },
    };
    if (spi_device_polling_transmit(s_spi, &t) != ESP_OK) return 0;
    return (((uint16_t)t.rx_data[1] << 8) | t.rx_data[2]) >> 3 & 0x0FFF;
}

static uint16_t xfer(uint8_t cmd) { return s_spi ? xfer_spi(cmd) : xfer_gpio(cmd); }

static void load_cal(void)
{
    nvs_handle_t h;
    if (nvs_open("touch", NVS_READONLY, &h) != ESP_OK) return;
    size_t n = sizeof(s_cal);
    s_have_cal = nvs_get_blob(h, "cal", s_cal, &n) == ESP_OK && n == sizeof(s_cal);
    nvs_close(h);
}

static esp_err_t xpt_init(void)
{
    if (BOARD.touch == TOUCH_XPT2046_SPI) {
        esp_err_t err = board_spi_bus();
        if (err != ESP_OK) return err;
        const spi_device_interface_config_t dev = {
            .clock_speed_hz = 2 * 1000 * 1000,
            .mode = 0,
            .spics_io_num = BOARD.t_cs,
            .queue_size = 1,
        };
        if ((err = spi_bus_add_device(SPI2_HOST, &dev, &s_spi)) != ESP_OK) return err;
    } else {
        gpio_config_t out = {
            .pin_bit_mask = (1ULL << BOARD.t_sclk) | (1ULL << BOARD.t_mosi) | (1ULL << BOARD.t_cs),
            .mode = GPIO_MODE_OUTPUT,
        };
        gpio_config(&out);
        gpio_config_t in = { .pin_bit_mask = 1ULL << BOARD.t_miso, .mode = GPIO_MODE_INPUT };
        gpio_config(&in);
        gpio_set_level(BOARD.t_cs, 1);
        gpio_set_level(BOARD.t_sclk, 0);
    }
    if (BOARD.t_irq >= 0) {
        // Input-only pins (34-39) have no internal pulls; the boards pull the pen interrupt up.
        gpio_config_t irq = { .pin_bit_mask = 1ULL << BOARD.t_irq, .mode = GPIO_MODE_INPUT };
        gpio_config(&irq);
    }
    load_cal();
    ESP_LOGI(TAG, "XPT2046 (%s) ready, %s", s_spi ? "shared SPI bus" : "own pins",
             s_have_cal ? "calibrated" : "not calibrated yet");
    return ESP_OK;
}

static bool xpt_read_raw(int *rx, int *ry)
{
    if (BOARD.t_irq >= 0 && gpio_get_level(BOARD.t_irq)) return false;
    if (!s_spi) gpio_set_level(BOARD.t_cs, 0);
    const int z = xfer(CMD_Z1) + 4095 - xfer(CMD_Z2);
    bool ok = z >= Z_MIN;
    if (ok) {
        // Several readings, keep the middle of them: the first after the
        // plates switch is often off, and a resistive panel is noisy anyway.
        int xs[5], ys[5];
        xfer(CMD_X);
        for (int i = 0; i < 5; i++) { xs[i] = xfer(CMD_X); ys[i] = xfer(CMD_Y); }
        for (int i = 1; i < 5; i++)
            for (int j = i; j > 0 && xs[j] < xs[j - 1]; j--) { int t = xs[j]; xs[j] = xs[j - 1]; xs[j - 1] = t; }
        for (int i = 1; i < 5; i++)
            for (int j = i; j > 0 && ys[j] < ys[j - 1]; j--) { int t = ys[j]; ys[j] = ys[j - 1]; ys[j - 1] = t; }
        *rx = (xs[1] + xs[2] + xs[3]) / 3;
        *ry = (ys[1] + ys[2] + ys[3]) / 3;
    }
    if (!s_spi) gpio_set_level(BOARD.t_cs, 1);   // PD = 00 in the last command left the interrupt armed
    return ok;
}

// ---------------------------------------------------------------- capacitive

// ---------------------------------------------------------------- I2C with a timeout
//
// IDF's I2C panel IO (esp_lcd_new_panel_io_i2c) waits forever on every
// transfer. On the 7" CrowPanel S3 about one read in thirty fails, and now
// and then the I2C driver never hears back about one: the UI task that
// polls touch then hung until the watchdog restarted the board. This IO
// does the same transfers with a timeout, so a lost read is just a failed
// read (counted, and the controller reset after ten, below).
#define IO_TIMEOUT_MS 50

typedef struct {
    esp_lcd_panel_io_t base;
    i2c_master_dev_handle_t dev;
    int cmd_bytes;
} timed_io_t;

static size_t put_cmd(const timed_io_t *t, int cmd, uint8_t *b)
{
    for (int i = 0; i < t->cmd_bytes; i++) b[i] = (uint8_t)(cmd >> (8 * (t->cmd_bytes - 1 - i)));
    return t->cmd_bytes;
}

static esp_err_t timed_rx(esp_lcd_panel_io_t *io, int cmd, void *param, size_t size)
{
    timed_io_t *t = __containerof(io, timed_io_t, base);
    uint8_t b[4];
    const size_t n = put_cmd(t, cmd, b);
    return i2c_master_transmit_receive(t->dev, b, n, param, size, IO_TIMEOUT_MS);
}

static esp_err_t timed_tx(esp_lcd_panel_io_t *io, int cmd, const void *param, size_t size)
{
    timed_io_t *t = __containerof(io, timed_io_t, base);
    uint8_t b[4 + 64];
    if (size > 64) return ESP_ERR_INVALID_SIZE;
    size_t n = cmd >= 0 ? put_cmd(t, cmd, b) : 0;
    if (size) memcpy(b + n, param, size);
    return i2c_master_transmit(t->dev, b, n + size, IO_TIMEOUT_MS);
}

static esp_err_t timed_del(esp_lcd_panel_io_t *io)
{
    timed_io_t *t = __containerof(io, timed_io_t, base);
    i2c_master_bus_rm_device(t->dev);
    free(t);
    return ESP_OK;
}

static esp_err_t timed_cbs(esp_lcd_panel_io_t *io, const esp_lcd_panel_io_callbacks_t *cbs, void *ctx) { return ESP_OK; }

// Touch configs only: no control phase, the register address big-endian.
static esp_err_t timed_io_new(i2c_master_bus_handle_t bus, const esp_lcd_panel_io_i2c_config_t *c,
                              esp_lcd_panel_io_handle_t *out)
{
    timed_io_t *t = calloc(1, sizeof *t);
    if (!t) return ESP_ERR_NO_MEM;
    const i2c_device_config_t dc = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = c->dev_addr,
                                     .scl_speed_hz = c->scl_speed_hz };
    esp_err_t err = i2c_master_bus_add_device(bus, &dc, &t->dev);
    if (err != ESP_OK) { free(t); return err; }
    t->cmd_bytes = c->lcd_cmd_bits / 8;
    t->base.rx_param = timed_rx;
    t->base.tx_param = timed_tx;
    t->base.del = timed_del;
    t->base.register_event_callbacks = timed_cbs;
    *out = &t->base;
    return ESP_OK;
}

static esp_lcd_touch_handle_t s_tp;
static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_io_i2c_config_t s_ioc;
static i2c_master_bus_handle_t s_bus;
static esp_lcd_touch_config_t s_tc;
static int s_fails;                 // reads in a row that the controller did not answer
static int64_t s_next_reset_us;
static board_touch_stats_t s_st;    // for /api/screen

// A GT911 can wedge (stop answering on I2C) until it is reset. The driver
// logs five lines per failed read, which at 115200 baud stalls the UI task
// that polls it, so those logs are off and touch.c reports instead.
#define FAILS_BEFORE_RESET 10
#define RESET_EVERY_US     (3 * 1000 * 1000)

static esp_err_t cap_new(void)
{
    return BOARD.touch == TOUCH_GT911 ? esp_lcd_touch_new_i2c_gt911(s_io, &s_tc, &s_tp)
                                      : esp_lcd_touch_new_i2c_ft5x06(s_io, &s_tc, &s_tp);
}

// Does the controller at addr answer a read (its product id, or the FT5x06's
// chip id) within 50 ms?
static bool cap_answers(uint16_t addr)
{
    if (i2c_master_probe(s_bus, addr, 50) != ESP_OK) return false;
    const i2c_device_config_t dc = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr,
                                     .scl_speed_hz = s_ioc.scl_speed_hz };
    i2c_master_dev_handle_t dev;
    if (i2c_master_bus_add_device(s_bus, &dc, &dev) != ESP_OK) return false;
    uint8_t reg[2] = { 0x81, 0x40 }, id[4];
    const bool gt = BOARD.touch == TOUCH_GT911;
    if (!gt) reg[0] = 0xA3;
    const esp_err_t err = i2c_master_transmit_receive(dev, reg, gt ? 2 : 1, id, gt ? 4 : 1, 50);
    i2c_master_bus_rm_device(dev);
    return err == ESP_OK;
}

// The 7" CrowPanel's older boards reset the GT911 through a PCA9557 IO
// expander at 0x18: its IO0 is the GT911's reset and IO1 its INT, so the
// sequence (from Elecrow's demo) holds INT low through the reset, which
// picks address 0x5D. V3.0 boards have no expander and use GPIO 38 (t_rst).
// True if the expander answered and the reset was done through it.
#define PCA9557_ADDR 0x18
static bool pca9557_touch_reset(void)
{
    if (!BOARD.t_pca9557 || !s_bus || i2c_master_probe(s_bus, PCA9557_ADDR, 50) != ESP_OK) return false;
    const i2c_device_config_t dc = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = PCA9557_ADDR,
                                     .scl_speed_hz = 100 * 1000 };
    i2c_master_dev_handle_t dev;
    if (i2c_master_bus_add_device(s_bus, &dc, &dev) != ESP_OK) return false;
    // Registers: 1 output port, 3 configuration (1 = input).
    const uint8_t out_low[] = { 0x01, 0x00 }, all_out[] = { 0x03, 0x00 },
                  rst_high[] = { 0x01, 0x01 }, int_in[] = { 0x03, 0x02 };
    bool ok = i2c_master_transmit(dev, out_low, 2, 50) == ESP_OK &&
              i2c_master_transmit(dev, all_out, 2, 50) == ESP_OK;
    vTaskDelay(pdMS_TO_TICKS(20));
    ok = ok && i2c_master_transmit(dev, rst_high, 2, 50) == ESP_OK;
    vTaskDelay(pdMS_TO_TICKS(100));
    ok = ok && i2c_master_transmit(dev, int_in, 2, 50) == ESP_OK;
    i2c_master_bus_rm_device(dev);
    if (ok) ESP_LOGI(TAG, "touch reset through the PCA9557");
    return ok;
}

// Pulse the controller's reset line and set it up again.
static void cap_recover(void)
{
    const int64_t now = esp_timer_get_time();
    if (now < s_next_reset_us) return;
    s_next_reset_us = now + RESET_EVERY_US;
    ESP_LOGW(TAG, "touch controller stopped answering; resetting it");
    s_st.resets++;
    if (s_tp) { esp_lcd_touch_del(s_tp); s_tp = NULL; }
    if (!s_bus) return;
    // A read that timed out (flash writes stall everything for a moment, as
    // during an update) can leave the I2C driver in an error state: reset
    // the bus. And a GT911 may come back from its reset at its other address.
    i2c_master_bus_reset(s_bus);
    if (pca9557_touch_reset()) {
        if (s_ioc.dev_addr != ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS) {
            esp_lcd_panel_io_del(s_io);
            s_io = NULL;
            s_ioc.dev_addr = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS;
        }
    } else if (BOARD.t_rst >= 0 && BOARD.touch == TOUCH_GT911 && BOARD.t_int >= 0) {
        // The GT911's own reset sequence (its datasheet): INT held low
        // through the reset picks 0x5D, and held low for 50 ms after it lets
        // the chip finish starting. With INT left floating it came back at
        // either address, answering its address but no reads.
        gpio_set_direction(BOARD.t_int, GPIO_MODE_OUTPUT);
        gpio_set_level(BOARD.t_int, 0);
        gpio_set_level(BOARD.t_rst, 0);
        vTaskDelay(pdMS_TO_TICKS(20));
        gpio_set_level(BOARD.t_rst, 1);
        vTaskDelay(pdMS_TO_TICKS(60));
        gpio_set_direction(BOARD.t_int, GPIO_MODE_INPUT);
        vTaskDelay(pdMS_TO_TICKS(60));
        if (s_ioc.dev_addr != ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS) {
            esp_lcd_panel_io_del(s_io);
            s_io = NULL;
            s_ioc.dev_addr = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS;
        }
    } else if (BOARD.t_rst >= 0) {      // the reset pulse here, so the driver needn't (see below)
        gpio_set_level(BOARD.t_rst, 0);
        vTaskDelay(pdMS_TO_TICKS(10));
        gpio_set_level(BOARD.t_rst, 1);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (!s_io && timed_io_new(s_bus, &s_ioc, &s_io) != ESP_OK) { s_io = NULL; s_st.stage = 2; return; }
    if (BOARD.touch == TOUCH_GT911) {
        const uint16_t was = s_ioc.dev_addr;
        if (i2c_master_probe(s_bus, was, 50) != ESP_OK) {
            const uint16_t other = was == ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS
                ? ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP : ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS;
            if (i2c_master_probe(s_bus, other, 50) == ESP_OK) {
                esp_lcd_panel_io_del(s_io);
                s_ioc.dev_addr = other;
                if (timed_io_new(s_bus, &s_ioc, &s_io) != ESP_OK) { s_io = NULL; return; }
                ESP_LOGI(TAG, "touch controller now at 0x%02x", (unsigned)other);
            }
        }
    }
    // A GT911 still coming out of its wedge can hold the bus: the driver
    // gets the controller back only after it has answered a real read here.
    if (!cap_answers(s_ioc.dev_addr)) {
        s_st.stage = 3;
        ESP_LOGW(TAG, "touch controller still not answering; trying again in 3 s");
        return;
    }
    // Without its reset pin, the driver goes straight to reading the
    // controller that has just answered, rather than resetting it again.
    const esp_lcd_touch_config_t keep = s_tc;
    s_tc.rst_gpio_num = GPIO_NUM_NC;
    const esp_err_t err = cap_new();
    s_tc = keep;
    if (err == ESP_OK) { s_fails = 0; s_st.recovered++; ESP_LOGI(TAG, "touch controller back"); }
    else { s_tp = NULL; s_st.stage = 4; s_st.err = err; ESP_LOGW(TAG, "touch reset failed (%s); trying again in 3 s", esp_err_to_name(err)); }
}

static esp_err_t cap_init(void)
{
    const i2c_master_bus_config_t bc = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = BOARD.t_sda,
        .scl_io_num = BOARD.t_scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&bc, &s_bus);
    if (err != ESP_OK) { s_bus = NULL; s_st.stage = 1; s_st.err = err; return err; }
    i2c_master_bus_handle_t bus = s_bus;
    // Boards whose GT911 is reset through an expander: reset it now, so the
    // address asked below is the one it will keep. Then the driver must not
    // pulse t_rst itself (on those boards that pin is not its reset).
    const bool pca = pca9557_touch_reset();
    if (!pca && BOARD.t_pca9557 && BOARD.t_rst >= 0) {
        // V3.0: the reset on a GPIO, INT not wired. Reset it here too, so
        // the address is settled before it is asked.
        const gpio_config_t g = { .pin_bit_mask = 1ULL << BOARD.t_rst, .mode = GPIO_MODE_OUTPUT };
        gpio_config(&g);
        gpio_set_level(BOARD.t_rst, 0);
        vTaskDelay(pdMS_TO_TICKS(10));
        gpio_set_level(BOARD.t_rst, 1);
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    esp_lcd_panel_io_i2c_config_t ioc;
    if (BOARD.touch == TOUCH_GT911) {
        ioc = (esp_lcd_panel_io_i2c_config_t)ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG();
        // The GT911 answers at 0x5D or 0x14, depending on its INT pin at
        // reset - and on some boards INT is not wired as documented. Ask.
        if (i2c_master_probe(bus, ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS, 50) != ESP_OK &&
            i2c_master_probe(bus, ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP, 50) == ESP_OK)
            ioc.dev_addr = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP;
    } else {
        ioc = (esp_lcd_panel_io_i2c_config_t)ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG();
    }
    // 400 kHz. (100 kHz was tried against the 9"'s amplifier noise: the
    // GT911 then kept failing reads even in silence. The cure is the
    // amplifier cap, BOARD.a_max.) The 7" S3 is the other way round: at
    // 400 kHz its GT911 read back 0xF0 for every register and one read in
    // fifteen failed; at 100 kHz, none.
    ioc.scl_speed_hz = BOARD.t_i2c_khz ? BOARD.t_i2c_khz * 1000 : 400 * 1000;
    s_ioc = ioc;
    if ((err = timed_io_new(bus, &ioc, &s_io)) != ESP_OK) {
        s_io = NULL; s_st.stage = 2; s_st.err = err;
        return err;
    }
    esp_log_level_set("i2c.master", ESP_LOG_NONE);
    esp_log_level_set("lcd_panel.io.i2c", ESP_LOG_NONE);
    esp_log_level_set("GT911", ESP_LOG_NONE);
    esp_log_level_set("FT5x06", ESP_LOG_NONE);

    s_tc = (esp_lcd_touch_config_t){
        .x_max = BOARD.t_x_max,
        .y_max = BOARD.t_y_max,
        // Reset already done above on the boards that need it done first.
        .rst_gpio_num = BOARD.t_pca9557 ? GPIO_NUM_NC : BOARD.t_rst,
        .int_gpio_num = BOARD.t_int,
        .flags = { .swap_xy = BOARD.t_swap_xy, .mirror_x = BOARD.t_mirror_x, .mirror_y = BOARD.t_mirror_y },
    };
    // The GT911 on the 9" CrowPanel sometimes misses its first read after
    // the reset pulse (a NACK): give it a moment and try again.
    for (int attempt = 0; attempt < 3; attempt++) {
        if ((err = cap_new()) == ESP_OK) break;
        s_tp = NULL;
        ESP_LOGW(TAG, "touch controller did not answer (%s); trying again", esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (err != ESP_OK) { s_st.stage = 4; s_st.err = err; }
    if (err == ESP_OK) ESP_LOGI(TAG, "%s ready at 0x%02x", BOARD.touch == TOUCH_GT911 ? "GT911" : "FT6336",
                                (unsigned)ioc.dev_addr);
    return err;
}

static bool cap_read(int *x, int *y)
{
    s_st.polls++;
    if (!s_io) {                        // setting up at start failed: keep trying
        s_st.failed++;
        if (++s_fails >= FAILS_BEFORE_RESET) cap_recover();
        return false;
    }
    if (!s_tp || esp_lcd_touch_read_data(s_tp) != ESP_OK) {
        s_st.failed++;
        if (++s_fails >= FAILS_BEFORE_RESET) cap_recover();
        return false;
    }
    s_fails = 0;
    s_st.reads++;
    esp_lcd_touch_point_data_t pt[1];
    uint8_t n = 0;
    if (esp_lcd_touch_get_data(s_tp, pt, &n, 1) != ESP_OK || !n) { s_st.down_since_us = 0; return false; }
    *x = pt[0].x;
    *y = pt[0].y;
    if (!s_st.down_since_us) { s_st.down_since_us = esp_timer_get_time(); s_st.presses++; }
    s_st.x = *x;
    s_st.y = *y;
    return true;
}

// ---------------------------------------------------------------- the interface

bool board_touch_resistive(void) { return BOARD.touch == TOUCH_XPT2046_GPIO || BOARD.touch == TOUCH_XPT2046_SPI; }

esp_err_t board_touch_init(void)
{
    const esp_err_t err = board_touch_resistive() ? xpt_init() : cap_init();
    if (err != ESP_OK) ESP_LOGE(TAG, "touch did not start: %s", esp_err_to_name(err));
    return err;
}

board_touch_stats_t board_touch_stats(void)
{
    board_touch_stats_t st = s_st;
    st.ok = board_touch_resistive() || s_tp != NULL;
    st.addr = s_ioc.dev_addr;
    return st;
}

bool board_touch_calibrated(void) { return !board_touch_resistive() || s_have_cal; }

bool board_touch_read_raw(int *rx, int *ry) { return board_touch_resistive() && xpt_read_raw(rx, ry); }

bool board_touch_read(int *x, int *y)
{
    if (!board_touch_resistive()) return cap_read(x, y);
    int rx, ry;
    if (!s_have_cal || !xpt_read_raw(&rx, &ry)) return false;
    *x = (int)(s_cal[0] * rx + s_cal[1] * ry + s_cal[2]);
    *y = (int)(s_cal[3] * rx + s_cal[4] * ry + s_cal[5]);
    return true;
}

// Three taps fix an affine map, which also absorbs however the panel happens
// to be rotated or mirrored relative to the display.
bool board_touch_set_calibration(const int sx[3], const int sy[3], const int rx[3], const int ry[3])
{
    const float det = (float)rx[0] * (ry[1] - ry[2]) - (float)ry[0] * (rx[1] - rx[2])
                    + ((float)rx[1] * ry[2] - (float)rx[2] * ry[1]);
    if (det > -1000.0f && det < 1000.0f) return false;        // taps too close or in a line
    float c[6];
    for (int k = 0; k < 2; k++) {
        const int *s = k ? sy : sx;
        c[k * 3 + 0] = ((float)s[0] * (ry[1] - ry[2]) - (float)ry[0] * (s[1] - s[2]) + ((float)s[1] * ry[2] - (float)s[2] * ry[1])) / det;
        c[k * 3 + 1] = ((float)rx[0] * (s[1] - s[2]) - (float)s[0] * (rx[1] - rx[2]) + ((float)rx[1] * s[2] - (float)rx[2] * s[1])) / det;
        c[k * 3 + 2] = ((float)rx[0] * ((float)ry[1] * s[2] - (float)ry[2] * s[1])
                      - (float)ry[0] * ((float)rx[1] * s[2] - (float)rx[2] * s[1])
                      + (float)s[0] * ((float)rx[1] * ry[2] - (float)rx[2] * ry[1])) / det;
    }
    memcpy(s_cal, c, sizeof(s_cal));
    s_have_cal = true;
    nvs_handle_t h;
    if (nvs_open("touch", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "cal", s_cal, sizeof(s_cal));
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "calibrated: x = %.4f rx + %.4f ry + %.1f, y = %.4f rx + %.4f ry + %.1f",
             c[0], c[1], c[2], c[3], c[4], c[5]);
    return true;
}
