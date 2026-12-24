/* Behaviour tests for the watering logic. Each one is a way a real garden
 * could get hurt (a drowned pot, a dry pot, a pump running dry, the wrong
 * water) and checks the controller doesn't let it happen. */
#include "check.h"
#include "sim.h"

TEST(dry_zone_gets_one_dose_then_soaks)
{
    garden_t g;
    garden_init(&g, 1, 10);
    g.pct_per_s[0] = 0;              /* stays dry, so only the soak holds it back */
    run_for(&g, 15, 0);
    CHECK_EQ(g.water_s[0], 10);      /* exactly dose_s */
    CHECK_EQ(g.c.rt[0].state, HV_Z_SOAKING);
    run_for(&g, 580, 0);
    CHECK_EQ(g.water_s[0], 10);      /* still dry, but no second dose during the soak */
    CHECK_EQ(g.c.p.doses_today[0], 1);
    CHECK_EQ(count_events(&g.c, HV_EV_DOSE_DONE, 0), 1);
}

TEST(wet_zone_never_doses)
{
    garden_t g;
    garden_init(&g, 2, 60);
    run_for(&g, 3600, 0);
    CHECK_EQ(g.water_s[0] + g.water_s[1], 0);
}

TEST(no_rise_locks_the_zone_and_it_stays_locked)
{
    garden_t g;
    garden_init(&g, 1, 10);
    g.pct_per_s[0] = 0;              /* empty line: water never arrives */
    run_for(&g, 3 * 620, 0);
    CHECK_EQ(g.c.p.lock[0], HV_LOCK_NO_RISE);
    CHECK_EQ(g.c.rt[0].state, HV_Z_LOCKED);
    CHECK_EQ(count_events(&g.c, HV_EV_SOAK_RESULT, 0), 3);
    int before = g.water_s[0];
    run_for(&g, 4000, 0);            /* still bone dry, but it must not try again */
    CHECK_EQ(g.water_s[0], before);
    CHECK_EQ(before, 30);
    CHECK_EQ(hv_cmd_water_now(&g.c, &g.s, 0, 5), HV_R_LOCKED);
    CHECK_EQ(hv_cmd_clear_lock(&g.c, &g.s, 0), HV_OK);
    run_for(&g, 2, 0);
    CHECK(g.water_s[0] > before);    /* cleared: it waters again */
}

TEST(a_rise_resets_the_no_rise_count)
{
    garden_t g;
    garden_init(&g, 1, 10);
    g.pct_per_s[0] = 0;
    for (int t = 0; t < 5000 && g.c.p.no_rise_count[0] < 2; t++) {
        run_for(&g, 1, 0);           /* two doses that didn't rise */
    }
    CHECK_EQ(g.c.p.no_rise_count[0], 2);
    g.pct_per_s[0] = 1;              /* line fixed */
    run_for(&g, 620, 0);
    CHECK_EQ(g.c.p.no_rise_count[0], 0);
    CHECK_EQ(g.c.p.lock[0], HV_LOCK_NONE);
}

TEST(low_reservoir_stops_its_zones_mid_dose_and_only_its_zones)
{
    hv_board_cfg_t b = board_cfg(2);
    b.zone[1].reservoir = 1;         /* zone 2 on tap, zone 1 on RODI */
    b.max_pumps_at_once = 2;
    garden_t g;
    garden_start(&g, &b, 10);
    run_for(&g, 3, 0);
    CHECK(watering(&g, 0) && watering(&g, 1));
    g.s.res_low[0] = HV_YES;         /* RODI runs out */
    run_for(&g, 1, 0);
    CHECK(!watering(&g, 0));
    CHECK(watering(&g, 1));          /* tap zone carries on */
    CHECK_EQ(g.wrong_water, 0);
    CHECK_EQ(hv_cmd_water_now(&g.c, &g.s, 0, 5), HV_R_RESERVOIR_LOW);
    g.s.res_low[0] = HV_UNKNOWN;     /* an unreadable float is as bad as a low one */
    run_for(&g, 2000, 0);
    CHECK_EQ(g.wrong_water, 0);
    CHECK_EQ(g.water_s[0], 3);
}

TEST(leak_stops_everything_and_latches)
{
    garden_t g;
    garden_init(&g, 3, 10);
    run_for(&g, 3, 0);
    g.s.leak = HV_YES;
    run_for(&g, 1, 0);
    CHECK_EQ(pumps_on(&g), 0);
    for (int i = 0; i < 3; i++) CHECK_EQ(g.c.p.lock[i], HV_LOCK_LEAK);
    CHECK_EQ(hv_cmd_clear_lock(&g.c, &g.s, -1), HV_R_LEAK);   /* still wet */
    g.s.leak = HV_NO;
    run_for(&g, 1000, 0);
    CHECK_EQ(pumps_on(&g), 0);       /* dry again, but nothing until you clear it */
    CHECK(g.c.p.leak_latched);
    CHECK_EQ(hv_cmd_clear_lock(&g.c, &g.s, -1), HV_OK);
    CHECK(!g.c.p.leak_latched);
    run_for(&g, 2, 0);
    CHECK_EQ(pumps_on(&g), 1);
}

TEST(unreadable_leak_sensor_blocks_but_does_not_latch)
{
    garden_t g;
    garden_init(&g, 1, 10);
    g.s.leak = HV_UNKNOWN;
    run_for(&g, 100, 0);
    CHECK_EQ(g.water_s[0], 0);
    CHECK(!g.c.p.leak_latched);
    g.s.leak = HV_NO;
    run_for(&g, 2, 0);
    CHECK(g.water_s[0] > 0);
}

TEST(failed_sensor_means_no_auto_watering)
{
    garden_t g;
    garden_init(&g, 2, 10);
    g.s.sensor[0].ok = false;        /* I2C read fails */
    g.s.sensor[1].raw = 0;           /* unplugged: below what the probe can read */
    g.s.sensor[1].ok = true;
    run_for(&g, 3600, 1);
    CHECK_EQ(g.water_s[0] + g.water_s[1], 0);
    CHECK_EQ(hv_zone_pct(&g.c, &g.s, 0), -1);
    CHECK_EQ(hv_zone_pct(&g.c, &g.s, 1), -1);
}

TEST(drier_than_the_dry_point_still_waters)
{
    /* In-pot calibration: past the dry point is a thirsty plant, not a fault */
    garden_t g;
    garden_init(&g, 1, 0);
    g.s.sensor[0].raw = CAL_DRY + 4000;
    run_for(&g, 3, 1);
    CHECK_EQ(hv_zone_pct(&g.c, &g.s, 0), 0);
    CHECK_EQ(g.water_s[0], 3);
}

TEST(zone_moisture_is_the_median_of_its_working_sensors)
{
    hv_board_cfg_t b = board_cfg(1);
    b.nsensors = 4;
    for (int k = 1; k < 4; k++) b.sensor[k] = b.sensor[0];
    b.zone[0].nsensors = 4;
    for (int k = 0; k < 4; k++) b.zone[0].sensor[k] = (uint8_t)k;
    garden_t g;
    garden_start(&g, &b, 50);
    g.s.sensor[0].raw = raw_for_pct(10);   /* one probe pulled half out of the pot */
    g.s.sensor[1].raw = raw_for_pct(50);
    g.s.sensor[2].raw = raw_for_pct(54);
    g.s.sensor[3].raw = raw_for_pct(60);
    CHECK_EQ(hv_zone_pct(&g.c, &g.s, 0), 52);
    run_for(&g, 100, 1);
    CHECK_EQ(g.water_s[0], 0);       /* one bad probe doesn't flood the pot */
    g.s.sensor[2].ok = false;
    CHECK_EQ(hv_zone_pct(&g.c, &g.s, 0), 50);
    CHECK_EQ(hv_zone_sensors_ok(&g.c, &g.s, 0), 3);
}

TEST(each_sensor_has_its_own_calibration_and_direction)
{
    hv_sensor_cfg_t cap = {HV_SENS_CAPACITIVE, 20000, 8000, 1000, 26000, 0, 0};
    hv_sensor_cfg_t scale = {HV_SENS_LOAD_CELL, 1500, 2300, 0, 20000, 0, 0};   /* grams: heavier is wetter */
    hv_sensor_cfg_t tens = {HV_SENS_TENSIOMETER, 300, 50, 0, 1000, 0, 0};      /* kPa x10: higher is drier */
    CHECK_EQ(hv_sensor_pct(&cap, (hv_reading_t){.ok = true, .raw = 14000}), 50);
    CHECK_EQ(hv_sensor_pct(&scale, (hv_reading_t){.ok = true, .raw = 1900}), 50);
    CHECK_EQ(hv_sensor_pct(&scale, (hv_reading_t){.ok = true, .raw = 2600}), 100);
    CHECK_EQ(hv_sensor_pct(&tens, (hv_reading_t){.ok = true, .raw = 175}), 50);
    CHECK_EQ(hv_sensor_pct(&tens, (hv_reading_t){.ok = true, .raw = 1001}), -1);     /* outside what it can read */
    hv_sensor_cfg_t flat = {HV_SENS_CAPACITIVE, 9000, 8995, 1000, 26000, 0, 0};
    CHECK_EQ(hv_sensor_pct(&flat, (hv_reading_t){.ok = true, .raw = 9000}), -1);     /* calibration can't work */
}

TEST(daily_caps_hold_and_reset_next_day)
{
    garden_t g;
    garden_init(&g, 1, 10);
    g.c.cfg.zone[0].max_doses_day = 2;
    g.pct_per_s[0] = 0;
    g.c.cfg.zone[0].no_rise_limit = 10;
    run_for(&g, 5 * 620, 0);
    CHECK_EQ(g.c.p.doses_today[0], 2);
    CHECK_EQ(g.water_s[0], 20);
    CHECK_EQ(hv_cmd_water_now(&g.c, &g.s, 0, 5), HV_R_DAILY_CAP);
    g.s.day = 2;
    run_for(&g, 2, 0);
    CHECK_EQ(g.water_s[0], 22);
}

TEST(pump_seconds_cap_counts_manual_doses_too)
{
    garden_t g;
    garden_init(&g, 1, 80);          /* wet: only manual doses */
    g.c.cfg.zone[0].max_doses_day = HV_DOSES_DAY_MAX;
    int total = 0;
    while (hv_cmd_water_now(&g.c, &g.s, 0, HV_DOSE_S_MAX) == HV_OK) {
        run_for(&g, HV_DOSE_S_MAX + 1, 0);
        total += HV_DOSE_S_MAX;
        CHECK(total <= HV_PUMP_S_DAY_MAX);
        if (total > HV_PUMP_S_DAY_MAX) break;
    }
    CHECK_EQ(g.water_s[0], HV_PUMP_S_DAY_MAX);
    CHECK_EQ(hv_cmd_water_now(&g.c, &g.s, 0, 1), HV_R_DAILY_CAP);
}

TEST(never_more_pumps_than_the_supply_allows_and_everyone_gets_a_turn)
{
    garden_t g;
    garden_init(&g, 6, 10);
    for (int i = 0; i < 6; i++) g.pct_per_s[i] = 0;
    g.c.cfg.max_pumps_at_once = 2;
    run_for(&g, 30, 0);
    CHECK_EQ(g.max_pumps_at_once, 2);
    for (int i = 0; i < 6; i++) CHECK_EQ(g.water_s[i], 10);
}

TEST(shared_pump_waters_one_valve_at_a_time)
{
    hv_board_cfg_t b = board_cfg(3);
    for (int i = 0; i < 3; i++) {    /* one pump on channel 0, a valve per zone on 1-3 */
        b.zone[i].pump_out = 0;
        b.zone[i].valve_out = (int8_t)(i + 1);
    }
    b.max_pumps_at_once = 4;
    garden_t g;
    garden_start(&g, &b, 10);
    for (int i = 0; i < 3; i++) g.pct_per_s[i] = 0;
    for (int t = 0; t < 40; t++) {
        run_for(&g, 1, 0);
        int open = g.c.out[1] + g.c.out[2] + g.c.out[3];
        CHECK(open <= 1);
        CHECK(open == 0 || g.c.out[0]);
    }
    for (int i = 0; i < 3; i++) CHECK_EQ(g.water_s[i], 10);
    CHECK_EQ(hv_cmd_water_now(&g.c, &g.s, 0, 5), HV_OK);
    CHECK_EQ(hv_cmd_water_now(&g.c, &g.s, 1, 5), HV_R_BUSY);    /* the pump is taken */
}

TEST(bad_wiring_switches_a_zone_off)
{
    hv_board_cfg_t b = board_cfg(2);
    b.zone[0].pump_out = 5; b.zone[0].valve_out = -1;
    b.zone[1].pump_out = 5; b.zone[1].valve_out = 6;   /* shared pump, but zone 1 has no valve */
    garden_t g;
    garden_start(&g, &b, 10);
    CHECK(!g.c.cfg.zone[0].enabled);
    CHECK(!g.c.cfg.zone[1].enabled);
    run_for(&g, 100, 0);
    CHECK_EQ(g.water_s[0] + g.water_s[1], 0);
    CHECK_EQ(hv_cmd_set(&g.c, 0, "on", 1), HV_R_BAD_ARGS);

    hv_board_cfg_t m = board_cfg(2);
    m.zone[0].pump_out = 5; m.zone[0].valve_out = 6;
    m.zone[1].pump_out = 5; m.zone[1].valve_out = 7;
    m.zone[1].reservoir = 1;         /* same pump, different water: can't be */
    garden_start(&g, &m, 10);
    CHECK(!g.c.cfg.zone[0].enabled && !g.c.cfg.zone[1].enabled);

    hv_board_cfg_t r = board_cfg(1);
    r.zone[0].reservoir = 3;         /* no such reservoir */
    garden_start(&g, &r, 10);
    CHECK(!g.c.cfg.zone[0].enabled);
}

TEST(reboot_keeps_locks_and_counts_and_starts_with_everything_off)
{
    garden_t g;
    garden_init(&g, 2, 10);
    g.pct_per_s[0] = 0;
    run_for(&g, 3 * 620, 0);
    CHECK_EQ(g.c.p.lock[0], HV_LOCK_NO_RISE);
    hv_cmd_water_now(&g.c, &g.s, 1, 20);
    run_for(&g, 1, 0);
    CHECK(watering(&g, 1));          /* mid-dose when the power drops */
    hv_persist_t saved = g.c.p;
    hv_board_cfg_t b = board_cfg(2);
    hv_init(&g.c, &b, &saved, g.s.day);
    for (int ch = 0; ch < HV_OUTPUTS_MAX; ch++) CHECK(!g.c.out[ch]);
    CHECK_EQ(g.c.rt[0].state, HV_Z_LOCKED);
    CHECK_EQ(g.c.rt[1].state, HV_Z_IDLE);   /* the cut-off dose doesn't resume */
    CHECK_EQ(g.c.p.doses_today[0], saved.doses_today[0]);
    hv_init(&g.c, &b, &saved, g.s.day + 1);
    CHECK_EQ(g.c.p.doses_today[0], 0);      /* a new day still resets the counts */
    CHECK_EQ(g.c.p.lock[0], HV_LOCK_NO_RISE);
}

TEST(allowed_hours)
{
    garden_t g;
    garden_init(&g, 1, 10);
    g.c.cfg.zone[0].hour_from = 6;
    g.c.cfg.zone[0].hour_to = 20;
    g.s.hour = 22;
    run_for(&g, 100, 0);
    CHECK_EQ(g.water_s[0], 0);
    g.s.hour = 7;
    run_for(&g, 2, 0);
    CHECK(g.water_s[0] > 0);

    garden_init(&g, 1, 10);
    g.c.cfg.zone[0].hour_from = 22; /* overnight window */
    g.c.cfg.zone[0].hour_to = 4;
    g.s.hour = 12;
    run_for(&g, 100, 0);
    CHECK_EQ(g.water_s[0], 0);
    g.s.hour = 1;
    run_for(&g, 2, 0);
    CHECK(g.water_s[0] > 0);

    garden_init(&g, 1, 10);
    g.c.cfg.zone[0].hour_from = 6;
    g.c.cfg.zone[0].hour_to = 20;
    g.s.hour = -1;                   /* clock not set yet: the plant still gets water */
    run_for(&g, 2, 0);
    CHECK(g.water_s[0] > 0);
}

TEST(water_now_limits_and_manual_doses_skip_the_rise_check)
{
    garden_t g;
    garden_init(&g, 2, 80);
    g.pct_per_s[0] = 0;
    CHECK_EQ(hv_cmd_water_now(&g.c, &g.s, 0, HV_DOSE_S_MAX + 1), HV_R_OVER_LIMIT);
    CHECK_EQ(hv_cmd_water_now(&g.c, &g.s, 5, 5), HV_R_BAD_ARGS);
    CHECK_EQ(hv_cmd_water_now(&g.c, &g.s, 0, 0), HV_R_BAD_ARGS);
    for (int n = 0; n < 5; n++) {
        CHECK_EQ(hv_cmd_water_now(&g.c, &g.s, 0, 5), HV_OK);
        CHECK(watering(&g, 0));      /* on at once, not at the next step */
        run_for(&g, 620, 0);
    }
    CHECK_EQ(g.water_s[0], 25);
    CHECK_EQ(g.c.p.lock[0], HV_LOCK_NONE);   /* a wet pot that didn't rise isn't a broken line */
}

TEST(set_refuses_out_of_range_and_keeps_the_old_value)
{
    garden_t g;
    garden_init(&g, 1, 50);
    CHECK_EQ(hv_cmd_set(&g.c, 0, "dose_s", HV_DOSE_S_MAX + 1), HV_R_OVER_LIMIT);
    CHECK_EQ(g.c.cfg.zone[0].dose_s, 10);
    CHECK_EQ(hv_cmd_set(&g.c, 0, "soak_s", 10), HV_R_OVER_LIMIT);
    CHECK_EQ(hv_cmd_set(&g.c, 0, "reservoir", 1), HV_R_BAD_ARGS);  /* wiring isn't settable */
    CHECK_EQ(hv_cmd_set(&g.c, 0, "water_below_pct", 55), HV_OK);
    run_for(&g, 2, 0);
    CHECK(g.water_s[0] > 0);         /* new threshold takes effect */
    CHECK_EQ(hv_cmd_set_name(&g.c, 0, "Nepenthes \"x\""), HV_R_BAD_ARGS);
    CHECK_EQ(hv_cmd_set_cal(&g.c, 0, 20000, 19995), HV_R_OVER_LIMIT);
    CHECK_EQ(hv_cmd_set_cal(&g.c, 0, 30000, 8000), HV_R_OVER_LIMIT);   /* past what the probe reads */
    CHECK_EQ(hv_cmd_set_cal(&g.c, 0, 18000, 9000), HV_OK);
}

TEST(sanitize_clamps_a_corrupt_config)
{
    hv_board_cfg_t b = board_cfg(1);
    b.zone[0].dose_s = 9999;
    b.zone[0].soak_s = 0;
    b.max_pumps_at_once = 200;
    b.nzones = 200;
    CHECK(hv_cfg_sanitize(&b));
    CHECK_EQ(b.zone[0].dose_s, HV_DOSE_S_MAX);
    CHECK_EQ(b.zone[0].soak_s, HV_SOAK_S_MIN);
    CHECK_EQ(b.max_pumps_at_once, HV_PUMPS_AT_ONCE_MAX);
    CHECK_EQ(b.nzones, HV_ZONES_MAX);
}

TEST(disabling_a_zone_mid_dose_stops_it)
{
    garden_t g;
    garden_init(&g, 1, 10);
    run_for(&g, 3, 0);
    CHECK(watering(&g, 0));
    CHECK_EQ(hv_cmd_set(&g.c, 0, "on", 0), HV_OK);
    run_for(&g, 1, 0);
    CHECK(!watering(&g, 0));
    run_for(&g, 3600, 0);
    CHECK_EQ(g.water_s[0], 3);
}

TEST(stop_and_resume)
{
    garden_t g;
    garden_init(&g, 2, 10);
    run_for(&g, 3, 0);
    CHECK_EQ(hv_cmd_stop(&g.c, &g.s), HV_OK);
    CHECK_EQ(pumps_on(&g), 0);       /* off at once */
    run_for(&g, 2000, 0);
    CHECK_EQ(pumps_on(&g), 0);
    CHECK_EQ(hv_cmd_water_now(&g.c, &g.s, 1, 5), HV_R_STOPPED);
    hv_cmd_resume(&g.c);
    run_for(&g, 2, 0);
    CHECK_EQ(pumps_on(&g), 1);
    g.s.stop_button = true;
    run_for(&g, 1, 0);
    CHECK_EQ(pumps_on(&g), 0);
    CHECK(g.c.p.stopped);
}

TEST(a_quiet_sensor_node_stops_its_zone_watering)
{
    garden_t g;
    garden_init(&g, 1, 10);
    g.s.sensor[0].age_s = HV_READING_MAX_AGE_S + 1;   /* battery flat: last reading was dry */
    run_for(&g, 3600, 1);
    CHECK_EQ(g.water_s[0], 0);
    g.s.sensor[0].age_s = 30;                         /* node back */
    run_for(&g, 2, 1);
    CHECK(g.water_s[0] > 0);
}

TEST(two_probes_that_disagree_go_by_the_wetter)
{
    hv_board_cfg_t b = board_cfg(1);
    b.nsensors = 2;
    b.sensor[1] = b.sensor[0];
    b.zone[0].nsensors = 2;
    b.zone[0].sensor[1] = 1;
    garden_t g;
    garden_start(&g, &b, 50);
    g.s.sensor[0].raw = raw_for_pct(50);
    g.s.sensor[1].raw = raw_for_pct(0);      /* pulled out of the pot */
    CHECK(hv_zone_disagree(&g.c, &g.s, 0));
    CHECK_EQ(hv_zone_pct(&g.c, &g.s, 0), 50);
    run_for(&g, 600, 1);
    CHECK_EQ(g.water_s[0], 0);               /* no flood */
    g.s.sensor[1].raw = raw_for_pct(40);     /* pushed back in */
    CHECK(!hv_zone_disagree(&g.c, &g.s, 0));
    CHECK_EQ(hv_zone_pct(&g.c, &g.s, 0), 45);
    g.s.sensor[0].raw = raw_for_pct(20);     /* both dry and agreeing: it waters */
    g.s.sensor[1].raw = raw_for_pct(26);
    run_for(&g, 2, 1);
    CHECK(g.water_s[0] > 0);
}

TEST(temperature_compensation_undoes_a_warm_reading)
{
    /* This probe reads 40 raw lower (wetter) per degree above 20 C */
    hv_sensor_cfg_t cap = {HV_SENS_CAPACITIVE, 20000, 8000, 1000, 26000, -40, 200};
    hv_reading_t cool = {.ok = true, .raw = 14000, .temp_c10 = 200};
    hv_reading_t warm = {.ok = true, .raw = 14000 - 40 * 10, .temp_c10 = 300};   /* same water, 10 C warmer */
    CHECK_EQ(hv_sensor_pct(&cap, cool), 50);
    CHECK_EQ(hv_sensor_pct(&cap, warm), 50);
    hv_reading_t no_temp = {.ok = true, .raw = 14000 - 400, .temp_c10 = HV_TEMP_UNKNOWN};
    CHECK_EQ(hv_sensor_pct(&cap, no_temp), 53);   /* no temperature: uncorrected, not a fault */
    cap.temp_coeff = 0;
    CHECK_EQ(hv_sensor_pct(&cap, warm), 53);      /* switched off */
}

TEST(a_node_gone_quiet_during_the_soak_does_not_count_as_no_rise)
{
    garden_t g;
    garden_init(&g, 1, 10);
    g.pct_per_s[0] = 0;
    run_for(&g, 300, 0);
    g.s.sensor[0].age_s = HV_READING_MAX_AGE_S + 1;
    run_for(&g, 3 * 620, 1);
    CHECK_EQ(g.c.p.no_rise_count[0], 0);
    CHECK_EQ(g.c.p.lock[0], HV_LOCK_NONE);
    CHECK_EQ(g.water_s[0], 10);
}

/* A battery node asleep through the whole soak: its newest reading is from
 * before the dose. Judged on that, a dose that worked counts as no rise and
 * three of them lock a healthy pot. The soak waits for the next report. */
TEST(the_soak_waits_for_a_node_reading_from_after_the_dose)
{
    garden_t g;
    garden_init(&g, 1, 10);
    g.c.cfg.zone[0].soak_s = 300;
    g.pct_per_s[0] = 3;
    run_for(&g, 1, 0);                        /* dry reading, dose starts */
    CHECK_EQ(g.c.rt[0].state, HV_Z_DOSING);
    for (int t = 0; t < 400; t++) {           /* node asleep: same reading, getting older */
        g.s.sensor[0].age_s++;
        run_for(&g, 1, 1);
    }
    CHECK_EQ(g.water_s[0], 10);
    CHECK_EQ(g.c.rt[0].state, HV_Z_SOAKING);  /* past the soak, still waiting */
    CHECK_EQ(g.c.p.no_rise_count[0], 0);
    sense(&g);                                /* the node reports: 10 + 30 */
    g.s.sensor[0].age_s = 0;
    run_for(&g, 1, 1);
    CHECK_EQ(g.c.rt[0].state, HV_Z_IDLE);
    CHECK_EQ(g.c.p.no_rise_count[0], 0);
    CHECK_EQ(hv_zone_pct(&g.c, &g.s, 0), 40);
}

int main(void)
{
    RUN(dry_zone_gets_one_dose_then_soaks);
    RUN(wet_zone_never_doses);
    RUN(no_rise_locks_the_zone_and_it_stays_locked);
    RUN(a_rise_resets_the_no_rise_count);
    RUN(low_reservoir_stops_its_zones_mid_dose_and_only_its_zones);
    RUN(leak_stops_everything_and_latches);
    RUN(unreadable_leak_sensor_blocks_but_does_not_latch);
    RUN(failed_sensor_means_no_auto_watering);
    RUN(drier_than_the_dry_point_still_waters);
    RUN(zone_moisture_is_the_median_of_its_working_sensors);
    RUN(each_sensor_has_its_own_calibration_and_direction);
    RUN(daily_caps_hold_and_reset_next_day);
    RUN(pump_seconds_cap_counts_manual_doses_too);
    RUN(never_more_pumps_than_the_supply_allows_and_everyone_gets_a_turn);
    RUN(shared_pump_waters_one_valve_at_a_time);
    RUN(bad_wiring_switches_a_zone_off);
    RUN(reboot_keeps_locks_and_counts_and_starts_with_everything_off);
    RUN(allowed_hours);
    RUN(water_now_limits_and_manual_doses_skip_the_rise_check);
    RUN(set_refuses_out_of_range_and_keeps_the_old_value);
    RUN(sanitize_clamps_a_corrupt_config);
    RUN(disabling_a_zone_mid_dose_stops_it);
    RUN(stop_and_resume);
    RUN(a_quiet_sensor_node_stops_its_zone_watering);
    RUN(two_probes_that_disagree_go_by_the_wetter);
    RUN(temperature_compensation_undoes_a_warm_reading);
    RUN(a_node_gone_quiet_during_the_soak_does_not_count_as_no_rise);
    RUN(the_soak_waits_for_a_node_reading_from_after_the_dose);
    return DONE();
}
