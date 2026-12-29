/* Harvest battery sensor node: wake, measure, report, sleep.
 *
 * Every decision is in components/harvest_node (tested on the PC); this file
 * only connects it to the chip: the ADS1115s, the DS18B20, the battery
 * divider, flash, ESP-NOW to the controller and the gateway, and deep sleep.
 */
#include <stdio.h>
#include <string.h>

#include "ads1115.h"
#include "driver/gpio.h"
#include "ds18b20.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_now.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "hn_node.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "node";

RTC_DATA_ATTR static hn_rtc_t s_rtc;   /* survives deep sleep, not a battery change */

/* The receivers, in hn_node's peer order. Either may be left out (an all-zero
 * MAC in menuconfig); at least one must be set. */
static uint8_t s_peer_mac[HN_PEERS_MAX][6];
static int s_npeers;
static EventGroupHandle_t s_ev;
#define EV_SENT_OK  BIT0
#define EV_SENT_ERR BIT1

/* ---- hardware for hn_io_t ---- */

static void probes_power(void *ctx, bool on)
{
    (void)ctx;
#if CONFIG_HARVEST_PROBE_PWR_ACTIVE_LOW
    gpio_set_level(CONFIG_HARVEST_PROBE_PWR_GPIO, on ? 0 : 1);
#else
    gpio_set_level(CONFIG_HARVEST_PROBE_PWR_GPIO, on ? 1 : 0);
#endif
}

static void delay_ms(void *ctx, uint32_t ms)
{
    (void)ctx;
    vTaskDelay(pdMS_TO_TICKS(ms) ? pdMS_TO_TICKS(ms) : 1);
}

static int read_probe(void *ctx, int probe)
{
    (void)ctx;
    return ads1115_read(probe);
}

static bool s_have_temp;
static int64_t s_temp_started_us;

static int16_t read_temp(void *ctx)
{
    (void)ctx;
    if (!s_have_temp) {
        return HV_LINK_TEMP_UNKNOWN;
    }
    int64_t left_ms = 200 - (esp_timer_get_time() - s_temp_started_us) / 1000;   /* 10-bit: 187.5 ms */
    if (left_ms > 0) {
        vTaskDelay(pdMS_TO_TICKS(left_ms) + 1);
    }
    return ds18b20_read_c10(CONFIG_HARVEST_ONEWIRE_GPIO);
}

static int read_battery_mv(void *ctx)
{
    (void)ctx;
    adc_unit_t unit;
    adc_channel_t ch;
    if (adc_oneshot_io_to_channel(CONFIG_HARVEST_BATT_ADC_GPIO, &unit, &ch) != ESP_OK) {
        return -1;
    }
    adc_oneshot_unit_handle_t adc;
    adc_oneshot_unit_init_cfg_t ucfg = {.unit_id = unit};
    if (adc_oneshot_new_unit(&ucfg, &adc) != ESP_OK) {
        return -1;
    }
    adc_oneshot_chan_cfg_t ccfg = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    adc_cali_handle_t cali = NULL;
    adc_cali_curve_fitting_config_t kcfg = {.unit_id = unit, .chan = ch, .atten = ADC_ATTEN_DB_12,
                                            .bitwidth = ADC_BITWIDTH_DEFAULT};
    int mv = -1;
    if (adc_oneshot_config_channel(adc, ch, &ccfg) == ESP_OK &&
        adc_cali_create_scheme_curve_fitting(&kcfg, &cali) == ESP_OK) {
        int sum = 0, n = 0;
        for (int i = 0; i < 8; i++) {
            int raw, v;
            if (adc_oneshot_read(adc, ch, &raw) == ESP_OK && adc_cali_raw_to_voltage(cali, raw, &v) == ESP_OK) {
                sum += v;
                n++;
            }
        }
        if (n) {
            mv = sum / n * CONFIG_HARVEST_BATT_DIVIDER_X100 / 100;
        }
    }
    if (cali) {
        adc_cali_delete_scheme_curve_fitting(cali);
    }
    adc_oneshot_del_unit(adc);
    return mv;
}

static bool save_seq_block(void *ctx, uint32_t block)
{
    (void)ctx;
    nvs_handle_t h;
    if (nvs_open("harvest", NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    bool ok = nvs_set_u32(h, "seq_blk", block) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

static uint32_t load_seq_block(void)
{
    nvs_handle_t h;
    uint32_t block = 0;
    if (nvs_open("harvest", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u32(h, "seq_blk", &block);
        nvs_close(h);
    }
    return block;
}

/* ESP-IDF 5.4 callback signature (5.5 passes esp_now_send_info_t instead). */
static void on_sent(const uint8_t *mac, esp_now_send_status_t status)
{
    (void)mac;
    xEventGroupSetBits(s_ev, status == ESP_NOW_SEND_SUCCESS ? EV_SENT_OK : EV_SENT_ERR);
}

/* True when the peer's radio acknowledged the frame. The ack comes before
 * decryption, so a wrong key still looks delivered: the peer's status
 * showing this node as not heard is how that shows up. */
static bool send(void *ctx, int peer, uint8_t channel, const uint8_t *buf, size_t len)
{
    (void)ctx;
    if (peer < 0 || peer >= s_npeers) {
        return false;
    }
    if (esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE) != ESP_OK) {
        return false;
    }
    xEventGroupClearBits(s_ev, EV_SENT_OK | EV_SENT_ERR);
    if (esp_now_send(s_peer_mac[peer], buf, len) != ESP_OK) {
        return false;
    }
    EventBits_t b = xEventGroupWaitBits(s_ev, EV_SENT_OK | EV_SENT_ERR, pdTRUE, pdFALSE, pdMS_TO_TICKS(100));
    return (b & EV_SENT_OK) != 0;
}

static uint32_t awake_ms(void *ctx)
{
    (void)ctx;
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* ---- set-up ---- */

static bool parse_mac(const char *s, uint8_t mac[6])
{
    unsigned v[6];
    if (sscanf(s, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) {
        return false;
    }
    bool any = false;
    for (int i = 0; i < 6; i++) {
        mac[i] = (uint8_t)v[i];
        any = any || v[i];
    }
    return any;
}

static bool keys_set(void)
{
    return strlen(CONFIG_HARVEST_ESPNOW_PMK) == 16 && strlen(CONFIG_HARVEST_ESPNOW_LMK) == 16 &&
           strcmp(CONFIG_HARVEST_ESPNOW_PMK, "CHANGE_ME_PMK_16") != 0 &&
           strcmp(CONFIG_HARVEST_ESPNOW_LMK, "CHANGE_ME_LMK_16") != 0;
}

static esp_err_t radio_start(void)
{
    s_ev = xEventGroupCreate();
    ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), TAG, "event loop");
    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&wcfg), TAG, "wifi init");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "wifi storage");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "wifi mode");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "wifi start");
    ESP_RETURN_ON_ERROR(esp_now_init(), TAG, "espnow init");
    ESP_RETURN_ON_ERROR(esp_now_register_send_cb(on_sent), TAG, "send cb");
    ESP_RETURN_ON_ERROR(esp_now_set_pmk((const uint8_t *)CONFIG_HARVEST_ESPNOW_PMK), TAG, "pmk");
    /* The node's own key with each peer: the controller and the gateway each
     * pair this node with the same key. */
    for (int p = 0; p < s_npeers; p++) {
        esp_now_peer_info_t peer = {.channel = 0, .ifidx = WIFI_IF_STA, .encrypt = true};   /* 0: the current channel */
        memcpy(peer.peer_addr, s_peer_mac[p], 6);
        memcpy(peer.lmk, CONFIG_HARVEST_ESPNOW_LMK, ESP_NOW_KEY_LEN);
        ESP_RETURN_ON_ERROR(esp_now_add_peer(&peer), TAG, "peer");
    }
    return ESP_OK;
}

static void sleep_for(uint32_t s)
{
    esp_now_deinit();
    esp_wifi_stop();
    esp_sleep_enable_timer_wakeup((uint64_t)s * 1000000ULL);
    esp_deep_sleep_start();
}

void app_main(void)
{
    hn_cfg_t cfg = {
        .nprobes = CONFIG_HARVEST_PROBES,
        .samples = CONFIG_HARVEST_SAMPLES,
        .rail_lo = CONFIG_HARVEST_RAIL_LO,
        .rail_hi = CONFIG_HARVEST_RAIL_HI,
        .max_spread = CONFIG_HARVEST_MAX_SPREAD,
        .settle_ms = CONFIG_HARVEST_SETTLE_MS,
        .report_s = CONFIG_HARVEST_REPORT_S,
        .backoff_s = CONFIG_HARVEST_BACKOFF_S,
        .batt_low_mv = CONFIG_HARVEST_BATT_LOW_MV,
        .batt_critical_mv = CONFIG_HARVEST_BATT_CRITICAL_MV,
        .batt_recover_mv = CONFIG_HARVEST_BATT_RECOVER_MV,
        .critical_sleep_s = CONFIG_HARVEST_CRITICAL_SLEEP_S,
        .channel = CONFIG_HARVEST_CHANNEL,
        .tries = 3,
    };
    if (parse_mac(CONFIG_HARVEST_CONTROLLER_MAC, s_peer_mac[s_npeers])) {
        s_npeers++;
    }
    if (parse_mac(CONFIG_HARVEST_GATEWAY_MAC, s_peer_mac[s_npeers])) {
        s_npeers++;
    }
    cfg.npeers = (uint8_t)s_npeers;
    hn_cfg_sanitize(&cfg);

    /* Probe power off first thing, whatever state the pin woke in. A pull-up
     * (or pull-down) on the MOSFET gate keeps it off through deep sleep. */
    gpio_config_t pwr = {.pin_bit_mask = 1ULL << CONFIG_HARVEST_PROBE_PWR_GPIO, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&pwr);
    probes_power(NULL, false);

    if (!keys_set() || s_npeers == 0) {
        ESP_LOGE(TAG, "no controller or gateway MAC, or the ESP-NOW keys aren't set (idf.py menuconfig): not sending");
        sleep_for(3600);
    }

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        /* Erasing loses the sequence block: the controller will drop this
         * node's reports until its numbers pass the last one it took, so
         * say so loudly rather than quietly. */
        ESP_LOGE(TAG, "flash storage reset: the controller may drop reports for a while");
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (s_rtc.magic != HN_RTC_MAGIC) {
        hn_cold_boot(&cfg, &s_rtc, err == ESP_OK ? load_seq_block() : 0);
    }

    s_temp_started_us = esp_timer_get_time();
    s_have_temp = ds18b20_start(CONFIG_HARVEST_ONEWIRE_GPIO);   /* converts while the probes are read */
    if (ads1115_init(CONFIG_HARVEST_I2C_SDA, CONFIG_HARVEST_I2C_SCL, cfg.nprobes) != ESP_OK) {
        ESP_LOGW(TAG, "ADS1115 not answering: probes will report as failed");
    }
    if (radio_start() != ESP_OK) {
        ESP_LOGE(TAG, "radio didn't start");
        sleep_for(cfg.report_s);
    }

    hn_io_t io = {
        .ctx = NULL,
        .probes_power = probes_power,
        .delay_ms = delay_ms,
        .read_probe = read_probe,
        .read_temp_c10 = read_temp,
        .read_battery_mv = read_battery_mv,
        .save_seq_block = save_seq_block,
        .send = send,
        .awake_ms = awake_ms,
    };
    uint32_t s = hn_wake(&cfg, &s_rtc, &io);
    ads1115_deinit();
    sleep_for(s);
}
