/* A small, strict JSON reader for the controller's own inputs: MQTT commands
 * and the bench wiring. It tokenises in place (no allocation), refuses
 * anything it isn't sure of (duplicate keys, deep nesting, too many tokens,
 * trailing text), and the helpers return false rather than guess. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { HV_JR_OBJ, HV_JR_ARR, HV_JR_STR, HV_JR_NUM, HV_JR_TRUE, HV_JR_FALSE, HV_JR_NULL } hv_jr_type_t;

typedef struct {
    hv_jr_type_t type;
    uint16_t start, len;   /* text span; a string's span is inside its quotes */
    uint16_t next;         /* index of the token after this one's whole subtree */
    uint16_t count;        /* members (object) or items (array) */
} hv_jr_tok_t;

#define HV_JR_DEPTH_MAX 6

/* Parse text into tok[0..max). Returns the token count, or -1 if the text
 * isn't one complete JSON value, or needs more than max tokens. Text over
 * 65535 bytes is refused. */
int hv_jr_parse(const char *text, size_t len, hv_jr_tok_t *tok, int max);

/* Member of the object at tok[obj] with this key, or -1. */
int hv_jr_get(const char *text, const hv_jr_tok_t *tok, int obj, const char *key);
/* Item n of the array at tok[arr], or -1. */
int hv_jr_item(const hv_jr_tok_t *tok, int arr, int n);
/* True if every key of the object is in the NULL-terminated list. */
bool hv_jr_keys_only(const char *text, const hv_jr_tok_t *tok, int obj, const char *const *keys);

/* A whole number in int32 range (no fraction, no exponent). */
bool hv_jr_int(const char *text, const hv_jr_tok_t *tok, int t, int32_t *out);
/* A string with no escapes, copied with a terminator; false if it has an
 * escape or doesn't fit in cap - 1 bytes. */
bool hv_jr_str(const char *text, const hv_jr_tok_t *tok, int t, char *out, size_t cap);
bool hv_jr_is(const char *text, const hv_jr_tok_t *tok, int t, const char *s);
bool hv_jr_bool(const hv_jr_tok_t *tok, int t, bool *out);
