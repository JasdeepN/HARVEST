/* The radio message a battery sensor node sends to its garden controller.
 *
 * One report per wake, sent with ESP-NOW to the controller's MAC address.
 * ESP-NOW encrypts and authenticates it with a key shared by the two (the
 * peer's LMK), so only a paired node can send one. What the key can't stop
 * is an old report sent again, so each report carries a sequence number that
 * only goes up, even across a battery change (see hv_node_seq_*).
 *
 * Layout, little-endian, HV_LINK_HDR_LEN + 2 * nprobes bytes:
 *   0  'H' 'N'          magic
 *   2  version          HV_LINK_VERSION
 *   3  type             HV_LINK_REPORT
 *   4  seq        u32
 *   8  battery_mv u16
 *   10 temp_c10   i16   mix temperature x10, INT16_MIN when unknown
 *   12 flags      u8    HV_LINK_F_*
 *   13 missed     u8    reports that didn't get through since the last one that did
 *   14 nprobes    u8    1..HV_LINK_PROBES_MAX
 *   15 ok_mask    u8    bit n set = probe n read cleanly
 *   16 raw        u16 x nprobes  burst median of each probe
 *
 * Shared by the node and the controller, plain C, no ESP-IDF.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HV_LINK_VERSION     1
#define HV_LINK_REPORT      1
#define HV_LINK_PROBES_MAX  8
#define HV_LINK_HDR_LEN     16
#define HV_LINK_MAX_LEN     (HV_LINK_HDR_LEN + 2 * HV_LINK_PROBES_MAX)

#define HV_LINK_TEMP_UNKNOWN INT16_MIN

#define HV_LINK_F_BATT_LOW      0x01   /* replace or charge soon */
#define HV_LINK_F_BATT_CRITICAL 0x02   /* the node is going to sleep to save the cell */
#define HV_LINK_F_COLD_BOOT     0x04   /* first report after power-on (battery change) */
#define HV_LINK_F_KNOWN         0x07

typedef struct {
    uint32_t seq;
    uint16_t battery_mv;
    int16_t  temp_c10;
    uint8_t  flags;
    uint8_t  missed;
    uint8_t  nprobes;
    uint8_t  ok_mask;
    uint16_t raw[HV_LINK_PROBES_MAX];
} hv_link_report_t;

typedef enum {
    HV_LINK_OK = 0,
    HV_LINK_E_LENGTH,      /* too short, or not the length nprobes says */
    HV_LINK_E_MAGIC,
    HV_LINK_E_VERSION,     /* a node on other firmware: update one side */
    HV_LINK_E_TYPE,
    HV_LINK_E_PROBES,      /* nprobes 0 or past HV_LINK_PROBES_MAX */
    HV_LINK_E_FLAGS,       /* a flag or ok bit this version doesn't define */
} hv_link_err_t;

/* Bytes written to buf (at most HV_LINK_MAX_LEN), or -1 if the report can't
 * be sent as it is (bad probe count, a flag or ok bit out of range, buf too
 * small). */
int hv_link_encode(const hv_link_report_t *r, uint8_t *buf, size_t len);
hv_link_err_t hv_link_decode(const uint8_t *buf, size_t len, hv_link_report_t *out);
const char *hv_link_err_str(hv_link_err_t e);
