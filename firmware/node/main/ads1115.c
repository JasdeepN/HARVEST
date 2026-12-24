#include "ads1115.h"

#include "esp_rom_sys.h"

#define REG_CONV 0x00
#define REG_CFG  0x01
/* Single shot, AINx vs GND, +-4.096 V, 860 samples/s, comparator off. */
#define CFG(ch) (0x8000 | ((4 + (ch)) << 12) | (1 << 9) | (1 << 8) | (7 << 5) | 0x3)

static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev[2];

esp_err_t ads1115_init(int sda, int scl, int nprobes)
{
    i2c_master_bus_config_t bus = {
        .i2c_port = -1,
        .sda_io_num = sda,
        .scl_io_num = scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = false,   /* 4.7k pull-ups on the board */
    };
    esp_err_t err = i2c_new_master_bus(&bus, &s_bus);
    for (int i = 0; err == ESP_OK && i < (nprobes + 3) / 4; i++) {
        i2c_device_config_t dev = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = (uint16_t)(0x48 + i),
            .scl_speed_hz = 400000,
        };
        err = i2c_master_bus_add_device(s_bus, &dev, &s_dev[i]);
    }
    return err;
}

int ads1115_read(int probe)
{
    i2c_master_dev_handle_t dev = s_dev[probe / 4];
    if (!dev) {
        return -1;
    }
    uint16_t cfg = CFG(probe % 4);
    uint8_t w[3] = {REG_CFG, (uint8_t)(cfg >> 8), (uint8_t)cfg};
    if (i2c_master_transmit(dev, w, sizeof w, 20) != ESP_OK) {
        return -1;
    }
    /* 860 samples/s: a conversion takes about 1.2 ms. Poll the ready bit. */
    uint8_t reg = REG_CFG, r[2];
    for (int t = 0; t < 10; t++) {
        esp_rom_delay_us(300);
        if (i2c_master_transmit_receive(dev, &reg, 1, r, 2, 20) != ESP_OK) {
            return -1;
        }
        if (r[0] & 0x80) {
            reg = REG_CONV;
            if (i2c_master_transmit_receive(dev, &reg, 1, r, 2, 20) != ESP_OK) {
                return -1;
            }
            int16_t v = (int16_t)((r[0] << 8) | r[1]);
            return v < 0 ? 0 : v;   /* single-ended: below ground is noise around 0 */
        }
    }
    return -1;
}

void ads1115_deinit(void)
{
    for (int i = 0; i < 2; i++) {
        if (s_dev[i]) {
            i2c_master_bus_rm_device(s_dev[i]);
            s_dev[i] = NULL;
        }
    }
    if (s_bus) {
        i2c_del_master_bus(s_bus);
        s_bus = NULL;
    }
}
