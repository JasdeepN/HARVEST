/* Behaviour tests for the grow-area climate. Each one is a way a real grow
 * could get hurt (a cooked tent, a broken dark period in flower, a heater
 * fighting the AC, a compressor cycled to death, a humidifier left running
 * into a leak) and checks the board doesn't let it happen. */
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "hv_climate.h"

#define ALL_DEVS ((1u << HV_DEVS) - 1)

typedef struct {
    hv_climate_t   c;
    hv_clim_snap_t s;
} room_t;

static hv_climate_cfg_t two_areas(void)
{
    hv_climate_cfg_t cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.nareas = 2;
    cfg.area[0] = hv_area_new();
    strcpy(cfg.area[0].name, "Veg");
    hv_area_preset(&cfg.area[0], HV_PHASE_VEG);
    cfg.area[0].enabled = true;
    cfg.area[0].fitted = ALL_DEVS;
    cfg.area[1] = hv_area_new();
    strcpy(cfg.area[1].name, "Flower");
    hv_area_preset(&cfg.area[1], HV_PHASE_FLOWER);
    cfg.area[1].enabled = true;
    cfg.area[1].fitted = ALL_DEVS;
    return cfg;
}

/* Both areas comfortable (at their day targets), 10:00, compressors free to start. */
static void room_start(room_t *r, const hv_climate_cfg_t *cfg)
{
    memset(r, 0, sizeof *r);
    r->s.now_s = 1000;
    hv_climate_init(&r->c, cfg, 0);
    r->s.minute = 10 * 60;
    for (int a = 0; a < HV_AREAS_MAX; a++) {
        r->s.air[a] = (hv_air_reading_t){.ok = true, .temp_c10 = cfg->area[a].day_temp_c10,
                                         .rh_x10 = (int16_t)(cfg->area[a].day_rh * 10), .age_s = 0};
    }
    hv_climate_step(&r->c, &r->s);
}

static void tick(room_t *r, int seconds)
{
    for (int i = 0; i < seconds; i++) {
        r->s.now_s++;
        hv_climate_step(&r->c, &r->s);
    }
}

static bool on(const room_t *r, int area, int dev) { return hv_climate_want(&r->c, area, dev); }
static int why(const room_t *r, int area, int dev) { return r->c.rt[area].dev[dev].why; }
static void air(room_t *r, int area, int temp_c10, int rh_pct) { r->s.air[area].temp_c10 = (int16_t)temp_c10; r->s.air[area].rh_x10 = (int16_t)(rh_pct * 10); }

TEST(veg_and_flower_keep_their_own_light_schedules)
{
    hv_climate_cfg_t cfg = two_areas();   /* veg 06:00 for 18 h, flower 08:00 for 12 h */
    room_t r;
    room_start(&r, &cfg);
    struct { int minute; bool veg, flower; } at[] = {
        {5 * 60 + 59, false, false}, {6 * 60, true, false}, {8 * 60, true, true}, {19 * 60 + 59, true, true},
        {20 * 60, true, false}, {23 * 60 + 59, true, false}, {0, false, false}, {3 * 60, false, false},
    };
    for (size_t i = 0; i < sizeof at / sizeof at[0]; i++) {
        r.s.minute = (int16_t)at[i].minute;
        tick(&r, 1);
        CHECK_EQ(on(&r, 0, HV_DEV_LIGHT), at[i].veg);
        CHECK_EQ(on(&r, 1, HV_DEV_LIGHT), at[i].flower);
    }
}

TEST(a_schedule_across_midnight_keeps_its_dark_hours)
{
    hv_climate_cfg_t cfg = two_areas();
    cfg.area[1].light_on_min = 20 * 60;   /* 20:00 for 12 h: dark 08:00-20:00 */
    room_t r;
    room_start(&r, &cfg);
    int minutes[] = {20 * 60, 23 * 60, 0, 7 * 60 + 59, 8 * 60, 12 * 60, 19 * 60 + 59};
    bool want[] = {true, true, true, true, false, false, false};
    for (int i = 0; i < 7; i++) {
        r.s.minute = (int16_t)minutes[i];
        tick(&r, 1);
        CHECK_EQ(on(&r, 1, HV_DEV_LIGHT), want[i]);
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
    CHECK(on(&r, 0, HV_DEV_LIGHT));
    CHECK(!on(&r, 1, HV_DEV_LIGHT));
    CHECK_EQ(why(&r, 1, HV_DEV_LIGHT), HV_WHY_NO_CLOCK);
}

TEST(heater_holds_the_target_with_a_dead_band)
{
    hv_climate_cfg_t cfg = two_areas();    /* veg day 25.0 C, band 1.0 */
    room_t r;
    room_start(&r, &cfg);
    air(&r, 0, 241, 65);
    tick(&r, 61);
    CHECK(!on(&r, 0, HV_DEV_HEATER));      /* 24.1: inside the band, no heat */
    air(&r, 0, 240, 65);
    tick(&r, 1);
    CHECK(on(&r, 0, HV_DEV_HEATER));       /* 24.0: target - band */
    air(&r, 0, 249, 65);
    tick(&r, 120);
    CHECK(on(&r, 0, HV_DEV_HEATER));       /* still heating up to the target */
    air(&r, 0, 250, 65);
    tick(&r, 1);
    CHECK(!on(&r, 0, HV_DEV_HEATER));      /* at target: off */
    air(&r, 0, 245, 65);
    tick(&r, 120);
    CHECK(!on(&r, 0, HV_DEV_HEATER));      /* back in the band: stays off */
    CHECK(!on(&r, 1, HV_DEV_HEATER));      /* the other area is its own */
}

TEST(day_and_night_targets_follow_the_lights)
{
    hv_climate_cfg_t cfg = two_areas();    /* flower day 24.0, night 20.0 */
    room_t r;
    room_start(&r, &cfg);
    air(&r, 1, 215, 50);
    tick(&r, 61);
    CHECK(on(&r, 1, HV_DEV_HEATER));       /* day: 21.5 is cold */
    CHECK_EQ(r.c.rt[1].target_temp_c10, 240);
    r.s.minute = 21 * 60;                  /* lights off at 20:00 */
    tick(&r, 61);
    CHECK_EQ(r.c.rt[1].target_temp_c10, 200);
    CHECK(!on(&r, 1, HV_DEV_HEATER));      /* night: 21.5 is above 20.0 */
    CHECK_EQ(r.c.rt[1].target_rh, 45);
}

TEST(too_hot_cuts_the_heater_at_once_and_cools_with_everything)
{
    hv_climate_cfg_t cfg = two_areas();    /* veg too hot at 30.0 */
    room_t r;
    room_start(&r, &cfg);
    air(&r, 0, 200, 65);
    tick(&r, 200);
    CHECK(on(&r, 0, HV_DEV_HEATER));
    air(&r, 0, 300, 65);                   /* a stuck sensor reading low, then the truth */
    tick(&r, 1);
    CHECK(!on(&r, 0, HV_DEV_HEATER));      /* no waiting out its minimum on time */
    CHECK_EQ(why(&r, 0, HV_DEV_HEATER), HV_WHY_TOO_HOT);
    CHECK(on(&r, 0, HV_DEV_EXHAUST));
    CHECK(on(&r, 0, HV_DEV_FAN));
    CHECK(on(&r, 0, HV_DEV_AC));           /* free to start: it has been off far longer than its minimum */
}

TEST(lights_cut_for_heat_return_only_once_cool_and_after_the_hold)
{
    hv_climate_cfg_t cfg = two_areas();    /* veg: too hot 30.0, lights cut 33.0 */
    room_t r;
    room_start(&r, &cfg);
    CHECK(on(&r, 0, HV_DEV_LIGHT));
    air(&r, 0, 330, 65);
    tick(&r, 1);
    CHECK(!on(&r, 0, HV_DEV_LIGHT));
    CHECK_EQ(why(&r, 0, HV_DEV_LIGHT), HV_WHY_TOO_HOT);
    air(&r, 0, 250, 65);                   /* cools at once */
    tick(&r, HV_LIGHTS_CUT_HOLD_S - 2);
    CHECK(!on(&r, 0, HV_DEV_LIGHT));       /* held off: no flicker on a hot lamp */
    tick(&r, 3);
    CHECK(on(&r, 0, HV_DEV_LIGHT));
    air(&r, 0, 330, 65);
    tick(&r, 1);
    air(&r, 0, 305, 65);                   /* still above too hot */
    tick(&r, HV_LIGHTS_CUT_HOLD_S + 60);
    CHECK(!on(&r, 0, HV_DEV_LIGHT));
}

TEST(lost_air_reading_fails_safe_but_a_few_bad_reads_change_nothing)
{
    hv_climate_cfg_t cfg = two_areas();
    room_t r;
    room_start(&r, &cfg);
    air(&r, 0, 200, 40);                   /* cold and dry: heater and humidifier on */
    tick(&r, 200);
    CHECK(on(&r, 0, HV_DEV_HEATER) && on(&r, 0, HV_DEV_HUMIDIFIER));
    r.s.air[0].age_s = HV_AIR_MAX_AGE_S;   /* a few failed reads: the last good one stands */
    tick(&r, 1);
    CHECK(on(&r, 0, HV_DEV_HEATER) && on(&r, 0, HV_DEV_HUMIDIFIER));
    r.s.air[0].age_s = HV_AIR_MAX_AGE_S + 1;   /* now too old to trust */
    tick(&r, 1);
    CHECK(!on(&r, 0, HV_DEV_HEATER) && !on(&r, 0, HV_DEV_HUMIDIFIER));
    CHECK(!on(&r, 0, HV_DEV_AC) && !on(&r, 0, HV_DEV_DEHUMIDIFIER));
    CHECK(on(&r, 0, HV_DEV_EXHAUST) && on(&r, 0, HV_DEV_FAN));
    CHECK(on(&r, 0, HV_DEV_LIGHT));        /* plants keep their day */
    CHECK_EQ(why(&r, 0, HV_DEV_HEATER), HV_WHY_NO_AIR);
    CHECK(on(&r, 1, HV_DEV_LIGHT) && why(&r, 1, HV_DEV_EXHAUST) != HV_WHY_NO_AIR);
    r.s.air[1].ok = false;                 /* a sensor never read since boot */
    tick(&r, 1);
    CHECK_EQ(why(&r, 1, HV_DEV_EXHAUST), HV_WHY_NO_AIR);
}

TEST(compressors_wait_out_their_off_time_even_at_boot)
{
    hv_climate_cfg_t cfg = two_areas();
    room_t r;
    memset(&r, 0, sizeof r);
    hv_climate_init(&r.c, &cfg, 5000);     /* the power just came back */
    r.s.now_s = 5000;
    r.s.minute = 600;
    air(&r, 0, 290, 65);                   /* warm: wants the AC */
    r.s.air[0].ok = true;
    air(&r, 1, 240, 50);
    r.s.air[1].ok = true;
    hv_climate_step(&r.c, &r.s);
    CHECK(!on(&r, 0, HV_DEV_AC));
    CHECK_EQ(why(&r, 0, HV_DEV_AC), HV_WHY_MIN_TIME);
    tick(&r, HV_COMPRESSOR_MIN_OFF_S - 2);
    CHECK(!on(&r, 0, HV_DEV_AC));
    tick(&r, 2);
    CHECK(on(&r, 0, HV_DEV_AC));
    air(&r, 0, 250, 65);                   /* cooled to target at once */
    tick(&r, 10);
    CHECK(on(&r, 0, HV_DEV_AC));           /* minimum on time */
    tick(&r, HV_COMPRESSOR_MIN_ON_S);
    CHECK(!on(&r, 0, HV_DEV_AC));
    air(&r, 0, 290, 65);
    tick(&r, 5);
    CHECK(!on(&r, 0, HV_DEV_AC));          /* off time again before a restart */
}

TEST(heater_never_starts_while_the_ac_is_still_on)
{
    hv_climate_cfg_t cfg = two_areas();
    room_t r;
    room_start(&r, &cfg);
    air(&r, 0, 290, 65);
    tick(&r, 200);
    CHECK(on(&r, 0, HV_DEV_AC));
    air(&r, 0, 250, 65);
    tick(&r, HV_COMPRESSOR_MIN_ON_S + 10);
    CHECK(!on(&r, 0, HV_DEV_AC));
    air(&r, 0, 290, 65);
    tick(&r, 1);
    CHECK(on(&r, 0, HV_DEV_AC));           /* just started */
    air(&r, 0, 200, 65);                   /* a cold draught: wants heat, AC held on by its minimum */
    tick(&r, 1);
    CHECK(on(&r, 0, HV_DEV_AC));
    CHECK(!on(&r, 0, HV_DEV_HEATER));
    CHECK_EQ(why(&r, 0, HV_DEV_HEATER), HV_WHY_INTERLOCK);
    tick(&r, HV_COMPRESSOR_MIN_ON_S + HV_HEATER_MIN_S);
    CHECK(!on(&r, 0, HV_DEV_AC));
    CHECK(on(&r, 0, HV_DEV_HEATER));
}

TEST(humidity_devices_never_fight_and_stop_at_the_limit)
{
    hv_climate_cfg_t cfg = two_areas();    /* flower RH 50 day, band 5, too humid at 65 */
    room_t r;
    room_start(&r, &cfg);
    air(&r, 1, 240, 44);
    tick(&r, 200);
    CHECK(on(&r, 1, HV_DEV_HUMIDIFIER));
    CHECK(!on(&r, 1, HV_DEV_DEHUMIDIFIER));
    air(&r, 1, 240, 65);                   /* a burst of humidity */
    tick(&r, 1);
    CHECK(!on(&r, 1, HV_DEV_HUMIDIFIER));  /* at once */
    CHECK_EQ(why(&r, 1, HV_DEV_HUMIDIFIER), HV_WHY_TOO_HUMID);
    CHECK(on(&r, 1, HV_DEV_EXHAUST));
    tick(&r, HV_COMPRESSOR_MIN_OFF_S);
    CHECK(on(&r, 1, HV_DEV_DEHUMIDIFIER));
    air(&r, 1, 240, 40);                   /* overshoots dry: humidifier must wait for the dehumidifier */
    tick(&r, 1);
    CHECK(!(on(&r, 1, HV_DEV_HUMIDIFIER) && on(&r, 1, HV_DEV_DEHUMIDIFIER)));
    CHECK(!on(&r, 1, HV_DEV_HUMIDIFIER));
}

TEST(leak_or_stop_turns_off_heater_and_humidifier_but_not_the_lights)
{
    hv_climate_cfg_t cfg = two_areas();
    room_t r;
    room_start(&r, &cfg);
    air(&r, 0, 200, 40);
    tick(&r, 200);
    CHECK(on(&r, 0, HV_DEV_HEATER) && on(&r, 0, HV_DEV_HUMIDIFIER));
    r.s.leak = true;
    tick(&r, 1);
    CHECK(!on(&r, 0, HV_DEV_HEATER) && !on(&r, 0, HV_DEV_HUMIDIFIER));
    CHECK_EQ(why(&r, 0, HV_DEV_HUMIDIFIER), HV_WHY_LEAK);
    CHECK(on(&r, 0, HV_DEV_LIGHT));
    r.s.leak = false;
    r.s.stopped = true;
    tick(&r, 200);
    CHECK(!on(&r, 0, HV_DEV_HEATER) && !on(&r, 0, HV_DEV_HUMIDIFIER));
    CHECK_EQ(why(&r, 0, HV_DEV_HEATER), HV_WHY_STOPPED);
    CHECK(on(&r, 0, HV_DEV_LIGHT) && on(&r, 0, HV_DEV_FAN));
}

TEST(exhaust_leaves_cooling_to_the_ac_where_there_is_one)
{
    hv_climate_cfg_t cfg = two_areas();
    cfg.area[0].exhaust_min_hour = 0;
    cfg.area[1].exhaust_min_hour = 0;
    cfg.area[1].fitted = ALL_DEVS & ~(1u << HV_DEV_AC);   /* flower has no AC */
    room_t r;
    room_start(&r, &cfg);
    air(&r, 0, 262, 65);                   /* veg warm: target 25.0 + band */
    air(&r, 1, 252, 50);                   /* flower warm: target 24.0 + band */
    tick(&r, 200);
    CHECK(on(&r, 0, HV_DEV_AC));
    CHECK(!on(&r, 0, HV_DEV_EXHAUST));     /* not pulling cold or hot air against the AC */
    CHECK(on(&r, 1, HV_DEV_EXHAUST));
    CHECK_EQ(why(&r, 1, HV_DEV_EXHAUST), HV_WHY_TARGET);
    CHECK(!on(&r, 1, HV_DEV_AC));          /* not fitted: never switched */
    air(&r, 1, 240, 50);
    tick(&r, 60);
    CHECK(!on(&r, 1, HV_DEV_EXHAUST));
}

TEST(fresh_air_runs_the_first_minutes_of_every_hour)
{
    hv_climate_cfg_t cfg = two_areas();    /* veg: 10 min each hour */
    room_t r;
    room_start(&r, &cfg);
    r.s.minute = 14 * 60 + 9;
    tick(&r, 31);
    CHECK(on(&r, 0, HV_DEV_EXHAUST));
    CHECK_EQ(why(&r, 0, HV_DEV_EXHAUST), HV_WHY_FRESH_AIR);
    r.s.minute = 14 * 60 + 10;
    tick(&r, 31);
    CHECK(!on(&r, 0, HV_DEV_EXHAUST));
}

TEST(fan_modes)
{
    hv_climate_cfg_t cfg = two_areas();
    cfg.area[0].fan_mode = HV_FAN_WITH_LIGHTS;
    cfg.area[1].fan_mode = HV_FAN_CYCLE;
    cfg.area[1].fan_on_min = 5;
    cfg.area[1].fan_off_min = 10;
    room_t r;
    room_start(&r, &cfg);
    r.s.now_s = 3000 * 60;                 /* start of a cycle */
    tick(&r, 1);
    CHECK(on(&r, 0, HV_DEV_FAN));
    CHECK(on(&r, 1, HV_DEV_FAN));
    tick(&r, 5 * 60);
    CHECK(!on(&r, 1, HV_DEV_FAN));
    tick(&r, 10 * 60);
    CHECK(on(&r, 1, HV_DEV_FAN));
    r.s.minute = 2 * 60;                   /* veg dark */
    tick(&r, 1);
    CHECK(!on(&r, 0, HV_DEV_FAN));
    air(&r, 0, 300, 60);                   /* too hot at night: fans on anyway */
    tick(&r, 1);
    CHECK(on(&r, 0, HV_DEV_FAN));
}

TEST(an_area_switched_off_or_a_device_not_fitted_stays_off)
{
    hv_climate_cfg_t cfg = two_areas();
    cfg.area[0].enabled = false;
    cfg.area[1].fitted = 1u << HV_DEV_LIGHT;
    room_t r;
    room_start(&r, &cfg);
    air(&r, 0, 150, 30);
    air(&r, 1, 330, 95);
    tick(&r, 400);
    for (int d = 0; d < HV_DEVS; d++) {
        CHECK(!on(&r, 0, d));
        if (d != HV_DEV_LIGHT) CHECK(!on(&r, 1, d));
    }
    CHECK_EQ(why(&r, 0, HV_DEV_HEATER), HV_WHY_AREA_OFF);
    CHECK_EQ(why(&r, 1, HV_DEV_EXHAUST), HV_WHY_NOT_FITTED);
}

TEST(settings_are_per_area_and_refused_past_the_limits)
{
    hv_climate_cfg_t cfg = two_areas();
    room_t r;
    room_start(&r, &cfg);
    CHECK_EQ(hv_area_set(&r.c, 1, "day_rh", 40), HV_OK);
    CHECK_EQ(r.c.cfg.area[1].day_rh, 40);
    CHECK_EQ(r.c.cfg.area[0].day_rh, 65);  /* veg untouched */
    CHECK_EQ(hv_area_set(&r.c, 0, "light_min", 1440), HV_OK);
    /* a target the area would cool away from as soon as it got there */
    CHECK_EQ(hv_area_set(&r.c, 0, "day_temp_c10", 295), HV_R_OVER_LIMIT);
    CHECK_EQ(r.c.cfg.area[0].day_temp_c10, 250);
    CHECK_EQ(hv_area_set(&r.c, 0, "max_temp_c10", 255), HV_R_OVER_LIMIT);
    CHECK_EQ(hv_area_set(&r.c, 0, "lights_cut_c10", 290), HV_R_OVER_LIMIT);   /* below too hot */
    CHECK_EQ(hv_area_set(&r.c, 0, "max_temp_c10", HV_MAX_TEMP_MAX_C10 + 1), HV_R_OVER_LIMIT);
    CHECK_EQ(hv_area_set(&r.c, 0, "day_rh", 76), HV_R_OVER_LIMIT);          /* 76 + 5 >= too humid 80 */
    CHECK_EQ(hv_area_set(&r.c, 0, "light_on_min", 1440), HV_R_OVER_LIMIT);
    CHECK_EQ(hv_area_set(&r.c, 0, "pump", 1), HV_R_BAD_ARGS);
    CHECK_EQ(hv_area_set(&r.c, 0, "on", 2), HV_R_BAD_ARGS);
    CHECK_EQ(hv_area_set(&r.c, 2, "on", 1), HV_R_BAD_ARGS);
    CHECK_EQ(hv_area_set(&r.c, 0, "max_temp_c10", 340), HV_R_OVER_LIMIT); /* above its lights cut */
    CHECK_EQ(hv_area_set(&r.c, 0, "lights_cut_c10", 350), HV_OK);
    CHECK_EQ(hv_area_set(&r.c, 0, "max_temp_c10", 340), HV_OK);
    CHECK_EQ(hv_area_set(&r.c, 0, "day_temp_c10", 295), HV_OK);             /* now it fits */
    CHECK_EQ(hv_area_set(&r.c, 0, "on", 0), HV_OK);
    tick(&r, 1);
    CHECK(!on(&r, 0, HV_DEV_LIGHT));
    CHECK_EQ(hv_area_set_name(&r.c, 1, "Tent \"B\""), HV_R_BAD_ARGS);
    CHECK_EQ(hv_area_set_name(&r.c, 1, "Tent B"), HV_OK);
    CHECK_EQ(hv_area_load_preset(&r.c, 0, HV_PHASE_FLOWER), HV_OK);
    CHECK_EQ(r.c.cfg.area[0].light_min, 12 * 60);
    CHECK_EQ(r.c.cfg.area[0].phase, HV_PHASE_FLOWER);
    CHECK_EQ(hv_area_load_preset(&r.c, 0, HV_PHASES), HV_R_BAD_ARGS);
}

TEST(contradicting_settings_from_flash_switch_the_area_off)
{
    hv_climate_cfg_t cfg = two_areas();
    cfg.area[0].day_temp_c10 = 300;        /* above its own too-hot limit */
    cfg.area[1].max_temp_c10 = 999;        /* past the hard limit: clamped */
    cfg.area[1].lights_cut_c10 = 400;
    cfg.nareas = 9;
    CHECK(hv_climate_sanitize(&cfg));
    CHECK_EQ(cfg.nareas, HV_AREAS_MAX);
    CHECK(!cfg.area[0].enabled);
    CHECK(cfg.area[1].enabled);
    CHECK_EQ(cfg.area[1].max_temp_c10, HV_MAX_TEMP_MAX_C10);
    CHECK_EQ(hv_climate_sanitize(&cfg), false);
    for (int p = 0; p < HV_PHASES; p++) {  /* every preset is itself consistent */
        hv_climate_cfg_t one;
        memset(&one, 0, sizeof one);
        one.nareas = 1;
        one.area[0] = hv_area_new();
        hv_area_preset(&one.area[0], (uint8_t)p);
        one.area[0].enabled = true;
        hv_climate_sanitize(&one);
        CHECK(one.area[0].enabled);
    }
}

/* Thousands of random readings and clock jumps: the rules above hold at
 * every step, whatever the settings walk into. */
TEST(safety_rules_hold_under_random_weather)
{
    srand(7);
    hv_climate_cfg_t cfg = two_areas();
    room_t r;
    room_start(&r, &cfg);
    uint32_t ac_off_at[2] = {0, 0}, dehu_off_at[2] = {0, 0};
    bool ac_was[2] = {false, false}, dehu_was[2] = {false, false};
    int heater_hot = 0, humid_wet = 0, both_t = 0, both_rh = 0, fast_restart = 0, ac_ever = 0;
    for (int i = 0; i < 200000; i++) {
        for (int a = 0; a < 2; a++) {
            if (rand() % 20 == 0) air(&r, a, 150 + rand() % 220, 20 + rand() % 80);
            r.s.air[a].ok = true;
            r.s.air[a].age_s = rand() % 40 ? 0 : r.s.air[a].age_s + 1 + rand() % 20;
        }
        if (rand() % 500 == 0) r.s.minute = (int16_t)(rand() % 1441 - 1);
        r.s.leak = rand() % 1000 == 0;
        tick(&r, 1);
        for (int a = 0; a < 2; a++) {
            const hv_area_cfg_t *ac = &r.c.cfg.area[a];
            bool fresh = r.s.air[a].age_s <= HV_AIR_MAX_AGE_S;
            if (on(&r, a, HV_DEV_HEATER) && fresh && r.s.air[a].temp_c10 >= ac->max_temp_c10) heater_hot++;
            if (on(&r, a, HV_DEV_HUMIDIFIER) && fresh && r.s.air[a].rh_x10 >= ac->max_rh * 10) humid_wet++;
            if (on(&r, a, HV_DEV_HEATER) && on(&r, a, HV_DEV_AC)) both_t++;
            if (on(&r, a, HV_DEV_HUMIDIFIER) && on(&r, a, HV_DEV_DEHUMIDIFIER)) both_rh++;
            bool ac_now = on(&r, a, HV_DEV_AC), dehu_now = on(&r, a, HV_DEV_DEHUMIDIFIER);
            if (ac_was[a] && !ac_now) ac_off_at[a] = r.s.now_s;
            if (!ac_was[a] && ac_now && ac_off_at[a] && r.s.now_s - ac_off_at[a] < HV_COMPRESSOR_MIN_OFF_S) fast_restart++;
            if (dehu_was[a] && !dehu_now) dehu_off_at[a] = r.s.now_s;
            if (!dehu_was[a] && dehu_now && dehu_off_at[a] && r.s.now_s - dehu_off_at[a] < HV_COMPRESSOR_MIN_OFF_S) fast_restart++;
            ac_ever += ac_now;
            ac_was[a] = ac_now;
            dehu_was[a] = dehu_now;
        }
    }
    CHECK_EQ(heater_hot, 0);
    CHECK_EQ(humid_wet, 0);
    CHECK_EQ(both_t, 0);
    CHECK_EQ(both_rh, 0);
    CHECK_EQ(fast_restart, 0);
    CHECK(ac_ever > 0);                    /* the walk did reach the AC */
}

int main(void)
{
    RUN(veg_and_flower_keep_their_own_light_schedules);
    RUN(a_schedule_across_midnight_keeps_its_dark_hours);
    RUN(no_clock_keeps_flower_dark_but_24h_lights_stay_on);
    RUN(heater_holds_the_target_with_a_dead_band);
    RUN(day_and_night_targets_follow_the_lights);
    RUN(too_hot_cuts_the_heater_at_once_and_cools_with_everything);
    RUN(lights_cut_for_heat_return_only_once_cool_and_after_the_hold);
    RUN(lost_air_reading_fails_safe_but_a_few_bad_reads_change_nothing);
    RUN(compressors_wait_out_their_off_time_even_at_boot);
    RUN(heater_never_starts_while_the_ac_is_still_on);
    RUN(humidity_devices_never_fight_and_stop_at_the_limit);
    RUN(leak_or_stop_turns_off_heater_and_humidifier_but_not_the_lights);
    RUN(exhaust_leaves_cooling_to_the_ac_where_there_is_one);
    RUN(fresh_air_runs_the_first_minutes_of_every_hour);
    RUN(fan_modes);
    RUN(an_area_switched_off_or_a_device_not_fitted_stays_off);
    RUN(settings_are_per_area_and_refused_past_the_limits);
    RUN(contradicting_settings_from_flash_switch_the_area_off);
    RUN(safety_rules_hold_under_random_weather);
    return DONE();
}
