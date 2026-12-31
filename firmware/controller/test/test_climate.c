/* Behaviour tests for the grow-area climate. Each one is a way a real grow
 * could get hurt (a cooked tent, a broken dark period in flower, a heater
 * fighting the AC, a compressor cycled to death, a humidifier left running
 * into a leak, a heater set up by mistake as a light) or a way the outlet
 * settings could be set wrong, and checks the board doesn't let it happen. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "hv_climate.h"

typedef struct {
    hv_climate_t   c;
    hv_clim_snap_t s;
} room_t;

/* The outlets of two_areas(): the same seven in each area. */
enum { LIGHT, HEATER, AC, HUMID, DEHUMID, EXHAUST, FAN, PER_AREA };
static int at(int area, int role) { return area * PER_AREA + role; }

static int add(hv_climate_cfg_t *cfg, int area, int role, const char *name)
{
    int i = cfg->noutlets++;
    hv_outlet_cfg_t *o = &cfg->outlet[i];
    memset(o, 0, sizeof *o);
    strcpy(o->name, name);
    o->area = (uint8_t)area;
    hv_outlet_set_role(o, (uint8_t)role, cfg->area[area].phase);
    o->mode = HV_MODE_AUTO;
    return i;
}

static hv_climate_cfg_t two_areas(void)
{
    static const int roles[PER_AREA] = {HV_ROLE_LIGHT, HV_ROLE_HEATER, HV_ROLE_AC, HV_ROLE_HUMIDIFIER,
                                        HV_ROLE_DEHUMIDIFIER, HV_ROLE_EXHAUST, HV_ROLE_FAN};
    hv_climate_cfg_t cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.nareas = 2;
    cfg.area[0] = hv_area_new();
    strcpy(cfg.area[0].name, "Veg");
    cfg.area[0].enabled = true;
    cfg.area[1] = hv_area_new();
    strcpy(cfg.area[1].name, "Flower");
    cfg.area[1].enabled = true;
    hv_area_preset(&cfg, 1, HV_PHASE_FLOWER);
    for (int a = 0; a < 2; a++) {
        for (int r = 0; r < PER_AREA; r++) add(&cfg, a, roles[r], hv_role_name(roles[r]));
    }
    /* No fresh-air minutes unless a test wants them. */
    cfg.outlet[at(0, EXHAUST)].fresh_air_min = 0;
    cfg.outlet[at(1, EXHAUST)].fresh_air_min = 0;
    return cfg;
}

/* Both areas comfortable (inside every band), 10:00, compressors free to start. */
static void room_start(room_t *r, const hv_climate_cfg_t *cfg)
{
    memset(r, 0, sizeof *r);
    r->s.now_s = 1000;
    hv_climate_init(&r->c, cfg, 0);
    r->s.minute = 10 * 60;
    r->s.air[0] = (hv_air_reading_t){.ok = true, .temp_c10 = 250, .rh_x10 = 650, .co2_x10 = -1};
    r->s.air[1] = (hv_air_reading_t){.ok = true, .temp_c10 = 250, .rh_x10 = 520, .co2_x10 = -1};
    hv_climate_step(&r->c, &r->s);
}

static void tick(room_t *r, int seconds)
{
    for (int i = 0; i < seconds; i++) {
        r->s.now_s++;
        hv_climate_step(&r->c, &r->s);
    }
}

static bool on(const room_t *r, int outlet) { return hv_outlet_want(&r->c, outlet); }
static int why(const room_t *r, int outlet) { return r->c.rt[outlet].why; }
static void air(room_t *r, int area, int temp_c10, int rh_pct)
{
    r->s.air[area].temp_c10 = (int16_t)temp_c10;
    r->s.air[area].rh_x10 = (int16_t)(rh_pct * 10);
}

TEST(veg_and_flower_keep_their_own_light_schedules)
{
    hv_climate_cfg_t cfg = two_areas();   /* veg 06:00 for 18 h, flower 08:00 for 12 h */
    room_t r;
    room_start(&r, &cfg);
    struct { int minute; bool veg, flower; } t[] = {
        {5 * 60 + 59, false, false}, {6 * 60, true, false}, {8 * 60, true, true}, {19 * 60 + 59, true, true},
        {20 * 60, true, false}, {23 * 60 + 59, true, false}, {0, false, false}, {3 * 60, false, false},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        r.s.minute = (int16_t)t[i].minute;
        tick(&r, 1);
        CHECK_EQ(on(&r, at(0, LIGHT)), t[i].veg);
        CHECK_EQ(on(&r, at(1, LIGHT)), t[i].flower);
    }
}

TEST(every_light_in_an_area_keeps_the_areas_schedule)
{
    hv_climate_cfg_t cfg = two_areas();
    int bar2 = add(&cfg, 1, HV_ROLE_LIGHT, "Flower bar 2");
    cfg.area[1].light_on_min = 20 * 60;   /* 20:00 for 12 h: dark 08:00-20:00 */
    room_t r;
    room_start(&r, &cfg);
    int minutes[] = {20 * 60, 23 * 60, 0, 7 * 60 + 59, 8 * 60, 12 * 60, 19 * 60 + 59};
    bool want[] = {true, true, true, true, false, false, false};
    for (int i = 0; i < 7; i++) {
        r.s.minute = (int16_t)minutes[i];
        tick(&r, 1);
        CHECK_EQ(on(&r, at(1, LIGHT)), want[i]);
        CHECK_EQ(on(&r, bar2), want[i]);
    }
}

TEST(no_clock_keeps_flower_dark_but_24h_lights_stay_on)
{
    hv_climate_cfg_t cfg = two_areas();
    CHECK_EQ(hv_climate_sanitize(&cfg), false);
    cfg.area[0].light_min = 1440;          /* veg under lights around the clock */
    room_t r;
    room_start(&r, &cfg);
    r.s.minute = -1;
    tick(&r, 1);
    CHECK(on(&r, at(0, LIGHT)));
    CHECK(!on(&r, at(1, LIGHT)));
    CHECK_EQ(why(&r, at(1, LIGHT)), HV_WHY_NO_CLOCK);
}

TEST(heater_holds_its_setpoint_with_a_dead_band)
{
    hv_climate_cfg_t cfg = two_areas();    /* veg heater: day 25.0, band 1.0 */
    room_t r;
    room_start(&r, &cfg);
    int h = at(0, HEATER);
    air(&r, 0, 241, 65);
    tick(&r, 61);
    CHECK(!on(&r, h));                     /* 24.1: inside the band, no heat */
    air(&r, 0, 240, 65);
    tick(&r, 1);
    CHECK(on(&r, h));                      /* 24.0: setpoint - band */
    CHECK_EQ(why(&r, h), HV_WHY_TARGET);
    air(&r, 0, 249, 65);
    tick(&r, 120);
    CHECK(on(&r, h));                      /* still heating up to the setpoint */
    air(&r, 0, 250, 65);
    tick(&r, 1);
    CHECK(!on(&r, h));                     /* at the setpoint: off */
    air(&r, 0, 245, 65);
    tick(&r, 120);
    CHECK(!on(&r, h));                     /* back in the band: stays off */
    CHECK(!on(&r, at(1, HEATER)));         /* the other area is its own */
}

TEST(two_heaters_in_one_area_each_follow_their_own_setpoint)
{
    hv_climate_cfg_t cfg = two_areas();
    int backup = add(&cfg, 0, HV_ROLE_HEATER, "Veg backup heater");
    cfg.outlet[backup].day_set = 220;      /* only for a cold snap the main can't hold */
    room_t r;
    room_start(&r, &cfg);
    air(&r, 0, 235, 65);
    tick(&r, 61);
    CHECK(on(&r, at(0, HEATER)));
    CHECK(!on(&r, backup));
    air(&r, 0, 205, 65);
    tick(&r, 1);
    CHECK(on(&r, at(0, HEATER)) && on(&r, backup));
    air(&r, 0, 219, 65);
    tick(&r, 120);
    CHECK(on(&r, backup));                 /* still below its own setpoint */
    air(&r, 0, 220, 65);
    tick(&r, 1);
    CHECK(!on(&r, backup));
    CHECK(on(&r, at(0, HEATER)));          /* the main carries on to 25.0 */
}

TEST(day_and_night_setpoints_follow_the_lights)
{
    hv_climate_cfg_t cfg = two_areas();    /* flower heater day 24.0, night 20.0 */
    room_t r;
    room_start(&r, &cfg);
    air(&r, 1, 215, 50);
    tick(&r, 61);
    CHECK(on(&r, at(1, HEATER)));          /* day: 21.5 is cold */
    r.s.minute = 21 * 60;                  /* lights off at 20:00 */
    tick(&r, 61);
    CHECK(!on(&r, at(1, HEATER)));         /* night: 21.5 is above 20.0 */
    CHECK(!r.c.area_rt[1].day);
}

TEST(too_hot_turns_off_every_heater_at_once_even_one_on_by_hand)
{
    hv_climate_cfg_t cfg = two_areas();    /* veg too hot at 30.0 */
    int spare = add(&cfg, 0, HV_ROLE_HEATER, "Veg spare heater");
    cfg.outlet[spare].mode = HV_MODE_ON;
    cfg.outlet[at(0, FAN)].mode = HV_MODE_OFF;
    cfg.outlet[at(0, AC)].mode = HV_MODE_OFF;
    room_t r;
    room_start(&r, &cfg);
    air(&r, 0, 200, 65);
    tick(&r, 200);
    CHECK(on(&r, at(0, HEATER)) && on(&r, spare));
    CHECK_EQ(why(&r, spare), HV_WHY_HAND);
    CHECK(!on(&r, at(0, FAN)) && !on(&r, at(0, AC)));
    air(&r, 0, 300, 65);                   /* a stuck sensor reading low, then the truth */
    tick(&r, 1);
    CHECK(!on(&r, at(0, HEATER)));         /* no waiting out its minimum on time */
    CHECK(!on(&r, spare));
    CHECK_EQ(why(&r, spare), HV_WHY_TOO_HOT);
    CHECK(on(&r, at(0, EXHAUST)));
    CHECK(on(&r, at(0, FAN)));             /* set off by hand, on for the heat */
    CHECK(on(&r, at(0, AC)));              /* free to start: off far longer than its minimum */
    CHECK_EQ(why(&r, at(0, AC)), HV_WHY_TOO_HOT);
}

TEST(lights_cut_turns_off_everything_but_cooling_whatever_its_role)
{
    hv_climate_cfg_t cfg = two_areas();    /* veg: too hot 30.0, lights cut 33.0 */
    int lamp = add(&cfg, 0, HV_ROLE_LIGHT, "Veg side lamp");
    int mystery = add(&cfg, 0, HV_ROLE_OTHER, "Veg mat");
    cfg.outlet[lamp].mode = HV_MODE_ON;
    cfg.outlet[mystery].mode = HV_MODE_ON;
    room_t r;
    room_start(&r, &cfg);
    CHECK(on(&r, at(0, LIGHT)) && on(&r, lamp) && on(&r, mystery));
    air(&r, 0, 330, 65);
    tick(&r, 1);
    CHECK(!on(&r, at(0, LIGHT)) && !on(&r, lamp) && !on(&r, mystery));
    CHECK_EQ(why(&r, mystery), HV_WHY_TOO_HOT);
    CHECK(on(&r, at(0, EXHAUST)) && on(&r, at(0, FAN)));
    CHECK(on(&r, at(1, LIGHT)));           /* the other area keeps its day */
    air(&r, 0, 250, 65);                   /* cools at once */
    tick(&r, HV_LIGHTS_CUT_HOLD_S - 2);
    CHECK(!on(&r, at(0, LIGHT)) && !on(&r, lamp));   /* held off: no flicker on a hot lamp */
    tick(&r, 3);
    CHECK(on(&r, at(0, LIGHT)) && on(&r, lamp) && on(&r, mystery));
    air(&r, 0, 330, 65);
    tick(&r, 1);
    air(&r, 0, 305, 65);                   /* still above too hot */
    tick(&r, HV_LIGHTS_CUT_HOLD_S + 60);
    CHECK(!on(&r, at(0, LIGHT)));
}

TEST(lost_air_reading_fails_safe_but_a_few_bad_reads_change_nothing)
{
    hv_climate_cfg_t cfg = two_areas();
    room_t r;
    room_start(&r, &cfg);
    air(&r, 0, 200, 40);                   /* cold and dry: heater and humidifier on */
    tick(&r, 200);
    CHECK(on(&r, at(0, HEATER)) && on(&r, at(0, HUMID)));
    r.s.air[0].age_s = HV_AIR_MAX_AGE_S;   /* a few failed reads: the last good one stands */
    tick(&r, 1);
    CHECK(on(&r, at(0, HEATER)) && on(&r, at(0, HUMID)));
    r.s.air[0].age_s = HV_AIR_MAX_AGE_S + 1;   /* now too old to trust */
    tick(&r, 1);
    CHECK(!on(&r, at(0, HEATER)) && !on(&r, at(0, HUMID)));
    CHECK(!on(&r, at(0, AC)) && !on(&r, at(0, DEHUMID)));
    CHECK(on(&r, at(0, EXHAUST)) && on(&r, at(0, FAN)));
    CHECK(on(&r, at(0, LIGHT)));           /* plants keep their day */
    CHECK_EQ(why(&r, at(0, HEATER)), HV_WHY_NO_AIR);
    CHECK(on(&r, at(1, LIGHT)) && why(&r, at(1, EXHAUST)) != HV_WHY_NO_AIR);
    r.s.air[1].ok = false;                 /* a sensor never read since boot */
    tick(&r, 1);
    CHECK_EQ(why(&r, at(1, EXHAUST)), HV_WHY_NO_AIR);
    /* A heater on by hand still can't run blind. */
    CHECK_EQ(hv_outlet_set(&r.c, at(1, HEATER), "mode", HV_MODE_ON), HV_OK);
    tick(&r, 1);
    CHECK(!on(&r, at(1, HEATER)));
}

TEST(compressors_wait_out_their_off_time_even_at_boot)
{
    hv_climate_cfg_t cfg = two_areas();    /* veg AC 28.0, band 1.0 */
    room_t r;
    memset(&r, 0, sizeof r);
    hv_climate_init(&r.c, &cfg, 5000);     /* the power just came back */
    r.s.now_s = 5000;
    r.s.minute = 600;
    r.s.air[0] = (hv_air_reading_t){.ok = true, .temp_c10 = 295, .rh_x10 = 650, .co2_x10 = -1};
    r.s.air[1] = (hv_air_reading_t){.ok = true, .temp_c10 = 250, .rh_x10 = 520, .co2_x10 = -1};
    hv_climate_step(&r.c, &r.s);
    int ac = at(0, AC);
    CHECK(!on(&r, ac));
    CHECK_EQ(why(&r, ac), HV_WHY_MIN_TIME);
    tick(&r, HV_COMPRESSOR_MIN_OFF_S - 2);
    CHECK(!on(&r, ac));
    tick(&r, 2);
    CHECK(on(&r, ac));
    air(&r, 0, 270, 65);                   /* cooled past its setpoint at once */
    tick(&r, 10);
    CHECK(on(&r, ac));                     /* minimum on time */
    tick(&r, HV_COMPRESSOR_MIN_ON_S);
    CHECK(!on(&r, ac));
    air(&r, 0, 295, 65);
    tick(&r, 5);
    CHECK(!on(&r, ac));                    /* off time again before a restart */
}

TEST(no_heater_starts_while_any_ac_in_its_area_is_on)
{
    hv_climate_cfg_t cfg = two_areas();
    int ac2 = add(&cfg, 0, HV_ROLE_AC, "Veg portable AC");
    cfg.outlet[ac2].day_set = 260;         /* the second AC comes on sooner */
    room_t r;
    room_start(&r, &cfg);
    air(&r, 0, 275, 65);
    tick(&r, 1);
    CHECK(on(&r, ac2) && !on(&r, at(0, AC)));
    air(&r, 0, 200, 65);                   /* a cold draught: wants heat, the AC held on by its minimum */
    tick(&r, 1);
    CHECK(on(&r, ac2));
    CHECK(!on(&r, at(0, HEATER)));
    CHECK_EQ(why(&r, at(0, HEATER)), HV_WHY_INTERLOCK);
    CHECK(on(&r, at(1, LIGHT)));
    tick(&r, HV_COMPRESSOR_MIN_ON_S);
    CHECK(!on(&r, ac2));
    CHECK(on(&r, at(0, HEATER)));
    /* And the other way: a heater held on stops an AC from starting. */
    air(&r, 0, 249, 65);
    tick(&r, HV_HEATER_MIN_S + HV_COMPRESSOR_MIN_OFF_S);
    CHECK(on(&r, at(0, HEATER)));
    air(&r, 0, 300, 65);                   /* too hot: heater off at once, AC may start */
    tick(&r, 1);
    CHECK(!on(&r, at(0, HEATER)));
    CHECK(on(&r, at(0, AC)) && on(&r, ac2));
}

TEST(humidity_devices_never_fight_and_stop_at_the_limit)
{
    hv_climate_cfg_t cfg = two_areas();    /* flower humidifier 50 band 5, too humid at 65 */
    room_t r;
    room_start(&r, &cfg);
    int h = at(1, HUMID), d = at(1, DEHUMID);
    air(&r, 1, 250, 44);
    tick(&r, 200);
    CHECK(on(&r, h));
    CHECK(!on(&r, d));
    air(&r, 1, 250, 65);                   /* a burst of humidity */
    tick(&r, 1);
    CHECK(!on(&r, h));                     /* at once */
    CHECK_EQ(why(&r, h), HV_WHY_TOO_HUMID);
    CHECK(on(&r, at(1, EXHAUST)));
    tick(&r, HV_COMPRESSOR_MIN_OFF_S);
    CHECK(on(&r, d));
    air(&r, 1, 250, 40);                   /* overshoots dry: the humidifier waits for the dehumidifier */
    tick(&r, 1);
    CHECK(!(on(&r, h) && on(&r, d)));
    CHECK(!on(&r, h));
    CHECK_EQ(why(&r, h), HV_WHY_INTERLOCK);
}

TEST(leak_or_stop_turns_off_heaters_and_humidifiers_but_not_the_lights)
{
    hv_climate_cfg_t cfg = two_areas();
    room_t r;
    room_start(&r, &cfg);
    air(&r, 0, 200, 40);
    tick(&r, 200);
    CHECK(on(&r, at(0, HEATER)) && on(&r, at(0, HUMID)));
    r.s.leak = true;
    tick(&r, 1);
    CHECK(!on(&r, at(0, HEATER)) && !on(&r, at(0, HUMID)));
    CHECK_EQ(why(&r, at(0, HUMID)), HV_WHY_LEAK);
    CHECK(on(&r, at(0, LIGHT)));
    r.s.leak = false;
    r.s.stopped = true;
    CHECK_EQ(hv_outlet_set(&r.c, at(0, HUMID), "mode", HV_MODE_ON), HV_OK);
    tick(&r, 200);
    CHECK(!on(&r, at(0, HEATER)) && !on(&r, at(0, HUMID)));   /* by hand too */
    CHECK_EQ(why(&r, at(0, HEATER)), HV_WHY_STOPPED);
    CHECK(on(&r, at(0, LIGHT)) && on(&r, at(0, FAN)));
}

TEST(exhaust_follows_its_own_reading)
{
    hv_climate_cfg_t cfg = two_areas();
    room_t r;
    room_start(&r, &cfg);
    int veg = at(0, EXHAUST), flo = at(1, EXHAUST);
    CHECK_EQ(hv_outlet_set(&r.c, veg, "reading", HV_READ_CO2), HV_OK);   /* 1200 ppm, band 100 */
    CHECK_EQ(r.c.cfg.outlet[veg].day_set, 12000);
    CHECK_EQ(hv_outlet_set(&r.c, veg, "fresh_air_min", 0), HV_OK);
    CHECK_EQ(hv_outlet_set(&r.c, flo, "reading", HV_READ_RH), HV_OK);
    CHECK_EQ(hv_outlet_set(&r.c, flo, "day_set", 580), HV_OK);           /* 58 %, band 5 */
    CHECK_EQ(hv_outlet_set(&r.c, at(1, DEHUMID), "mode", HV_MODE_OFF), HV_OK);
    tick(&r, 60);
    CHECK(!on(&r, veg));                   /* no CO2 sensor: nothing to follow */
    r.s.air[0].co2_x10 = 13000;
    air(&r, 1, 250, 63);
    tick(&r, 1);
    CHECK(on(&r, veg));
    CHECK_EQ(why(&r, veg), HV_WHY_TARGET);
    CHECK(on(&r, flo));
    r.s.air[0].co2_x10 = 12050;
    tick(&r, HV_EXHAUST_MIN_S + 1);
    CHECK(on(&r, veg));                    /* back inside the band, not yet at the setpoint */
    r.s.air[0].co2_x10 = 11900;
    air(&r, 1, 250, 57);
    tick(&r, 1);
    CHECK(!on(&r, veg));
    CHECK(!on(&r, flo));
    air(&r, 1, 280, 57);                   /* warm, but this exhaust follows humidity */
    tick(&r, 60);
    CHECK(!on(&r, flo));
}

TEST(fresh_air_runs_the_first_minutes_of_every_hour)
{
    hv_climate_cfg_t cfg = two_areas();
    cfg.outlet[at(0, EXHAUST)].fresh_air_min = 10;
    room_t r;
    room_start(&r, &cfg);
    r.s.minute = 14 * 60 + 9;
    tick(&r, 31);
    CHECK(on(&r, at(0, EXHAUST)));
    CHECK_EQ(why(&r, at(0, EXHAUST)), HV_WHY_FRESH_AIR);
    CHECK(!on(&r, at(1, EXHAUST)));
    r.s.minute = 14 * 60 + 10;
    tick(&r, 31);
    CHECK(!on(&r, at(0, EXHAUST)));
}

TEST(fan_modes)
{
    hv_climate_cfg_t cfg = two_areas();
    cfg.outlet[at(0, FAN)].fan_mode = HV_FAN_WITH_LIGHTS;
    hv_outlet_cfg_t *f = &cfg.outlet[at(1, FAN)];
    f->fan_mode = HV_FAN_CYCLE;
    f->fan_on_min = 5;
    f->fan_off_min = 10;
    room_t r;
    room_start(&r, &cfg);
    r.s.now_s = 3000 * 60;                 /* start of a cycle */
    tick(&r, 1);
    CHECK(on(&r, at(0, FAN)));
    CHECK(on(&r, at(1, FAN)));
    tick(&r, 5 * 60);
    CHECK(!on(&r, at(1, FAN)));
    tick(&r, 10 * 60);
    CHECK(on(&r, at(1, FAN)));
    r.s.minute = 2 * 60;                   /* veg dark */
    tick(&r, 1);
    CHECK(!on(&r, at(0, FAN)));
    air(&r, 0, 300, 60);                   /* too hot at night: fans on anyway */
    tick(&r, 1);
    CHECK(on(&r, at(0, FAN)));
}

TEST(hand_modes_and_other_outlets)
{
    hv_climate_cfg_t cfg = two_areas();
    int pump = add(&cfg, 1, HV_ROLE_OTHER, "Flower circulation pump");
    room_t r;
    room_start(&r, &cfg);
    tick(&r, 10);
    CHECK(!on(&r, pump));                  /* other: never in auto */
    CHECK_EQ(hv_outlet_set(&r.c, pump, "mode", HV_MODE_ON), HV_OK);
    CHECK_EQ(hv_outlet_set(&r.c, at(1, LIGHT), "mode", HV_MODE_OFF), HV_OK);
    tick(&r, 1);
    CHECK(on(&r, pump));
    CHECK(!on(&r, at(1, LIGHT)));          /* in its day, held off by hand */
    CHECK_EQ(why(&r, at(1, LIGHT)), HV_WHY_HAND);
    CHECK_EQ(hv_outlet_set(&r.c, at(1, AC), "mode", HV_MODE_ON), HV_OK);
    tick(&r, 1);
    CHECK(on(&r, at(1, AC)));              /* 25.0 is under its setpoint, but on by hand */
    tick(&r, 30);
    CHECK_EQ(hv_outlet_set(&r.c, at(1, AC), "mode", HV_MODE_AUTO), HV_OK);
    tick(&r, 1);
    CHECK(on(&r, at(1, AC)));              /* auto, but held by its minimum on time */
    CHECK_EQ(why(&r, at(1, AC)), HV_WHY_MIN_TIME);
    tick(&r, HV_COMPRESSOR_MIN_ON_S);
    CHECK(!on(&r, at(1, AC)));
}

TEST(an_area_switched_off_holds_every_outlet_off_even_by_hand)
{
    hv_climate_cfg_t cfg = two_areas();
    cfg.area[0].enabled = false;
    cfg.outlet[at(0, LIGHT)].mode = HV_MODE_ON;
    room_t r;
    room_start(&r, &cfg);
    air(&r, 0, 150, 30);
    tick(&r, 400);
    for (int i = 0; i < PER_AREA; i++) {
        CHECK(!on(&r, at(0, i)));
        CHECK_EQ(why(&r, at(0, i)), HV_WHY_AREA_OFF);
    }
    CHECK(on(&r, at(1, LIGHT)));
}

TEST(outlet_settings_are_its_own_and_refused_past_the_limits)
{
    hv_climate_cfg_t cfg = two_areas();
    room_t r;
    room_start(&r, &cfg);
    int h = at(0, HEATER);
    CHECK_EQ(hv_outlet_set(&r.c, h, "day_set", 260), HV_OK);
    CHECK_EQ(r.c.cfg.outlet[h].day_set, 260);
    CHECK_EQ(r.c.cfg.outlet[at(1, HEATER)].day_set, 240);   /* flower untouched */
    /* a heater set to heat into its area's too-hot limit (veg 30.0) */
    CHECK_EQ(hv_outlet_set(&r.c, h, "day_set", 300), HV_R_OVER_LIMIT);
    CHECK_EQ(r.c.cfg.outlet[h].day_set, 260);
    CHECK_EQ(hv_outlet_set(&r.c, at(0, HUMID), "night_set", 800), HV_R_OVER_LIMIT);   /* veg too humid at 80 */
    CHECK_EQ(hv_outlet_set(&r.c, h, "band", HV_BAND_TEMP_MAX + 1), HV_R_OVER_LIMIT);
    CHECK_EQ(hv_outlet_set(&r.c, h, "day_set", HV_SET_TEMP_MIN - 1), HV_R_OVER_LIMIT);
    CHECK_EQ(hv_outlet_set(&r.c, h, "reading", HV_READ_CO2), HV_R_BAD_ARGS);   /* a heater follows temperature */
    CHECK_EQ(hv_outlet_set(&r.c, h, "reading", HV_READ_TEMP), HV_OK);
    CHECK_EQ(hv_outlet_set(&r.c, h, "pump", 1), HV_R_BAD_ARGS);
    CHECK_EQ(hv_outlet_set(&r.c, h, "watts_min", 900), HV_OK);
    CHECK_EQ(hv_outlet_set(&r.c, h, "watts_max", 800), HV_R_OVER_LIMIT);   /* below its own minimum */
    CHECK_EQ(hv_outlet_set(&r.c, h, "max_on_min", HV_ON_ALARM_MAX_MIN + 1), HV_R_OVER_LIMIT);
    CHECK_EQ(hv_outlet_set(&r.c, r.c.cfg.noutlets, "mode", 0), HV_R_BAD_ARGS);
    /* An area's limit can't move under a heater that's running... */
    CHECK_EQ(hv_area_set(&r.c, 0, "max_temp_c10", 260), HV_R_OVER_LIMIT);
    CHECK_EQ(hv_area_set(&r.c, 0, "max_temp_c10", 270), HV_OK);
    /* ...but can once that heater is off by hand. */
    CHECK_EQ(hv_outlet_set(&r.c, h, "mode", HV_MODE_OFF), HV_OK);
    CHECK_EQ(hv_area_set(&r.c, 0, "max_temp_c10", 260), HV_OK);
    CHECK_EQ(hv_outlet_set(&r.c, h, "mode", HV_MODE_AUTO), HV_R_OVER_LIMIT);
    /* A role change loads that role's values and keeps the hand setting. */
    CHECK_EQ(hv_outlet_set(&r.c, h, "role", HV_ROLE_DEHUMIDIFIER), HV_OK);
    CHECK_EQ(r.c.cfg.outlet[h].mode, HV_MODE_OFF);
    CHECK_EQ(r.c.cfg.outlet[h].reading, HV_READ_RH);
    CHECK_EQ(r.c.cfg.outlet[h].day_set, 700);
    CHECK_EQ(hv_outlet_set(&r.c, h, "role", HV_ROLES), HV_R_OVER_LIMIT);
    CHECK_EQ(hv_outlet_set_name(&r.c, h, "Veg \"dehu\""), HV_R_BAD_ARGS);
    CHECK_EQ(hv_outlet_set_name(&r.c, h, "Veg dehu"), HV_OK);
    /* Area settings. */
    CHECK_EQ(hv_area_set(&r.c, 0, "lights_cut_c10", 250), HV_R_OVER_LIMIT);   /* below too hot */
    CHECK_EQ(hv_area_set(&r.c, 0, "light_on_min", 1440), HV_R_OVER_LIMIT);
    CHECK_EQ(hv_area_set(&r.c, 0, "on", 2), HV_R_BAD_ARGS);
    CHECK_EQ(hv_area_set(&r.c, 2, "on", 1), HV_R_BAD_ARGS);
    CHECK_EQ(hv_area_set_name(&r.c, 1, "Tent B"), HV_OK);
}

TEST(a_phase_preset_loads_the_area_and_its_outlets_but_keeps_hand_settings)
{
    hv_climate_cfg_t cfg = two_areas();
    cfg.outlet[at(0, LIGHT)].mode = HV_MODE_OFF;
    cfg.outlet[at(0, FAN)].fan_mode = HV_FAN_CYCLE;
    room_t r;
    room_start(&r, &cfg);
    CHECK_EQ(hv_area_load_preset(&r.c, 0, HV_PHASE_FLOWER), HV_OK);
    CHECK_EQ(r.c.cfg.area[0].light_min, 12 * 60);
    CHECK_EQ(r.c.cfg.area[0].phase, HV_PHASE_FLOWER);
    CHECK_EQ(r.c.cfg.outlet[at(0, HEATER)].day_set, 240);
    CHECK_EQ(r.c.cfg.outlet[at(0, DEHUMID)].day_set, 550);
    CHECK_EQ(r.c.cfg.outlet[at(0, LIGHT)].mode, HV_MODE_OFF);
    CHECK_EQ(r.c.cfg.outlet[at(0, FAN)].fan_mode, HV_FAN_CYCLE);
    CHECK_EQ(hv_area_load_preset(&r.c, 0, HV_PHASES), HV_R_BAD_ARGS);
    CHECK_EQ(hv_climate_sanitize(&r.c.cfg), false);   /* what it loaded is consistent */
}

TEST(contradicting_settings_from_flash_turn_the_outlet_off)
{
    hv_climate_cfg_t cfg = two_areas();
    cfg.outlet[at(0, HEATER)].day_set = 300;      /* at its area's own too-hot limit */
    cfg.outlet[at(1, AC)].band = 999;             /* past the hard limit: clamped */
    cfg.outlet[at(1, HUMID)].reading = HV_READ_CO2;   /* a humidifier can't follow CO2 */
    cfg.outlet[at(1, FAN)].area = 7;              /* no such area */
    cfg.area[1].max_temp_c10 = 999;
    cfg.area[1].lights_cut_c10 = 400;
    cfg.nareas = 9;
    cfg.noutlets = 99;
    CHECK(hv_climate_sanitize(&cfg));
    CHECK_EQ(cfg.nareas, HV_AREAS_MAX);
    CHECK_EQ(cfg.noutlets, HV_OUTLETS_MAX);
    CHECK_EQ(cfg.outlet[at(0, HEATER)].mode, HV_MODE_OFF);
    CHECK_EQ(cfg.outlet[at(0, LIGHT)].mode, HV_MODE_AUTO);
    CHECK_EQ(cfg.outlet[at(1, AC)].band, HV_BAND_TEMP_MAX);
    CHECK_EQ(cfg.outlet[at(1, HUMID)].reading, HV_READ_RH);
    CHECK_EQ(cfg.outlet[at(1, FAN)].mode, HV_MODE_OFF);
    CHECK(cfg.area[1].enabled);
    CHECK_EQ(cfg.area[1].max_temp_c10, HV_MAX_TEMP_MAX_C10);
    CHECK_EQ(hv_climate_sanitize(&cfg), false);
    /* Every role's starting values fit every phase. */
    for (int p = 0; p < HV_PHASES; p++) {
        hv_climate_cfg_t one;
        memset(&one, 0, sizeof one);
        one.nareas = 1;
        one.area[0] = hv_area_new();
        one.area[0].enabled = true;
        for (int role = 0; role < HV_ROLES; role++) add(&one, 0, role, "x");
        one.outlet[one.noutlets] = one.outlet[HV_ROLE_EXHAUST];
        one.outlet[one.noutlets++].reading = HV_READ_RH;
        one.outlet[one.noutlets] = one.outlet[HV_ROLE_EXHAUST];
        one.outlet[one.noutlets++].reading = HV_READ_CO2;
        hv_area_preset(&one, 0, (uint8_t)p);
        CHECK_EQ(hv_climate_sanitize(&one), false);
        CHECK(one.area[0].enabled);
        for (int i = 0; i < one.noutlets; i++) CHECK_EQ(one.outlet[i].mode, HV_MODE_AUTO);
    }
}

TEST(outlet_alarms)
{
    hv_climate_cfg_t cfg = two_areas();
    hv_outlet_cfg_t *h = &cfg.outlet[at(0, HEATER)];
    h->watts_min = 500;
    h->watts_max = 1600;
    h->max_on_min = 30;
    room_t r;
    room_start(&r, &cfg);
    int i = at(0, HEATER);
    CHECK_EQ(hv_outlet_alarms(&r.c, i, 0.0f, r.s.now_s), 0);        /* off: no power expected */
    air(&r, 0, 200, 65);
    tick(&r, 1);
    CHECK(on(&r, i));
    CHECK_EQ(hv_outlet_alarms(&r.c, i, 0.0f, r.s.now_s), 0);        /* just switched: a heater can take a moment */
    tick(&r, HV_NO_POWER_GRACE_S);
    CHECK_EQ(hv_outlet_alarms(&r.c, i, 0.0f, r.s.now_s), HV_ALARM_NO_POWER);   /* tripped or unplugged */
    CHECK_EQ(hv_outlet_alarms(&r.c, i, 1500.0f, r.s.now_s), 0);
    CHECK_EQ(hv_outlet_alarms(&r.c, i, NAN, r.s.now_s), 0);         /* a plug that doesn't measure */
    CHECK_EQ(hv_outlet_alarms(&r.c, i, 1700.0f, r.s.now_s), HV_ALARM_OVER_POWER);
    tick(&r, 30 * 60);
    CHECK(on(&r, i));                      /* the room never warms: still heating */
    CHECK_EQ(hv_outlet_alarms(&r.c, i, 1500.0f, r.s.now_s), HV_ALARM_ON_TOO_LONG);
    air(&r, 0, 250, 65);
    tick(&r, 1);
    CHECK_EQ(hv_outlet_alarms(&r.c, i, 0.0f, r.s.now_s), 0);        /* off again: clears */
    CHECK_EQ(hv_outlet_alarms(&r.c, at(0, LIGHT), 0.0f, r.s.now_s), 0);   /* no alarm set */
}

/* Random readings, clock jumps and hand settings: the rules above hold at
 * every step, whatever the settings walk into. */
TEST(safety_rules_hold_under_random_weather)
{
    srand(7);
    hv_climate_cfg_t cfg = two_areas();
    for (int a = 0; a < 2; a++) {
        add(&cfg, a, HV_ROLE_HEATER, "h2");
        int ac2 = add(&cfg, a, HV_ROLE_AC, "ac2");
        cfg.outlet[ac2].day_set = 260;
        add(&cfg, a, HV_ROLE_HUMIDIFIER, "u2");
        add(&cfg, a, HV_ROLE_DEHUMIDIFIER, "d2");
        add(&cfg, a, HV_ROLE_LIGHT, "l2");
    }
    room_t r;
    room_start(&r, &cfg);
    int n = r.c.cfg.noutlets;
    uint32_t off_at[HV_OUTLETS_MAX] = {0};
    bool was[HV_OUTLETS_MAX] = {false};
    int heater_hot = 0, humid_wet = 0, both_t = 0, both_rh = 0, fast_restart = 0, cut_on = 0, blind = 0;
    int ac_ever = 0, cut_ever = 0;
    for (int step = 0; step < 200000; step++) {
        for (int a = 0; a < 2; a++) {
            if (rand() % 20 == 0) air(&r, a, 150 + rand() % 220, 20 + rand() % 80);
            r.s.air[a].ok = rand() % 2000 != 0;
            r.s.air[a].age_s = rand() % 40 ? 0 : r.s.air[a].age_s + 1 + rand() % 20;
        }
        if (rand() % 500 == 0) r.s.minute = (int16_t)(rand() % 1441 - 1);
        if (rand() % 300 == 0) hv_outlet_set(&r.c, rand() % n, "mode", rand() % HV_MODES);
        if (rand() % 2000 == 0) hv_area_set(&r.c, rand() % 2, "on", rand() % 2);
        r.s.leak = rand() % 1000 == 0;
        tick(&r, 1);
        for (int i = 0; i < n; i++) {
            const hv_outlet_cfg_t *o = &r.c.cfg.outlet[i];
            const hv_area_cfg_t *ac = &r.c.cfg.area[o->area];
            const hv_air_reading_t *ai = &r.s.air[o->area];
            bool fresh = ai->ok && ai->age_s <= HV_AIR_MAX_AGE_S, now = on(&r, i);
            if (o->role == HV_ROLE_HEATER && now && fresh && ai->temp_c10 >= ac->max_temp_c10) heater_hot++;
            if (o->role == HV_ROLE_HUMIDIFIER && now && fresh && ai->rh_x10 >= ac->max_rh * 10) humid_wet++;
            if ((o->role == HV_ROLE_HEATER || o->role == HV_ROLE_HUMIDIFIER) && now && !fresh) blind++;
            bool cooling = o->role == HV_ROLE_AC || o->role == HV_ROLE_EXHAUST || o->role == HV_ROLE_FAN ||
                           o->role == HV_ROLE_DEHUMIDIFIER;
            if (r.c.area_rt[o->area].heat_cut && now && !cooling) cut_on++;
            cut_ever += r.c.area_rt[o->area].heat_cut;
            for (int j = 0; j < n; j++) {
                const hv_outlet_cfg_t *p = &r.c.cfg.outlet[j];
                if (p->area != o->area || !now || !on(&r, j)) continue;
                if (o->role == HV_ROLE_HEATER && p->role == HV_ROLE_AC) both_t++;
                if (o->role == HV_ROLE_HUMIDIFIER && p->role == HV_ROLE_DEHUMIDIFIER) both_rh++;
            }
            if (o->role == HV_ROLE_AC || o->role == HV_ROLE_DEHUMIDIFIER) {
                if (was[i] && !now) off_at[i] = r.s.now_s;
                if (!was[i] && now && off_at[i] && r.s.now_s - off_at[i] < HV_COMPRESSOR_MIN_OFF_S) fast_restart++;
                ac_ever += now;
            }
            was[i] = now;
        }
    }
    CHECK_EQ(heater_hot, 0);
    CHECK_EQ(humid_wet, 0);
    CHECK_EQ(blind, 0);
    CHECK_EQ(both_t, 0);
    CHECK_EQ(both_rh, 0);
    CHECK_EQ(fast_restart, 0);
    CHECK_EQ(cut_on, 0);
    CHECK(ac_ever > 0);                    /* the walk did reach the compressors */
    CHECK(cut_ever > 0);                   /* and the lights cut */
}

int main(void)
{
    RUN(veg_and_flower_keep_their_own_light_schedules);
    RUN(every_light_in_an_area_keeps_the_areas_schedule);
    RUN(no_clock_keeps_flower_dark_but_24h_lights_stay_on);
    RUN(heater_holds_its_setpoint_with_a_dead_band);
    RUN(two_heaters_in_one_area_each_follow_their_own_setpoint);
    RUN(day_and_night_setpoints_follow_the_lights);
    RUN(too_hot_turns_off_every_heater_at_once_even_one_on_by_hand);
    RUN(lights_cut_turns_off_everything_but_cooling_whatever_its_role);
    RUN(lost_air_reading_fails_safe_but_a_few_bad_reads_change_nothing);
    RUN(compressors_wait_out_their_off_time_even_at_boot);
    RUN(no_heater_starts_while_any_ac_in_its_area_is_on);
    RUN(humidity_devices_never_fight_and_stop_at_the_limit);
    RUN(leak_or_stop_turns_off_heaters_and_humidifiers_but_not_the_lights);
    RUN(exhaust_follows_its_own_reading);
    RUN(fresh_air_runs_the_first_minutes_of_every_hour);
    RUN(fan_modes);
    RUN(hand_modes_and_other_outlets);
    RUN(an_area_switched_off_holds_every_outlet_off_even_by_hand);
    RUN(outlet_settings_are_its_own_and_refused_past_the_limits);
    RUN(a_phase_preset_loads_the_area_and_its_outlets_but_keeps_hand_settings);
    RUN(contradicting_settings_from_flash_turn_the_outlet_off);
    RUN(outlet_alarms);
    RUN(safety_rules_hold_under_random_weather);
    return DONE();
}
