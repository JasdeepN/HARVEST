/* What the controller keeps in flash, as checked blobs: a header naming what
 * it holds, its layout version and size, and a CRC over all of it. A blob
 * that fails any check is not used, so a half-written or old-layout record
 * falls back to safe defaults (every zone off) rather than being misread. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { HV_STORE_WIRING = 1, HV_STORE_PERSIST = 2 };
/* Bump whenever a stored struct changes. */
#define HV_STORE_VERSION 1
#define HV_STORE_OVERHEAD 16

uint32_t hv_crc32(const uint8_t *p, size_t n);
/* Bytes written (size + HV_STORE_OVERHEAD), or 0 if out is too small. */
size_t hv_store_pack(uint16_t kind, const void *data, size_t size, uint8_t *out, size_t cap);
/* True only if the blob is whole, unchanged, of this kind, version and size. */
bool hv_store_unpack(uint16_t kind, const uint8_t *blob, size_t len, void *data, size_t size);
