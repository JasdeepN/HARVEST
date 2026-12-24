#include "hv_link.h"

#include <string.h>

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, (uint16_t)v); put16(p + 2, (uint16_t)(v >> 16)); }
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t get32(const uint8_t *p) { return get16(p) | ((uint32_t)get16(p + 2) << 16); }

static bool ok_mask_fits(uint8_t mask, uint8_t nprobes)
{
    return nprobes >= 8 || (mask >> nprobes) == 0;
}

int hv_link_encode(const hv_link_report_t *r, uint8_t *buf, size_t len)
{
    if (r->nprobes < 1 || r->nprobes > HV_LINK_PROBES_MAX || (r->flags & ~HV_LINK_F_KNOWN) ||
        !ok_mask_fits(r->ok_mask, r->nprobes)) {
        return -1;
    }
    size_t n = HV_LINK_HDR_LEN + 2u * r->nprobes;
    if (len < n) {
        return -1;
    }
    buf[0] = 'H';
    buf[1] = 'N';
    buf[2] = HV_LINK_VERSION;
    buf[3] = HV_LINK_REPORT;
    put32(buf + 4, r->seq);
    put16(buf + 8, r->battery_mv);
    put16(buf + 10, (uint16_t)r->temp_c10);
    buf[12] = r->flags;
    buf[13] = r->missed;
    buf[14] = r->nprobes;
    buf[15] = r->ok_mask;
    for (int i = 0; i < r->nprobes; i++) {
        put16(buf + HV_LINK_HDR_LEN + 2 * i, r->raw[i]);
    }
    return (int)n;
}

hv_link_err_t hv_link_decode(const uint8_t *buf, size_t len, hv_link_report_t *out)
{
    if (len < HV_LINK_HDR_LEN) {
        return HV_LINK_E_LENGTH;
    }
    if (buf[0] != 'H' || buf[1] != 'N') {
        return HV_LINK_E_MAGIC;
    }
    if (buf[2] != HV_LINK_VERSION) {
        return HV_LINK_E_VERSION;
    }
    if (buf[3] != HV_LINK_REPORT) {
        return HV_LINK_E_TYPE;
    }
    uint8_t np = buf[14];
    if (np < 1 || np > HV_LINK_PROBES_MAX) {
        return HV_LINK_E_PROBES;
    }
    if (len != HV_LINK_HDR_LEN + 2u * np) {
        return HV_LINK_E_LENGTH;
    }
    if ((buf[12] & ~HV_LINK_F_KNOWN) || !ok_mask_fits(buf[15], np)) {
        return HV_LINK_E_FLAGS;
    }
    memset(out, 0, sizeof *out);
    out->seq = get32(buf + 4);
    out->battery_mv = get16(buf + 8);
    out->temp_c10 = (int16_t)get16(buf + 10);
    out->flags = buf[12];
    out->missed = buf[13];
    out->nprobes = np;
    out->ok_mask = buf[15];
    for (int i = 0; i < np; i++) {
        out->raw[i] = get16(buf + HV_LINK_HDR_LEN + 2 * i);
    }
    return HV_LINK_OK;
}

const char *hv_link_err_str(hv_link_err_t e)
{
    switch (e) {
    case HV_LINK_OK: return "ok";
    case HV_LINK_E_LENGTH: return "length";
    case HV_LINK_E_MAGIC: return "magic";
    case HV_LINK_E_VERSION: return "version";
    case HV_LINK_E_TYPE: return "type";
    case HV_LINK_E_PROBES: return "probes";
    case HV_LINK_E_FLAGS: return "flags";
    }
    return "?";
}
