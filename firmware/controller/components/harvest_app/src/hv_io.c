#include "hv_io.h"

#include <string.h>

void hv_deb_feed(hv_deb_t *d, bool raw)
{
    if (raw == d->last) {
        if (d->same < HV_DEBOUNCE) d->same++;
    } else {
        d->last = raw;
        d->same = 1;
    }
    if (d->same >= HV_DEBOUNCE) {
        d->stable = raw;
        d->known = true;
    }
}

hv_tri_t hv_deb_tri(const hv_deb_t *d)
{
    return !d->known ? HV_UNKNOWN : d->stable ? HV_YES : HV_NO;
}

void hv_out_bytes(const bool out[HV_OUTPUTS_MAX], uint8_t bytes[4])
{
    memset(bytes, 0, 4);
    for (int n = 0; n < HV_OUTPUTS_MAX; n++) {
        if (out[n]) {
            int exp = n / 16, port = (n % 16) / 8;
            bytes[exp * 2 + port] |= (uint8_t)(1u << (n % 8));
        }
    }
}

hv_outbus_act_t hv_outbus_after(hv_outbus_t *b, bool wrote, bool read_back_matches, bool any_on)
{
    if (wrote && read_back_matches) {
        b->fails = 0;
        return HV_OUTBUS_OK;
    }
    if (b->fails < UINT8_MAX) b->fails++;
    if (b->fails >= (any_on ? 2 : 5)) {
        b->in_reset = true;
        return HV_OUTBUS_RESET;
    }
    return HV_OUTBUS_RETRY;
}

void hv_outbus_release(hv_outbus_t *b)
{
    b->in_reset = false;
    b->fails = 0;
}

uint8_t hv_sensirion_crc(const uint8_t *p, int n)
{
    uint8_t crc = 0xff;
    for (int i = 0; i < n; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x31) : (uint8_t)(crc << 1);
        }
    }
    return crc;
}

bool hv_sensirion_words(const uint8_t *buf, int nwords, uint16_t *out)
{
    for (int i = 0; i < nwords; i++) {
        const uint8_t *w = buf + 3 * i;
        if (hv_sensirion_crc(w, 2) != w[2]) return false;
        out[i] = (uint16_t)((w[0] << 8) | w[1]);
    }
    return true;
}

static float clamp_pct(float v) { return v < 0 ? 0 : v > 100 ? 100 : v; }

float hv_sht4x_temp_c(uint16_t raw) { return -45.0f + 175.0f * (float)raw / 65535.0f; }
float hv_sht4x_rh_pct(uint16_t raw) { return clamp_pct(-6.0f + 125.0f * (float)raw / 65535.0f); }
float hv_scd4x_temp_c(uint16_t raw) { return -45.0f + 175.0f * (float)raw / 65535.0f; }
float hv_scd4x_rh_pct(uint16_t raw) { return clamp_pct(100.0f * (float)raw / 65535.0f); }

void hv_clock(int64_t utc_s, int32_t utc_offset_s, int32_t stored_day, int32_t *day, int8_t *hour)
{
    if (utc_s < HV_CLOCK_VALID_AFTER) {
        *day = stored_day;
        *hour = -1;
        return;
    }
    int64_t local = utc_s + utc_offset_s;
    int64_t d = local / 86400;
    if (local % 86400 < 0) d--;   /* floor, not truncate */
    *day = (int32_t)d;
    *hour = (int8_t)((local - d * 86400) / 3600);
}

int32_t hv_days_from_civil(int32_t y, int32_t m, int32_t d)
{
    y -= m <= 2;
    int32_t era = (y >= 0 ? y : y - 399) / 400;
    int32_t yoe = y - era * 400;
    int32_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int32_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}
