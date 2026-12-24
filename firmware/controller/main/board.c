/* The board's own hardware: two MCP23017 expanders for the pump and valve
 * MOSFETs, the floats, the leak sensor, the stop button and the LED. */
#include <string.h>

#include "app.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "hv_io.h"

static const char *TAG = "board";

#define MCP_IODIRA 0x00
#define MCP_OLATA  0x14

static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_exp[2];
static bool s_exp_fitted[2];

static const int FLOAT_GPIO[4] = {CONFIG_HARVEST_FLOAT1_GPIO, CONFIG_HARVEST_FLOAT2_GPIO, CONFIG_HARVEST_FLOAT3_GPIO,
                                  CONFIG_HARVEST_FLOAT4_GPIO};
static hv_deb_t s_float[4], s_leak, s_stop;

i2c_master_bus_handle_t board_i2c(void) { return s_bus; }

static bool exp_write(int i, uint8_t reg, uint8_t a, uint8_t b)
{
    uint8_t w[3] = {reg, a, b};   /* IOCON.BANK = 0: A then B */
    return s_exp[i] && i2c_master_transmit(s_exp[i], w, sizeof w, 20) == ESP_OK;
}

static bool exp_read(int i, uint8_t reg, uint8_t *a, uint8_t *b)
{
    uint8_t r[2];
    if (!s_exp[i] || i2c_master_transmit_receive(s_exp[i], &reg, 1, r, 2, 20) != ESP_OK) return false;
    *a = r[0];
    *b = r[1];
    return true;
}

/* Outputs latched low first, then made outputs, so no pin is ever driven high
 * by the set-up itself. */
static bool exp_setup(int i)
{
    return exp_write(i, MCP_OLATA, 0, 0) && exp_write(i, MCP_IODIRA, 0, 0);
}

void board_expanders_reset(bool hold)
{
    gpio_set_level(CONFIG_HARVEST_EXP_RESET_GPIO, hold ? 0 : 1);
    if (!hold) {
        esp_rom_delay_us(10);
        for (int i = 0; i < 2; i++) {
            if (s_exp_fitted[i] && !exp_setup(i)) ESP_LOGE(TAG, "expander %d didn't answer after reset", i);
        }
    }
}

static void input_pin(int gpio)
{
    if (gpio < 0) return;
    gpio_config_t c = {.pin_bit_mask = 1ULL << gpio, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
    gpio_config(&c);
}

bool board_init(void)
{
    /* Expanders held in reset until set up: every MOSFET gate sits on its
     * pull-down, so every pump and valve is off through boot. */
    gpio_config_t rst = {.pin_bit_mask = 1ULL << CONFIG_HARVEST_EXP_RESET_GPIO, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&rst);
    gpio_set_level(CONFIG_HARVEST_EXP_RESET_GPIO, 0);
    if (CONFIG_HARVEST_LED_GPIO >= 0) {
        gpio_config_t led = {.pin_bit_mask = 1ULL << CONFIG_HARVEST_LED_GPIO, .mode = GPIO_MODE_OUTPUT};
        gpio_config(&led);
    }
    for (int r = 0; r < 4; r++) input_pin(FLOAT_GPIO[r]);
    input_pin(CONFIG_HARVEST_LEAK_GPIO);
    input_pin(CONFIG_HARVEST_STOP_GPIO);

    i2c_master_bus_config_t bus = {
        .i2c_port = -1,
        .sda_io_num = CONFIG_HARVEST_I2C_SDA,
        .scl_io_num = CONFIG_HARVEST_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
    };
    if (i2c_new_master_bus(&bus, &s_bus) != ESP_OK) return false;
    gpio_set_level(CONFIG_HARVEST_EXP_RESET_GPIO, 1);
    esp_rom_delay_us(10);
    for (int i = 0; i < 2; i++) {
        if (i2c_master_probe(s_bus, 0x20 + i, 20) != ESP_OK) continue;
        i2c_device_config_t dev = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = 0x20 + i,
                                   .scl_speed_hz = 400000};
        s_exp_fitted[i] = i2c_master_bus_add_device(s_bus, &dev, &s_exp[i]) == ESP_OK && exp_setup(i);
    }
    if (!s_exp_fitted[0]) ESP_LOGE(TAG, "no MCP23017 at 0x20: no output can turn on");
    return s_exp_fitted[0];
}

bool board_outputs_write(const bool out[HV_OUTPUTS_MAX], bool *read_back_ok)
{
    uint8_t want[4];
    hv_out_bytes(out, want);
    bool wrote = true;
    *read_back_ok = true;
    for (int i = 0; i < 2; i++) {
        if (!s_exp_fitted[i]) {
            /* A channel on a missing expander can't turn on. */
            if (want[2 * i] || want[2 * i + 1]) wrote = *read_back_ok = false;
            continue;
        }
        uint8_t a, b;
        wrote = exp_write(i, MCP_OLATA, want[2 * i], want[2 * i + 1]) && wrote;
        if (!exp_read(i, MCP_OLATA, &a, &b) || a != want[2 * i] || b != want[2 * i + 1]) *read_back_ok = false;
    }
    return wrote;
}

void board_inputs_poll(void)
{
    for (int r = 0; r < 4; r++) {
        /* Closed (pulled to ground) means water is above the float. Open, or
         * a broken wire, reads as low. */
        if (FLOAT_GPIO[r] >= 0) hv_deb_feed(&s_float[r], gpio_get_level(FLOAT_GPIO[r]) == 1);
    }
    if (CONFIG_HARVEST_LEAK_GPIO >= 0) {
        int lvl = gpio_get_level(CONFIG_HARVEST_LEAK_GPIO);
        hv_deb_feed(&s_leak, CONFIG_HARVEST_LEAK_WET_LOW ? lvl == 0 : lvl == 1);
    }
    hv_deb_feed(&s_stop, gpio_get_level(CONFIG_HARVEST_STOP_GPIO) == 0);
}

hv_tri_t board_float(int r)
{
    /* No float fitted for a reservoir: unknown, so its zones don't water. */
    return r >= 0 && r < 4 && FLOAT_GPIO[r] >= 0 ? hv_deb_tri(&s_float[r]) : HV_UNKNOWN;
}

hv_tri_t board_leak(bool *fitted)
{
    *fitted = CONFIG_HARVEST_LEAK_GPIO >= 0;
    return *fitted ? hv_deb_tri(&s_leak) : HV_NO;
}

bool board_stop_pressed(void) { return hv_deb_tri(&s_stop) == HV_YES; }

void board_led(bool on)
{
    if (CONFIG_HARVEST_LED_GPIO >= 0) gpio_set_level(CONFIG_HARVEST_LED_GPIO, on);
}
