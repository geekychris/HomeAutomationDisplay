// The speaker: an I2S amplifier, on boards that have one (BOARD.audio).
// Samples go out in stereo (the same on both sides), so it works whichever
// slot the amplifier listens to. The amplifier is switched on only while
// something plays, so it does not hiss in between.
#include "board_def.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_log.h"

static const char *TAG = "audio";
static i2s_chan_handle_t s_tx;
static int s_rate;

bool board_has_audio(void) { return BOARD.audio; }

static esp_err_t init(int rate)
{
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    cc.auto_clear = true;               // silence, not the last buffer again, when we fall behind
    cc.dma_desc_num = 8;                // ~120 ms at 32 kHz (the default is ~45 ms)
    cc.dma_frame_num = 480;
    esp_err_t err = i2s_new_channel(&cc, &s_tx, NULL);
    if (err != ESP_OK) return err;
    const i2s_std_config_t sc = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(rate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = { .mclk = I2S_GPIO_UNUSED, .bclk = BOARD.a_bclk, .ws = BOARD.a_ws,
                      .dout = BOARD.a_dout, .din = I2S_GPIO_UNUSED },
    };
    if ((err = i2s_channel_init_std_mode(s_tx, &sc)) != ESP_OK) return err;
    if (BOARD.a_en >= 0) {
        const gpio_config_t g = { .pin_bit_mask = 1ULL << BOARD.a_en, .mode = GPIO_MODE_OUTPUT };
        gpio_config(&g);
        gpio_set_level(BOARD.a_en, BOARD.a_en_low);     // off
    }
    s_rate = rate;
    ESP_LOGI(TAG, "speaker ready (I2S on %d/%d/%d)", BOARD.a_bclk, BOARD.a_ws, BOARD.a_dout);
    return ESP_OK;
}

esp_err_t board_audio_begin(int rate)
{
    if (!BOARD.audio) return ESP_ERR_NOT_SUPPORTED;
    if (rate < 8000 || rate > 48000) return ESP_ERR_INVALID_ARG;
    esp_err_t err = ESP_OK;
    if (!s_tx) err = init(rate);
    else if (rate != s_rate) {
        const i2s_std_clk_config_t clk = I2S_STD_CLK_DEFAULT_CONFIG(rate);
        err = i2s_channel_reconfig_std_clock(s_tx, &clk);
        if (err == ESP_OK) s_rate = rate;
    }
    if (err != ESP_OK) { ESP_LOGW(TAG, "cannot start: %s", esp_err_to_name(err)); return err; }
    if ((err = i2s_channel_enable(s_tx)) != ESP_OK) return err;
    if (BOARD.a_en >= 0) { gpio_set_level(BOARD.a_en, !BOARD.a_en_low); vTaskDelay(pdMS_TO_TICKS(5)); }
    return ESP_OK;
}

esp_err_t board_audio_write(const int16_t *mono, size_t n, int vol)
{
    if (!s_tx) return ESP_ERR_INVALID_STATE;
    // Loudness follows the square of the setting, which sounds more even;
    // 100 is the board's loudest safe output (a_max).
    const int32_t top = BOARD.a_max ? BOARD.a_max * 100 : 10000;
    const int32_t gain = vol <= 0 ? 0 : (vol >= 100 ? 10000 : vol * vol) * top / 10000;
    int16_t out[256 * 2];
    while (n) {
        const size_t k = n > 256 ? 256 : n;
        for (size_t i = 0; i < k; i++) {
            const int16_t v = (int16_t)((int32_t)mono[i] * gain / 10000);
            out[2 * i] = out[2 * i + 1] = v;
        }
        size_t done;
        const esp_err_t err = i2s_channel_write(s_tx, out, k * 4, &done, pdMS_TO_TICKS(1000));
        if (err != ESP_OK) return err;
        mono += k;
        n -= k;
    }
    return ESP_OK;
}

void board_audio_end(void)
{
    if (!s_tx) return;
    // A little silence pushes the last samples through the DMA buffers.
    static const int16_t zero[256];
    for (int i = 0; i < 4; i++) board_audio_write(zero, 256, 0);
    if (BOARD.a_en >= 0) gpio_set_level(BOARD.a_en, BOARD.a_en_low);
    i2s_channel_disable(s_tx);
}
