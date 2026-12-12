#define CNWOW_PROBE_TEST 1
#include "../cli/cnwow_probe.c"

#include <assert.h>

int main(void) {
    pin_tracker_t tr;
    memset(&tr, 0, sizeof(tr));

    /* 0. Initial enumeration failure (n_init < 0) MUST fail closed instead of treating initial state as empty */
    assert(!pin_tracker_seed_initial(&tr, NULL, -1));
    assert(pin_tracker_seed_initial(&tr, NULL, 0) && tr.count == 0);

    /* 1. Same PID with a NEW start_time_us (PID reuse) MUST NOT be treated as already handled */
    pin_tracker_record(&tr, 1000, 111111ULL);
    assert(pin_tracker_contains(&tr, 1000, 111111ULL));
    assert(!pin_tracker_contains(&tr, 1000, 222222ULL));

    /* 2. Transient scan error (n < 0) MUST preserve tracked entries */
    pin_tracker_prune(&tr, NULL, -1);
    assert(tr.count == 1 && pin_tracker_contains(&tr, 1000, 111111ULL));

    /* 3. Exited process replaced by reused PID with new start_time_us prunes old & tracks new */
    cnwow_proc_t snap[2];
    memset(snap, 0, sizeof(snap));
    snap[0].pid = 1000;
    snap[0].start_time_us = 222222ULL;
    pin_tracker_prune(&tr, snap, 1);
    assert(tr.count == 0);
    assert(!pin_tracker_contains(&tr, 1000, 222222ULL));
    pin_tracker_record(&tr, 1000, 222222ULL);
    assert(tr.count == 1 && pin_tracker_contains(&tr, 1000, 222222ULL));

    /* 4. >32 sequential launches prune cleanly without exhausting the 32-slot tracker */
    for (int i = 0; i < 40; i++) {
        memset(snap, 0, sizeof(snap));
        snap[0].pid = (pid_t)(2000 + i);
        snap[0].start_time_us = (uint64_t)(300000ULL + (uint64_t)i);
        pin_tracker_prune(&tr, snap, 1);
        assert(!pin_tracker_contains(&tr, snap[0].pid, snap[0].start_time_us));
        pin_tracker_record(&tr, snap[0].pid, snap[0].start_time_us);
        assert(tr.count == 1 && pin_tracker_contains(&tr, snap[0].pid, snap[0].start_time_us));
    }

    printf("[OK] cnwow_probe pin_tracker handles (pid, start_time_us) reuse, error preservation & >32 pruning\n");

    /* 5. Default-byte diagnostic formatting MUST distinguish 0, non-zero, and unreadable */
    cnwow_calibration_t cal;
    char def_buf[32];
    memset(&cal, 0, sizeof(cal));
    cal.cur_default_readable = true;
    cal.cur_default_val = 0;
    format_default_byte_str(&cal, def_buf, sizeof(def_buf));
    assert(strcmp(def_buf, "0") == 0);

    cal.cur_default_readable = true;
    cal.cur_default_val = 1;
    format_default_byte_str(&cal, def_buf, sizeof(def_buf));
    assert(strcmp(def_buf, "1") == 0);

    cal.cur_default_readable = false;
    cal.cur_default_val = 0;
    format_default_byte_str(&cal, def_buf, sizeof(def_buf));
    assert(strcmp(def_buf, "不可读") == 0);
    printf("[OK] cnwow_probe default-byte formatting distinguishes 0, 1, and 不可读\n");

    /* 6. Finding 06: strict duration_ms & hex RVA parsing (reject negative, unit suffixes, zero, overflow, junk) */
    uint64_t hex_v = 0;
    assert(parse_probe_hex_u64("0x63716B8", false, &hex_v) && hex_v == 0x63716B8ULL);
    assert(parse_probe_hex_u64("63716b8", false, &hex_v) && hex_v == 0x63716B8ULL);
    assert(parse_probe_hex_u64("0X1", false, &hex_v) && hex_v == 1ULL);
    assert(!parse_probe_hex_u64("0", false, &hex_v));
    assert(!parse_probe_hex_u64("0x0", false, &hex_v));
    assert(parse_probe_hex_u64("0", true, &hex_v) && hex_v == 0ULL);
    assert(parse_probe_hex_u64("0x0", true, &hex_v) && hex_v == 0ULL);
    assert(!parse_probe_hex_u64("", true, &hex_v));
    assert(!parse_probe_hex_u64("0x", true, &hex_v));
    assert(!parse_probe_hex_u64("-0x1", true, &hex_v));
    assert(!parse_probe_hex_u64("+0x1", true, &hex_v));
    assert(!parse_probe_hex_u64(" 0x1", true, &hex_v));
    assert(!parse_probe_hex_u64("0x123z", true, &hex_v));
    assert(!parse_probe_hex_u64("0x10000000000000000", true, &hex_v));

    uint32_t dur = 0;
    assert(parse_probe_duration_ms("3000", &dur) && dur == 3000u);
    assert(parse_probe_duration_ms("1", &dur) && dur == 1u);
    assert(parse_probe_duration_ms("600000", &dur) && dur == 600000u);
    assert(!parse_probe_duration_ms("0", &dur));
    assert(!parse_probe_duration_ms("-1", &dur));
    assert(!parse_probe_duration_ms("+3000", &dur));
    assert(!parse_probe_duration_ms("1200ms", &dur));
    assert(!parse_probe_duration_ms("x", &dur));
    assert(!parse_probe_duration_ms("600001", &dur));
    assert(!parse_probe_duration_ms("4294967296", &dur));
    assert(!parse_probe_duration_ms("18446744073709551615", &dur));
    assert(!parse_probe_duration_ms(" 3000", &dur));
    assert(!parse_probe_duration_ms("", &dur));

    /* Full pin CLI arg parser: defaults, explicit values, and error rejection */
    uint64_t rva = 0, cvar = 0;
    char perr[256] = {0};
    {
        char *a_def[] = { "cnwow-probe", "pin", "0x63716B8" };
        assert(parse_probe_pin_args(3, a_def, &rva, &cvar, &dur, perr, sizeof(perr)));
        assert(rva == 0x63716B8ULL && cvar == 0ULL && dur == CNWOW_PROBE_DEFAULT_PIN_MS);

        char *a_full[] = { "cnwow-probe", "pin-once", "0x63716B8", "0x6371600", "4500" };
        assert(parse_probe_pin_args(5, a_full, &rva, &cvar, &dur, perr, sizeof(perr)));
        assert(rva == 0x63716B8ULL && cvar == 0x6371600ULL && dur == 4500u);

        char *a_zero_cvar[] = { "cnwow-probe", "pin", "0x63716B8", "0", "1" };
        assert(parse_probe_pin_args(5, a_zero_cvar, &rva, &cvar, &dur, perr, sizeof(perr)));
        assert(rva == 0x63716B8ULL && cvar == 0ULL && dur == 1u);

        char *a_neg[] = { "cnwow-probe", "pin", "0x63716B8", "0x6371600", "-1" };
        assert(!parse_probe_pin_args(5, a_neg, &rva, &cvar, &dur, perr, sizeof(perr)) && perr[0] != '\0');

        char *a_unit[] = { "cnwow-probe", "pin", "0x63716B8", "0x6371600", "1200ms" };
        assert(!parse_probe_pin_args(5, a_unit, &rva, &cvar, &dur, perr, sizeof(perr)) && perr[0] != '\0');

        char *a_bad_cvar[] = { "cnwow-probe", "pin", "0x63716B8", "nothex", "3000" };
        assert(!parse_probe_pin_args(5, a_bad_cvar, &rva, &cvar, &dur, perr, sizeof(perr)) && perr[0] != '\0');

        char *a_extra[] = { "cnwow-probe", "pin", "0x63716B8", "0", "3000", "extra" };
        assert(!parse_probe_pin_args(6, a_extra, &rva, &cvar, &dur, perr, sizeof(perr)) && perr[0] != '\0');
    }

    /* 7. Finding 06: SIGINT/SIGTERM cancellation shares running_flag polarity (1=running, 0=stop) with core */
    probe_install_stop_handlers();
    assert(probe_is_running() && __atomic_load_n(&g_running, __ATOMIC_RELAXED) == 1);
    assert(raise(SIGINT) == 0);
    assert(!probe_is_running() && __atomic_load_n(&g_running, __ATOMIC_RELAXED) == 0);

    probe_install_stop_handlers();
    assert(probe_is_running());
    assert(raise(SIGTERM) == 0);
    assert(!probe_is_running() && __atomic_load_n(&g_running, __ATOMIC_RELAXED) == 0);
    printf("[OK] cnwow_probe 06 strict CLI arg parsing & SIGINT/SIGTERM shared running_flag polarity\n");
    return 0;
}
