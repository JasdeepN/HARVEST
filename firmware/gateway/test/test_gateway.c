/* The sensor gateway on the PC: its wiring, what it takes from the air, the
 * readings it sends to Ark, and a real node's wake into it. Each readings
 * message is also written to the folder given on the command line, and the
 * Makefile checks every one against contract/schemas/harvest.readings. */
#include <stdio.h>
#include <stdlib.h>

#include "check.h"
#include "fake.h"
#include "gw.h"

static const char *g_out;

static const char WIRING[] =
    "{\"v\":1,\"board\":\"home-gw\",\"nodes\":["
    "{\"name\":\"Bench\",\"mac\":\"40:4C:CA:11:22:33\",\"key\":\"bench-node-key-1\",\"probes\":[1,2,3,4,5,6,7,8]},"
    "{\"name\":\"Tent\",\"mac\":\"40:4c:ca:44:55:66\",\"key\":\"tent-node-key-02\",\"probes\":[9,null]}]}";
static const uint8_t BENCH[6] = {0x40, 0x4c, 0xca, 0x11, 0x22, 0x33};
static const uint8_t TENT[6] = {0x40, 0x4c, 0xca, 0x44, 0x55, 0x66};
static const uint8_t STRANGER[6] = {0x40, 0x4c, 0xca, 0x99, 0x99, 0x99};

static char g_buf[8192];

static void save(const char *name, const char *json)
{
    if (!g_out) return;
    char path[512];
    snprintf(path, sizeof path, "%s/harvest.readings__%s.json", g_out, name);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (f) {
        fputs(json, f);
        fclose(f);
    }
}

static void setup(gw_wiring_t *w, hv_nodes_t *n)
{
    char note[160] = "";
    memset(w, 0, sizeof *w);
    CHECK(gw_wiring_apply(w, WIRING, strlen(WIRING), note, sizeof note));
    gw_nodes(w, n);
}

static size_t encode(uint32_t seq, uint8_t nprobes, uint16_t raw0, uint8_t ok_mask, int16_t temp, uint8_t *buf)
{
    hv_link_report_t r = {.seq = seq, .battery_mv = 3950, .temp_c10 = temp, .nprobes = nprobes, .ok_mask = ok_mask};
    for (int k = 0; k < nprobes; k++) r.raw[k] = (uint16_t)(raw0 + 100 * k);
    int len = hv_link_encode(&r, buf, HV_LINK_MAX_LEN);
    CHECK(len > 0);
    return (size_t)len;
}

/* Find a value in the JSON text, after a marker, as text. Enough to check the
 * message without a JSON library; the schema check covers the shape. */
static bool has(const char *json, const char *s) { return strstr(json, s) != NULL; }

TEST(the_wiring_takes_the_controllers_node_block_and_prints_it_back_without_keys)
{
    gw_wiring_t w;
    hv_nodes_t n;
    setup(&w, &n);
    CHECK_EQ(w.nnodes, 2);
    CHECK(memcmp(w.node[0].mac, BENCH, 6) == 0);
    CHECK_EQ(w.node[0].nprobes, 8);
    CHECK_EQ(w.node[0].sensor[7], 7);
    CHECK_EQ(w.node[1].sensor[1], HV_NODE_NO_SENSOR);
    CHECK(strcmp(w.key[1], "tent-node-key-02") == 0);
    int len = gw_wiring_json(&w, false, g_buf, sizeof g_buf);
    CHECK(len > 0);
    CHECK(!has(g_buf, "key"));
    CHECK(has(g_buf, "\"mac\":\"40:4c:ca:11:22:33\""));
    CHECK(has(g_buf, "\"probes\":[9,null]"));
    /* What it prints is wiring it takes back: keys are kept for known MACs. */
    gw_wiring_t again = w;
    char note[160];
    CHECK(gw_wiring_apply(&again, g_buf, (size_t)len, note, sizeof note));
    CHECK(memcmp(&again, &w, sizeof w) == 0);
    CHECK_EQ(gw_wiring_json(&w, false, g_buf, 40), -1);
    /* With keys, as kept in flash, it restores the whole wiring on a blank board. */
    len = gw_wiring_json(&w, true, g_buf, sizeof g_buf);
    CHECK(has(g_buf, "\"key\":\"tent-node-key-02\""));
    gw_wiring_t blank;
    memset(&blank, 0, sizeof blank);
    CHECK(gw_wiring_apply(&blank, g_buf, (size_t)len, note, sizeof note));
    CHECK(memcmp(&blank, &w, sizeof w) == 0);
}

TEST(wiring_that_cant_work_is_refused_whole_with_the_reason)
{
    static const char *const bad[] = {
        "{\"v\":1,\"board\":\"home gw\",\"nodes\":[{\"name\":\"A\",\"mac\":\"40:4c:ca:11:22:33\",\"key\":\"bench-node-key-1\",\"probes\":[1]}]}",
        "{\"v\":2,\"board\":\"home-gw\",\"nodes\":[{\"name\":\"A\",\"mac\":\"40:4c:ca:11:22:33\",\"key\":\"bench-node-key-1\",\"probes\":[1]}]}",
        "{\"v\":1,\"board\":\"home-gw\",\"zones\":[],\"nodes\":[{\"name\":\"A\",\"mac\":\"40:4c:ca:11:22:33\",\"key\":\"bench-node-key-1\",\"probes\":[1]}]}",
        "{\"v\":1,\"board\":\"home-gw\",\"nodes\":[]}",
        "{\"v\":1,\"board\":\"home-gw\",\"nodes\":[{\"name\":\"A\",\"mac\":\"00:00:00:00:00:00\",\"key\":\"bench-node-key-1\",\"probes\":[1]}]}",
        "{\"v\":1,\"board\":\"home-gw\",\"nodes\":[{\"name\":\"A\",\"mac\":\"40:4c:ca:11:22\",\"key\":\"bench-node-key-1\",\"probes\":[1]}]}",
        "{\"v\":1,\"board\":\"home-gw\",\"nodes\":[{\"name\":\"A\",\"mac\":\"40:4c:ca:11:22:33\",\"key\":\"short\",\"probes\":[1]}]}",
        "{\"v\":1,\"board\":\"home-gw\",\"nodes\":[{\"name\":\"A\",\"mac\":\"40:4c:ca:77:77:77\",\"probes\":[1]}]}",  /* new node, no key */
        "{\"v\":1,\"board\":\"home-gw\",\"nodes\":[{\"name\":\"A\",\"mac\":\"40:4c:ca:11:22:33\",\"key\":\"bench-node-key-1\",\"probes\":[33]}]}",
        "{\"v\":1,\"board\":\"home-gw\",\"nodes\":[{\"name\":\"A\",\"mac\":\"40:4c:ca:11:22:33\",\"key\":\"bench-node-key-1\",\"probes\":[1,2,3,4,5,6,7,8,9]}]}",
        "{\"v\":1,\"board\":\"home-gw\",\"nodes\":[{\"name\":\"A\",\"mac\":\"40:4c:ca:11:22:33\",\"key\":\"bench-node-key-1\",\"probes\":[1,1]}]}",
        "{\"v\":1,\"board\":\"home-gw\",\"nodes\":[{\"name\":\"A\",\"mac\":\"40:4c:ca:11:22:33\",\"key\":\"bench-node-key-1\",\"probes\":[1]},"
        "{\"name\":\"B\",\"mac\":\"40:4C:CA:11:22:33\",\"key\":\"tent-node-key-02\",\"probes\":[2]}]}",
        "{\"v\":1,\"board\":\"home-gw\",\"nodes\":[{\"name\":\"A\",\"mac\":\"40:4c:ca:11:22:33\",\"key\":\"bench-node-key-1\",\"probes\":[1]},"
        "{\"name\":\"B\",\"mac\":\"40:4c:ca:44:55:66\",\"key\":\"tent-node-key-02\",\"probes\":[1]}]}",
        "{\"v\":1,\"board\":\"home-gw\",\"nodes\":[{\"name\":\"\",\"mac\":\"40:4c:ca:11:22:33\",\"key\":\"bench-node-key-1\",\"probes\":[1]}]}",
        "{\"v\":1,\"board\":\"home-gw\",\"nodes\":[{\"name\":\"A\",\"mac\":\"40:4c:ca:11:22:33\",\"key\":\"bench-node-key-1\",\"probes\":[1],\"zone\":1}]}",
        "{\"v\":1,\"board\":\"home-gw\",\"nodes\":[{\"name\":\"A\",\"mac\":\"40:4c:ca:11:22:33\",\"key\":\"bench-node-key-1\",\"probes\":[1]}]} x",
    };
    gw_wiring_t w;
    hv_nodes_t n;
    setup(&w, &n);
    gw_wiring_t before = w;
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char note[160] = "";
        bool ok = gw_wiring_apply(&w, bad[i], strlen(bad[i]), note, sizeof note);
        if (ok) printf("  accepted bad wiring %zu\n", i);
        CHECK(!ok);
        CHECK(note[0] != '\0');                    /* always says why */
        CHECK(memcmp(&w, &before, sizeof w) == 0); /* and leaves what was there */
    }
}

TEST(an_all_zero_mac_is_refused_as_such)
{
    gw_wiring_t w;
    memset(&w, 0, sizeof w);
    const char *zero = "{\"v\":1,\"board\":\"home-gw\",\"nodes\":[{\"name\":\"A\",\"mac\":\"00:00:00:00:00:00\",\"key\":\"bench-node-key-1\",\"probes\":[1]}]}";
    char note[160] = "";
    CHECK(!gw_wiring_apply(&w, zero, strlen(zero), note, sizeof note));
    CHECK(strstr(note, "not all zero") != NULL);   /* the menuconfig default, not a typo: say so */
}

TEST(a_key_left_out_is_kept_only_for_a_node_already_paired)
{
    gw_wiring_t w;
    hv_nodes_t n;
    setup(&w, &n);
    const char *rename = "{\"v\":1,\"board\":\"home-gw\",\"nodes\":[{\"name\":\"Bench A\",\"mac\":\"40:4c:ca:11:22:33\",\"probes\":[1,2]}]}";
    char note[160];
    CHECK(gw_wiring_apply(&w, rename, strlen(rename), note, sizeof note));
    CHECK(strcmp(w.key[0], "bench-node-key-1") == 0);
    CHECK_EQ(w.nnodes, 1);
    const char *stranger = "{\"v\":1,\"board\":\"home-gw\",\"nodes\":[{\"name\":\"X\",\"mac\":\"40:4c:ca:44:55:66\",\"probes\":[1]}]}";
    CHECK(!gw_wiring_apply(&w, stranger, strlen(stranger), note, sizeof note));   /* Tent was dropped above */
}

TEST(before_a_node_is_heard_its_readings_are_null_not_zero)
{
    gw_wiring_t w;
    hv_nodes_t n;
    setup(&w, &n);
    int len = gw_readings_json(&w, &n, 100, 100, "0.1.0", g_buf, sizeof g_buf);
    CHECK(len > 0);
    save("not_heard", g_buf);
    CHECK(has(g_buf, "\"heard\":false,\"age_s\":null,\"battery_mv\":null,\"battery\":null,\"temp_c\":null,\"missed\":null"));
    CHECK(has(g_buf, "{\"n\":1,\"sensor\":1,\"raw\":null,\"ok\":false}"));
    CHECK(has(g_buf, "{\"n\":2,\"sensor\":null,\"raw\":null,\"ok\":false}"));
    CHECK_EQ(gw_readings_json(&w, &n, 100, 100, "0.1.0", g_buf, 100), -1);
}

TEST(a_report_is_taken_once_and_its_readings_go_to_ark_as_sent)
{
    gw_wiring_t w;
    hv_nodes_t n;
    setup(&w, &n);
    uint8_t buf[HV_LINK_MAX_LEN];
    size_t len = encode(1000, 8, 11000, 0xFB, -25, buf);   /* probe 3 flagged, -2.5 C */
    CHECK_EQ(hv_nodes_rx(&n, BENCH, buf, len, 200), HV_NODE_RX_TAKEN);
    CHECK_EQ(hv_nodes_rx(&n, BENCH, buf, len, 205), HV_NODE_RX_DUPLICATE);  /* a repeat changes nothing */
    CHECK_EQ(hv_nodes_rx(&n, STRANGER, buf, len, 205), HV_NODE_RX_UNKNOWN);
    CHECK_EQ(hv_nodes_rx(&n, TENT, buf, len, 205), HV_NODE_RX_BAD);         /* 8 probes, wired for 2 */
    CHECK(gw_readings_json(&w, &n, 212, 300, "0.1.0", g_buf, sizeof g_buf) > 0);
    save("heard", g_buf);
    CHECK(has(g_buf, "\"unpaired_node_msgs\":1"));
    CHECK(has(g_buf, "\"name\":\"Bench\",\"heard\":true,\"age_s\":12,\"battery_mv\":3950,\"battery\":\"ok\",\"temp_c\":-2.5,\"missed\":0,\"dupes\":1,\"rejected\":0"));
    CHECK(has(g_buf, "{\"n\":1,\"sensor\":1,\"raw\":11000,\"ok\":true}"));
    CHECK(has(g_buf, "{\"n\":3,\"sensor\":3,\"raw\":11200,\"ok\":false}"));  /* flagged, raw still shown */
    CHECK(has(g_buf, "{\"n\":8,\"sensor\":8,\"raw\":11700,\"ok\":true}"));
    CHECK(has(g_buf, "\"name\":\"Tent\",\"heard\":false"));
    CHECK(has(g_buf, "\"dupes\":0,\"rejected\":1"));
}

TEST(a_reading_older_than_15_minutes_counts_as_missing)
{
    gw_wiring_t w;
    hv_nodes_t n;
    setup(&w, &n);
    uint8_t buf[HV_LINK_MAX_LEN];
    size_t len = encode(5, 2, 9000, 0x3, HV_LINK_TEMP_UNKNOWN, buf);
    CHECK_EQ(hv_nodes_rx(&n, TENT, buf, len, 1000), HV_NODE_RX_TAKEN);
    gw_readings_json(&w, &n, 1000 + 900, 2000, "0.1.0", g_buf, sizeof g_buf);
    CHECK(has(g_buf, "{\"n\":1,\"sensor\":9,\"raw\":9000,\"ok\":true}"));
    CHECK(has(g_buf, "\"temp_c\":null"));
    gw_readings_json(&w, &n, 1000 + 901, 2001, "0.1.0", g_buf, sizeof g_buf);
    save("stale", g_buf);
    CHECK(has(g_buf, "\"age_s\":901"));
    CHECK(has(g_buf, "{\"n\":1,\"sensor\":9,\"raw\":9000,\"ok\":false}"));
}

TEST(readings_go_out_on_every_report_and_every_30_s_between)
{
    CHECK(gw_publish_due(false, 5, 0, false));     /* first one at once */
    CHECK(gw_publish_due(true, 10, 9, true));      /* a report taken: at once */
    CHECK(!gw_publish_due(false, 38, 9, true));
    CHECK(gw_publish_due(false, 39, 9, true));
}

/* ---- a real node's wake, through the radio bytes, into the gateway ---- */

TEST(a_nodes_wake_reaches_the_gateway_with_no_controller_anywhere)
{
    gw_wiring_t w;
    hv_nodes_t n;
    setup(&w, &n);
    hn_cfg_t c = test_cfg(8);
    c.npeers = 2;
    hn_rtc_t rtc = {0};
    fake_t f;
    fake_init(&f, 8);
    f.peer_ch[0] = 0;                              /* no pump controller at all */
    for (int i = 0; i < 3; i++) {
        CHECK(wake(&c, &rtc, &f) <= 300);
        CHECK_EQ(hv_nodes_rx(&n, BENCH, f.last[1], f.last_len[1], (uint32_t)(300 * i)), HV_NODE_RX_TAKEN);
    }
    CHECK_EQ(n.rt[0].last.missed, 0);
    gw_readings_json(&w, &n, 610, 610, "0.1.0", g_buf, sizeof g_buf);
    save("from_a_node", g_buf);
    char want[64];
    for (int k = 0; k < 8; k++) {
        CHECK(n.rt[0].last.raw[k] >= f.base[k] - 2 && n.rt[0].last.raw[k] <= f.base[k] + 2);
        snprintf(want, sizeof want, "{\"n\":%d,\"sensor\":%d,\"raw\":%u,\"ok\":true}", k + 1, k + 1, n.rt[0].last.raw[k]);
        CHECK(has(g_buf, want));
    }
    CHECK(has(g_buf, "\"temp_c\":21.3"));
}

/* The gateway wiring Ark's Home Assistant package is made from must be one
 * the gateway takes, and its real readings for it are what Home Assistant's
 * templates and the exporter are tested against (ark/tests). */
TEST(arks_gateway_wiring_is_accepted_and_its_readings_written)
{
    char doc[4096] = "", with_key[4200];
    FILE *f = fopen("../../ark/homeassistant/wiring/home-gw.json", "r");
    CHECK(f != NULL);
    if (!f) return;
    size_t n = fread(doc, 1, sizeof doc - 1, f);
    fclose(f);
    doc[n] = '\0';
    char *probes = strstr(doc, "\"probes\"");
    CHECK(probes != NULL);
    if (!probes) return;
    /* Ark's copy leaves the key out; the gateway needs one for a new node. */
    snprintf(with_key, sizeof with_key, "%.*s\"key\":\"0123456789abcdef\",%s", (int)(probes - doc), doc, probes);
    static gw_wiring_t w;
    memset(&w, 0, sizeof w);
    char note[160];
    if (!gw_wiring_apply(&w, with_key, strlen(with_key), note, sizeof note)) {
        printf("  refused: %s\n", note);
        CHECK(0);
        return;
    }
    static hv_nodes_t nodes;
    gw_nodes(&w, &nodes);
    hv_nodes_init(&nodes);
    CHECK(gw_readings_json(&w, &nodes, 10, 10, "0.1.0", g_buf, sizeof g_buf) > 0);
    save("ark_home_gw_nothing_heard", g_buf);

    hv_link_report_t r = {.seq = 300, .battery_mv = 3420, .temp_c10 = 210, .flags = HV_LINK_F_BATT_LOW,
                          .nprobes = 8, .ok_mask = 0x7f};
    for (int k = 0; k < 8; k++) r.raw[k] = (uint16_t)(9000 + 1200 * k);
    uint8_t pkt[HV_LINK_MAX_LEN];
    int pl = hv_link_encode(&r, pkt, sizeof pkt);
    CHECK_EQ(hv_nodes_rx(&nodes, w.node[0].mac, pkt, (size_t)pl, 4960), HV_NODE_RX_TAKEN);
    CHECK(gw_readings_json(&w, &nodes, 5000, 5000, "0.1.0", g_buf, sizeof g_buf) > 0);
    save("ark_home_gw_heard", g_buf);
    CHECK(gw_readings_json(&w, &nodes, 4960 + 1200, 6200, "0.1.0", g_buf, sizeof g_buf) > 0);
    save("ark_home_gw_quiet", g_buf);
}

int main(int argc, char **argv)
{
    g_out = argc > 1 ? argv[1] : NULL;
    RUN(the_wiring_takes_the_controllers_node_block_and_prints_it_back_without_keys);
    RUN(wiring_that_cant_work_is_refused_whole_with_the_reason);
    RUN(an_all_zero_mac_is_refused_as_such);
    RUN(a_key_left_out_is_kept_only_for_a_node_already_paired);
    RUN(before_a_node_is_heard_its_readings_are_null_not_zero);
    RUN(a_report_is_taken_once_and_its_readings_go_to_ark_as_sent);
    RUN(a_reading_older_than_15_minutes_counts_as_missing);
    RUN(readings_go_out_on_every_report_and_every_30_s_between);
    RUN(a_nodes_wake_reaches_the_gateway_with_no_controller_anywhere);
    RUN(arks_gateway_wiring_is_accepted_and_its_readings_written);
    return DONE();
}
