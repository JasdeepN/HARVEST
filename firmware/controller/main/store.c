/* Flash: the wiring (with zone settings and calibration) and the persisted
 * state (locks, stop, daily counts), each a checked blob in NVS. */
#include <stdlib.h>

#include "app.h"
#include "hv_store.h"
#include "nvs.h"

static bool load(const char *key, uint16_t kind, void *data, size_t size)
{
    nvs_handle_t h;
    if (nvs_open("harvest", NVS_READONLY, &h) != ESP_OK) return false;
    size_t len = 0;
    bool ok = false;
    if (nvs_get_blob(h, key, NULL, &len) == ESP_OK && len == size + HV_STORE_OVERHEAD) {
        uint8_t *blob = malloc(len);
        ok = blob && nvs_get_blob(h, key, blob, &len) == ESP_OK && hv_store_unpack(kind, blob, len, data, size);
        free(blob);
    }
    nvs_close(h);
    return ok;
}

static bool save(const char *key, uint16_t kind, const void *data, size_t size)
{
    size_t cap = size + HV_STORE_OVERHEAD;
    uint8_t *blob = malloc(cap);
    if (!blob) return false;
    size_t n = hv_store_pack(kind, data, size, blob, cap);
    nvs_handle_t h;
    bool ok = n && nvs_open("harvest", NVS_READWRITE, &h) == ESP_OK;
    if (ok) {
        ok = nvs_set_blob(h, key, blob, n) == ESP_OK && nvs_commit(h) == ESP_OK;
        nvs_close(h);
    }
    free(blob);
    return ok;
}

bool store_load_wiring(hv_wiring_t *w) { return load("wiring", HV_STORE_WIRING, w, sizeof *w); }
bool store_save_wiring(const hv_wiring_t *w) { return save("wiring", HV_STORE_WIRING, w, sizeof *w); }
bool store_load_persist(hv_persist_t *p) { return load("persist", HV_STORE_PERSIST, p, sizeof *p); }
bool store_save_persist(const hv_persist_t *p) { return save("persist", HV_STORE_PERSIST, p, sizeof *p); }
