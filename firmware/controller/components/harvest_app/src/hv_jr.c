#include "hv_jr.h"

#include <string.h>

typedef struct {
    const char *s;
    size_t len, at;
    hv_jr_tok_t *tok;
    int n, max;
} jr_t;

static void ws(jr_t *p)
{
    while (p->at < p->len && (p->s[p->at] == ' ' || p->s[p->at] == '\t' || p->s[p->at] == '\n' || p->s[p->at] == '\r')) {
        p->at++;
    }
}

static int add(jr_t *p, hv_jr_type_t t, size_t start)
{
    if (p->n >= p->max) {
        return -1;
    }
    p->tok[p->n] = (hv_jr_tok_t){.type = t, .start = (uint16_t)start};
    return p->n++;
}

static bool string(jr_t *p, uint16_t *start, uint16_t *len)
{
    p->at++;   /* opening quote */
    size_t b = p->at;
    while (p->at < p->len) {
        unsigned char c = (unsigned char)p->s[p->at];
        if (c == '"') {
            *start = (uint16_t)b;
            *len = (uint16_t)(p->at - b);
            p->at++;
            return true;
        }
        if (c < 0x20) {
            return false;   /* control characters must be escaped */
        }
        if (c == '\\') {
            p->at++;
            if (p->at >= p->len) {
                return false;
            }
            char e = p->s[p->at];
            if (e == 'u') {
                for (int i = 1; i <= 4; i++) {
                    char h = p->at + i < p->len ? p->s[p->at + i] : 0;
                    if (!((h >= '0' && h <= '9') || (h >= 'a' && h <= 'f') || (h >= 'A' && h <= 'F'))) {
                        return false;
                    }
                }
                p->at += 4;
            } else if (!strchr("\"\\/bfnrt", e) || e == 0) {
                return false;
            }
        }
        p->at++;
    }
    return false;
}

static bool number(jr_t *p)
{
    size_t b = p->at;
    if (p->s[p->at] == '-') p->at++;
    if (p->at >= p->len || p->s[p->at] < '0' || p->s[p->at] > '9') return false;
    if (p->s[p->at] == '0') {
        p->at++;
    } else {
        while (p->at < p->len && p->s[p->at] >= '0' && p->s[p->at] <= '9') p->at++;
    }
    if (p->at < p->len && p->s[p->at] == '.') {
        p->at++;
        if (p->at >= p->len || p->s[p->at] < '0' || p->s[p->at] > '9') return false;
        while (p->at < p->len && p->s[p->at] >= '0' && p->s[p->at] <= '9') p->at++;
    }
    if (p->at < p->len && (p->s[p->at] == 'e' || p->s[p->at] == 'E')) {
        p->at++;
        if (p->at < p->len && (p->s[p->at] == '+' || p->s[p->at] == '-')) p->at++;
        if (p->at >= p->len || p->s[p->at] < '0' || p->s[p->at] > '9') return false;
        while (p->at < p->len && p->s[p->at] >= '0' && p->s[p->at] <= '9') p->at++;
    }
    int t = add(p, HV_JR_NUM, b);
    if (t < 0) return false;
    p->tok[t].len = (uint16_t)(p->at - b);
    p->tok[t].next = (uint16_t)p->n;
    return true;
}

static bool word(jr_t *p, const char *w, hv_jr_type_t type)
{
    size_t n = strlen(w);
    if (p->len - p->at < n || memcmp(p->s + p->at, w, n) != 0) return false;
    int t = add(p, type, p->at);
    if (t < 0) return false;
    p->tok[t].len = (uint16_t)n;
    p->tok[t].next = (uint16_t)p->n;
    p->at += n;
    return true;
}

static bool value(jr_t *p, int depth);

static bool same_key(const jr_t *p, int a, int b)
{
    return p->tok[a].len == p->tok[b].len && memcmp(p->s + p->tok[a].start, p->s + p->tok[b].start, p->tok[a].len) == 0;
}

static bool container(jr_t *p, int depth, bool obj)
{
    if (depth >= HV_JR_DEPTH_MAX) return false;
    int t = add(p, obj ? HV_JR_OBJ : HV_JR_ARR, p->at);
    if (t < 0) return false;
    p->at++;
    ws(p);
    char close = obj ? '}' : ']';
    if (p->at < p->len && p->s[p->at] == close) {
        p->at++;
        p->tok[t].next = (uint16_t)p->n;
        return true;
    }
    for (;;) {
        if (obj) {
            ws(p);
            if (p->at >= p->len || p->s[p->at] != '"') return false;
            int k = add(p, HV_JR_STR, p->at);
            if (k < 0 || !string(p, &p->tok[k].start, &p->tok[k].len)) return false;
            p->tok[k].next = (uint16_t)p->n;
            for (int j = t + 1; j < k; j = p->tok[p->tok[j].next].next) {
                if (same_key(p, j, k)) return false;   /* duplicate key: which one counts? refuse */
            }
            ws(p);
            if (p->at >= p->len || p->s[p->at] != ':') return false;
            p->at++;
        }
        if (!value(p, depth + 1)) return false;
        p->tok[t].count++;
        ws(p);
        if (p->at >= p->len) return false;
        if (p->s[p->at] == ',') {
            p->at++;
            continue;
        }
        if (p->s[p->at] == close) {
            p->at++;
            p->tok[t].next = (uint16_t)p->n;
            p->tok[t].len = (uint16_t)(p->at - p->tok[t].start);
            return true;
        }
        return false;
    }
}

static bool value(jr_t *p, int depth)
{
    ws(p);
    if (p->at >= p->len) return false;
    char c = p->s[p->at];
    if (c == '{') return container(p, depth, true);
    if (c == '[') return container(p, depth, false);
    if (c == '"') {
        int t = add(p, HV_JR_STR, p->at);
        if (t < 0 || !string(p, &p->tok[t].start, &p->tok[t].len)) return false;
        p->tok[t].next = (uint16_t)p->n;
        return true;
    }
    if (c == 't') return word(p, "true", HV_JR_TRUE);
    if (c == 'f') return word(p, "false", HV_JR_FALSE);
    if (c == 'n') return word(p, "null", HV_JR_NULL);
    return number(p);
}

int hv_jr_parse(const char *text, size_t len, hv_jr_tok_t *tok, int max)
{
    if (!text || len > UINT16_MAX || max < 1) return -1;
    jr_t p = {.s = text, .len = len, .tok = tok, .max = max > UINT16_MAX ? UINT16_MAX : max};
    if (!value(&p, 0)) return -1;
    ws(&p);
    return p.at == len ? p.n : -1;
}

int hv_jr_get(const char *text, const hv_jr_tok_t *tok, int obj, const char *key)
{
    if (obj < 0 || tok[obj].type != HV_JR_OBJ) return -1;
    size_t kl = strlen(key);
    for (int k = obj + 1; k < tok[obj].next; k = tok[k + 1].next) {
        if (tok[k].len == kl && memcmp(text + tok[k].start, key, kl) == 0) return k + 1;
    }
    return -1;
}

int hv_jr_item(const hv_jr_tok_t *tok, int arr, int n)
{
    if (arr < 0 || tok[arr].type != HV_JR_ARR || n < 0 || n >= tok[arr].count) return -1;
    int t = arr + 1;
    while (n-- > 0) t = tok[t].next;
    return t;
}

bool hv_jr_keys_only(const char *text, const hv_jr_tok_t *tok, int obj, const char *const *keys)
{
    if (obj < 0 || tok[obj].type != HV_JR_OBJ) return false;
    for (int k = obj + 1; k < tok[obj].next; k = tok[k + 1].next) {
        bool known = false;
        for (const char *const *w = keys; *w && !known; w++) {
            known = tok[k].len == strlen(*w) && memcmp(text + tok[k].start, *w, tok[k].len) == 0;
        }
        if (!known) return false;
    }
    return true;
}

bool hv_jr_int(const char *text, const hv_jr_tok_t *tok, int t, int32_t *out)
{
    if (t < 0 || tok[t].type != HV_JR_NUM) return false;
    const char *s = text + tok[t].start;
    int n = tok[t].len, i = 0;
    bool neg = s[0] == '-';
    if (neg) i++;
    int64_t v = 0;
    for (; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return false;   /* a fraction or exponent */
        v = v * 10 + (s[i] - '0');
        if (v > (int64_t)INT32_MAX + 1) return false;
    }
    if (neg) v = -v;
    if (v > INT32_MAX || v < INT32_MIN) return false;
    *out = (int32_t)v;
    return true;
}

bool hv_jr_str(const char *text, const hv_jr_tok_t *tok, int t, char *out, size_t cap)
{
    if (t < 0 || tok[t].type != HV_JR_STR || tok[t].len + 1u > cap) return false;
    if (memchr(text + tok[t].start, '\\', tok[t].len)) return false;
    memcpy(out, text + tok[t].start, tok[t].len);
    out[tok[t].len] = '\0';
    return true;
}

bool hv_jr_is(const char *text, const hv_jr_tok_t *tok, int t, const char *s)
{
    return t >= 0 && tok[t].type == HV_JR_STR && tok[t].len == strlen(s) && memcmp(text + tok[t].start, s, tok[t].len) == 0;
}

bool hv_jr_bool(const hv_jr_tok_t *tok, int t, bool *out)
{
    if (t < 0 || (tok[t].type != HV_JR_TRUE && tok[t].type != HV_JR_FALSE)) return false;
    *out = tok[t].type == HV_JR_TRUE;
    return true;
}
