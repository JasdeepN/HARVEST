/* The controller's inputs and outputs, as plain decisions the drivers call. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "hv_ctrl.h"

/* ---- Inputs: floats, leak sensor, stop button ----
 * Read every 50 ms. A change counts once it has held for HV_DEBOUNCE reads.
 * Until an input has held steady once after boot it reads as unknown, which
 * the watering logic treats as unsafe (a float as low, a leak as wet). */
#define HV_DEBOUNCE 3

typedef struct {
    bool    known, stable, last;
    uint8_t same;
} hv_deb_t;

void hv_deb_feed(hv_deb_t *d, bool raw);
/* NO, YES, or UNKNOWN before the input has settled. */
hv_tri_t hv_deb_tri(const hv_deb_t *d);

/* ---- Outputs: up to 32 channels on two MCP23017s (0x20, 0x21) ----
 * Channel n (0-based) is expander n / 16, port A for n % 16 < 8, else port B,
 * bit n % 8. Each MOSFET gate has a pull-down, so an expander held in reset
 * (every pin an input) turns every pump and valve off. */
void hv_out_bytes(const bool out[HV_OUTPUTS_MAX], uint8_t bytes[4]);   /* A0, B0, A1, B1 */

typedef enum {
    HV_OUTBUS_OK,
    HV_OUTBUS_RETRY,     /* rewrite on the next tick */
    HV_OUTBUS_RESET,     /* hold the expanders in reset, stop everything, and report */
} hv_outbus_act_t;

typedef struct {
    uint8_t fails;       /* writes in a row that failed or read back wrong */
    bool    in_reset;
} hv_outbus_t;

/* After writing the outputs and reading them back. A failure while any
 * channel should be on is urgent: two in a row and the expanders go into
 * reset. With everything meant to be off, five in a row (a loose cable
 * shouldn't stop the garden on one glitch). */
hv_outbus_act_t hv_outbus_after(hv_outbus_t *b, bool wrote, bool read_back_matches, bool any_on);
/* Let the expanders out of reset to try again, after a resume. */
void hv_outbus_release(hv_outbus_t *b);

/* ---- Air: Sensirion SHT45 and SCD41 ---- */
uint8_t hv_sensirion_crc(const uint8_t *p, int n);   /* CRC-8, poly 0x31, init 0xFF */
/* Each 16-bit word arrives as two bytes and a CRC. False if any CRC fails. */
bool hv_sensirion_words(const uint8_t *buf, int nwords, uint16_t *out);
float hv_sht4x_temp_c(uint16_t raw);
float hv_sht4x_rh_pct(uint16_t raw);   /* clamped to 0-100 as the datasheet says */
float hv_scd4x_temp_c(uint16_t raw);
float hv_scd4x_rh_pct(uint16_t raw);

/* ---- Clock ----
 * Day number and hour in the garden's own time zone, from the UTC time and
 * that zone's offset at that moment. Before the clock is set (UTC earlier
 * than 2025) the hour is -1, so allowed hours don't apply, and the day is
 * the one kept in flash, so the daily caps carry on rather than reset. */
#define HV_CLOCK_VALID_AFTER 1735689600   /* 2025-01-01 00:00 UTC */
void hv_clock(int64_t utc_s, int32_t utc_offset_s, int32_t stored_day, int32_t *day, int8_t *hour);

/* Days from 1970-01-01 to the given date (proleptic Gregorian). The board
 * uses it with the local date and time from its time zone rules to get the
 * UTC offset that hv_clock() needs. */
int32_t hv_days_from_civil(int32_t y, int32_t m, int32_t d);
