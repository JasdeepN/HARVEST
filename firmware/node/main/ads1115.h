/* Two ADS1115 16-bit ADCs (addresses 0x48 and 0x49) for up to 8 probes. */
#pragma once
#include "driver/i2c_master.h"
#include "esp_err.h"

esp_err_t ads1115_init(int sda, int scl, int nprobes);
/* One single-shot reading of probe 0-7 against ground, or -1 on an I2C error. */
int ads1115_read(int probe);
void ads1115_deinit(void);
