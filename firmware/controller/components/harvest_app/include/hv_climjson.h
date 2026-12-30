/* The board's climate report, published on harvest/<board>/climate every
 * 5 s and whenever a device changes (contract/schemas/harvest.climate). */
#pragma once

#include <stddef.h>

#include "hv_climate.h"
#include "hv_plugs.h"
#include "hv_wiring.h"

/* co2_ppm[area]: NAN where the area has no CO2 sensor. Returns the length,
 * or -1 if buf is too small. */
int hv_climate_json(const hv_climate_t *c, const hv_wiring_t *w, const hv_plug_rt_t *plugs, const hv_clim_snap_t *s,
                    const float *co2_ppm, char *buf, size_t len);
