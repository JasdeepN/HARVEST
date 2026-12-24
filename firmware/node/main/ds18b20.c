/* Bit-banged 1-Wire for a single DS18B20 (Skip ROM), so the node needs no
 * extra component. Timings from the DS18B20 datasheet, standard speed. */
#include "ds18b20.h"

#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

static void low(int g) { gpio_set_level(g, 0); }
static void release(int g) { gpio_set_level(g, 1); }   /* open drain: the pull-up takes it high */

static bool reset(int g)
{
    gpio_reset_pin(g);
    gpio_set_direction(g, GPIO_MODE_INPUT_OUTPUT_OD);
    release(g);
    low(g);
    esp_rom_delay_us(480);
    taskENTER_CRITICAL(&s_mux);
    release(g);
    esp_rom_delay_us(70);
    bool present = gpio_get_level(g) == 0;
    taskEXIT_CRITICAL(&s_mux);
    esp_rom_delay_us(410);
    return present;
}

static void write_bit(int g, int bit)
{
    taskENTER_CRITICAL(&s_mux);
    low(g);
    esp_rom_delay_us(bit ? 6 : 60);
    release(g);
    taskEXIT_CRITICAL(&s_mux);
    esp_rom_delay_us(bit ? 64 : 10);
}

static int read_bit(int g)
{
    taskENTER_CRITICAL(&s_mux);
    low(g);
    esp_rom_delay_us(6);
    release(g);
    esp_rom_delay_us(9);
    int b = gpio_get_level(g);
    taskEXIT_CRITICAL(&s_mux);
    esp_rom_delay_us(55);
    return b;
}

static void write_byte(int g, uint8_t v)
{
    for (int i = 0; i < 8; i++) {
        write_bit(g, (v >> i) & 1);
    }
}

static uint8_t read_byte(int g)
{
    uint8_t v = 0;
    for (int i = 0; i < 8; i++) {
        v |= (uint8_t)(read_bit(g) << i);
    }
    return v;
}

static uint8_t crc8(const uint8_t *d, int n)
{
    uint8_t crc = 0;
    for (int i = 0; i < n; i++) {
        uint8_t b = d[i];
        for (int j = 0; j < 8; j++) {
            uint8_t mix = (crc ^ b) & 1;
            crc >>= 1;
            if (mix) crc ^= 0x8c;
            b >>= 1;
        }
    }
    return crc;
}

bool ds18b20_start(int g)
{
    if (!reset(g)) {
        return false;
    }
    write_byte(g, 0xcc);                    /* skip ROM */
    write_byte(g, 0x4e);                    /* write scratchpad: TH, TL, config */
    write_byte(g, 0x7f);
    write_byte(g, 0x80);
    write_byte(g, 0x3f);                    /* 10-bit: 187.5 ms */
    if (!reset(g)) {
        return false;
    }
    write_byte(g, 0xcc);
    write_byte(g, 0x44);                    /* convert T */
    return true;
}

int16_t ds18b20_read_c10(int g)
{
    if (!reset(g)) {
        return INT16_MIN;
    }
    write_byte(g, 0xcc);
    write_byte(g, 0xbe);                    /* read scratchpad */
    uint8_t s[9];
    for (int i = 0; i < 9; i++) {
        s[i] = read_byte(g);
    }
    if (crc8(s, 8) != s[8]) {
        return INT16_MIN;
    }
    int16_t raw = (int16_t)((s[1] << 8) | s[0]);
    if (raw == 0x0550) {
        return INT16_MIN;                   /* 85.0 C: the power-on value, no conversion happened */
    }
    return (int16_t)((raw * 10) / 16);
}
