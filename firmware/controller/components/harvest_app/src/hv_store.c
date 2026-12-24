#include "hv_store.h"

#include <string.h>

uint32_t hv_crc32(const uint8_t *p, size_t n)
{
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) {
            c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
        }
    }
    return ~c;
}

static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint32_t get32(const uint8_t *p) { return p[0] | (p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

/* Layout: "HVST", kind u16, version u16, size u32, data, crc32 of all before it. */
size_t hv_store_pack(uint16_t kind, const void *data, size_t size, uint8_t *out, size_t cap)
{
    if (cap < size + HV_STORE_OVERHEAD || size > UINT32_MAX) return 0;
    memcpy(out, "HVST", 4);
    out[4] = (uint8_t)kind;
    out[5] = (uint8_t)(kind >> 8);
    out[6] = (uint8_t)HV_STORE_VERSION;
    out[7] = (uint8_t)(HV_STORE_VERSION >> 8);
    put32(out + 8, (uint32_t)size);
    memcpy(out + 12, data, size);
    put32(out + 12 + size, hv_crc32(out, 12 + size));
    return size + HV_STORE_OVERHEAD;
}

bool hv_store_unpack(uint16_t kind, const uint8_t *blob, size_t len, void *data, size_t size)
{
    if (len != size + HV_STORE_OVERHEAD || memcmp(blob, "HVST", 4) != 0) return false;
    if ((blob[4] | (blob[5] << 8)) != kind || (blob[6] | (blob[7] << 8)) != HV_STORE_VERSION) return false;
    if (get32(blob + 8) != size || get32(blob + 12 + size) != hv_crc32(blob, 12 + size)) return false;
    memcpy(data, blob + 12, size);
    return true;
}
