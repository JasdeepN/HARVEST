/* Air: SHT45 (temperature, humidity) and SCD41 (CO2) on the shared I2C bus,
 * and a second SHT45 at 0x45 (the -BD1B part) for a second grow area. */
#include <math.h>

#include "app.h"
#include "driver/i2c_master.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "hv_io.h"

i2c_master_bus_handle_t board_i2c(void);

static i2c_master_dev_handle_t s_sht, s_sht2, s_scd;
/* The SCD41 has a new reading every 5 s; between them the last one stands,
 * until it's 30 s old. */
static float s_co2 = NAN, s_scd_t = NAN, s_scd_rh = NAN;
static int64_t s_scd_at;

static i2c_master_dev_handle_t add(uint16_t addr)
{
    i2c_master_dev_handle_t d = NULL;
    if (i2c_master_probe(board_i2c(), addr, 20) != ESP_OK) return NULL;
    i2c_device_config_t c = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr, .scl_speed_hz = 100000};
    return i2c_master_bus_add_device(board_i2c(), &c, &d) == ESP_OK ? d : NULL;
}

static bool scd_cmd(uint16_t cmd)
{
    uint8_t w[2] = {(uint8_t)(cmd >> 8), (uint8_t)cmd};
    return s_scd && i2c_master_transmit(s_scd, w, 2, 50) == ESP_OK;
}

void air_init(void)
{
    if (!board_i2c()) return;
    s_sht = add(0x44);
    s_sht2 = add(0x45);
    s_scd = add(0x62);
    if (s_scd) {
        scd_cmd(0x3f86);              /* stop any measurement left running */
        vTaskDelay(pdMS_TO_TICKS(500));
        scd_cmd(0x21b1);              /* periodic measurement, one every 5 s */
    }
}

static void sht_read(i2c_master_dev_handle_t d, float *temp_c, float *rh_pct)
{
    uint8_t buf[6], cmd = 0xfd;       /* high precision */
    uint16_t v[2];
    if (d && i2c_master_transmit(d, &cmd, 1, 20) == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(10));
        if (i2c_master_receive(d, buf, 6, 20) == ESP_OK && hv_sensirion_words(buf, 2, v)) {
            *temp_c = hv_sht4x_temp_c(v[0]);
            *rh_pct = hv_sht4x_rh_pct(v[1]);
        }
    }
}

void air_read2(float *temp_c, float *rh_pct)
{
    *temp_c = *rh_pct = NAN;
    sht_read(s_sht2, temp_c, rh_pct);
}

void air_read(float *temp_c, float *rh_pct, float *co2_ppm)
{
    *temp_c = *rh_pct = *co2_ppm = NAN;
    uint8_t buf[9];
    uint16_t v[3];
    sht_read(s_sht, temp_c, rh_pct);
    if (s_scd && scd_cmd(0xe4b8)) {   /* data ready? */
        vTaskDelay(pdMS_TO_TICKS(2));
        if (i2c_master_receive(s_scd, buf, 3, 20) == ESP_OK && hv_sensirion_words(buf, 1, v) && (v[0] & 0x07ff) &&
            scd_cmd(0xec05)) {
            vTaskDelay(pdMS_TO_TICKS(2));
            if (i2c_master_receive(s_scd, buf, 9, 20) == ESP_OK && hv_sensirion_words(buf, 3, v)) {
                s_co2 = (float)v[0];
                s_scd_t = hv_scd4x_temp_c(v[1]);
                s_scd_rh = hv_scd4x_rh_pct(v[2]);
                s_scd_at = esp_timer_get_time();
            }
        }
    }
    if (s_scd_at && esp_timer_get_time() - s_scd_at < 30000000) {
        *co2_ppm = s_co2;
        if (isnan(*temp_c)) *temp_c = s_scd_t;   /* the SHT45 is the better one */
        if (isnan(*rh_pct)) *rh_pct = s_scd_rh;
    }
}
