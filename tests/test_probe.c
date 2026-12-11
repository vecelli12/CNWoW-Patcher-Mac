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
    return 0;
}
