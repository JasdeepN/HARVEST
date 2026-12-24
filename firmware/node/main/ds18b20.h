/* One DS18B20 on its own 1-Wire pin, read in two halves so the conversion
 * runs while the probes warm up and are sampled. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Start a 10-bit conversion (about 190 ms). False if no sensor answered. */
bool ds18b20_start(int gpio);
/* Temperature x10, or INT16_MIN if the read failed or the sensor is missing. */
int16_t ds18b20_read_c10(int gpio);
