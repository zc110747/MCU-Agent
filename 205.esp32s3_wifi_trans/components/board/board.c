#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "driver/rmt_tx.h"
#include "esp_log.h"
#include "esp_system.h"

#include "at_core.h"
#include "at_net.h"
#include "at_wifi.h"
#include "board.h"
#include "cfg_store.h"

static const char *TAG = "board";

#define LED_GPIO        48
#define BTN_GPIO        0

#define RMT_RES_HZ      10000000   /* 0.1 us per tick */
#define T0H_TICKS       3          /* 0.3 us */
#define T0L_TICKS       9          /* 0.9 us */
#define T1H_TICKS       9
#define T1L_TICKS       3

#define LED_TASK_STACK  3072
#define LED_TASK_PRIO   3
#define LED_TICK_MS     40

#define BTN_TASK_STACK  2560
#define BTN_TASK_PRIO   4
#define BTN_POLL_MS     50
#define BTN_HOLD_MS     3000

static rmt_channel_handle_t s_chan;
static rmt_encoder_handle_t s_enc;
static rmt_symbol_word_t s_syms[24];

/* --------------------------------------------------------------- WS2812 */

static void led_write(uint8_t r, uint8_t g, uint8_t b)
{
    const uint8_t grb[3] = { g, r, b };

    for (int i = 0; i < 24; i++) {
        bool bit = ((grb[i / 8] >> (7 - (i % 8))) & 0x01) != 0;
        s_syms[i].level0 = 1;
        s_syms[i].duration0 = bit ? T1H_TICKS : T0H_TICKS;
        s_syms[i].level1 = 0;
        s_syms[i].duration1 = bit ? T1L_TICKS : T0L_TICKS;
    }

    rmt_transmit_config_t tc = {
        .loop_count = 0,
        .flags = { .eot_level = 0 },
    };
    if (rmt_transmit(s_chan, s_enc, s_syms, sizeof(s_syms), &tc) == ESP_OK) {
        rmt_tx_wait_all_done(s_chan, pdMS_TO_TICKS(50));
    }
}

static void led_task(void *arg)
{
    (void)arg;
    uint32_t tick = 0;

    for (;;) {
        bool transparent = at_core_in_transparent();
        int links = at_net_active_links();
        wifi_at_state_t wstate = at_wifi_state();

        if (transparent) {
            led_write(48, 48, 48);
        } else if (links > 0) {
            led_write(0, 56, 56);
        } else if (wstate == WIFI_AT_STA_CONNECTED) {
            led_write(0, 56, 0);
        } else if (wstate == WIFI_AT_AP_ONLY) {
            led_write(((tick / 12) % 2) ? 56 : 0, 0, ((tick / 12) % 2) ? 56 : 0);
        } else if (wstate == WIFI_AT_STA_CONNECTING) {
            led_write(0, 0, ((tick / 3) % 2) ? 56 : 0);
        } else {
            led_write(((tick / 12) % 2) ? 56 : 0, 0, 0);
        }

        tick++;
        vTaskDelay(pdMS_TO_TICKS(LED_TICK_MS));
    }
}

/* ---------------------------------------------------------------- button */

static void btn_task(void *arg)
{
    (void)arg;
    uint32_t held_ms = 0;
    bool fired = false;

    for (;;) {
        bool down = gpio_get_level(BTN_GPIO) == 0;

        if (!down) {
            held_ms = 0;
            fired = false;
        } else if (held_ms < BTN_HOLD_MS) {
            held_ms += BTN_POLL_MS;
            if (held_ms >= BTN_HOLD_MS && !fired) {
                fired = true;
                ESP_LOGW(TAG, "BOOT held %d ms: factory reset", BTN_HOLD_MS);
                for (int i = 0; i < 6; i++) {
                    led_write((i % 2) ? 0 : 64, 0, 0);
                    vTaskDelay(pdMS_TO_TICKS(120));
                }
                cfg_factory_reset();
                vTaskDelay(pdMS_TO_TICKS(100));
                esp_restart();
            }
        }

        vTaskDelay(pdMS_TO_TICKS(BTN_POLL_MS));
    }
}

/* ------------------------------------------------------------------ init */

esp_err_t board_init(void)
{
    /* RMT at 10 MHz so one tick is exactly 0.1 us and the WS2812 timings above
     * read as the datasheet numbers. */
    rmt_tx_channel_config_t cc = {
        .gpio_num = LED_GPIO,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = RMT_RES_HZ,
        .mem_block_symbols = 48,
        .trans_queue_depth = 4,
    };
    esp_err_t err = rmt_new_tx_channel(&cc, &s_chan);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "rmt_new_tx_channel: %s", esp_err_to_name(err));
        return err;
    }
    /* The copy encoder takes no options -- it is an empty struct, so a
     * zero-initialiser must not name any element. */
    rmt_copy_encoder_config_t ec = {};
    err = rmt_new_copy_encoder(&ec, &s_enc);
    if (err != ESP_OK) {
        return err;
    }
    err = rmt_enable(s_chan);
    if (err != ESP_OK) {
        return err;
    }

    led_write(24, 24, 24);   /* boot flash: white */

    gpio_config_t bc = {
        .pin_bit_mask = 1ULL << BTN_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t berr = gpio_config(&bc);
    if (berr != ESP_OK) {
        ESP_LOGE(TAG, "button gpio: %s", esp_err_to_name(berr));
        return berr;
    }

    xTaskCreate(led_task, "board_led", LED_TASK_STACK, NULL, LED_TASK_PRIO, NULL);
    xTaskCreate(btn_task, "board_btn", BTN_TASK_STACK, NULL, BTN_TASK_PRIO, NULL);

    ESP_LOGI(TAG, "led on GPIO%d, BOOT key on GPIO%d (%d ms = factory reset)", LED_GPIO,
             BTN_GPIO, BTN_HOLD_MS);
    return ESP_OK;
}
