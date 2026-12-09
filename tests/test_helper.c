#define CNWOW_HELPER_TEST 1
#include "../helper/cnwow_helper.c"

#include <assert.h>
#include <sys/wait.h>

static volatile sig_atomic_t g_child_got_term = 0;
static void child_on_term(int sig) { (void)sig; g_child_got_term = 1; }

static void extract_field(const char *line, const char *key, char *out, size_t cap) {
    out[0] = '\0';
    size_t klen = strlen(key);
    const char *p = line;
    while ((p = strstr(p, key)) != NULL) {
        if ((p == line || p[-1] == '\t') && p[klen] == '=') {
            const char *v = p + klen + 1;
            size_t n = 0;
            while (v[n] && v[n] != '\t' && v[n] != '\n' && n + 1 < cap) {
                out[n] = v[n];
                n++;
            }
            out[n] = '\0';
            return;
        }
        p += klen;
    }
}

static void assert_states(const char *exp_all, const char *exp_f, const char *exp_r,
                          const char *exp_rp, const char *label) {
    char buf[512], got_all[64], got_f[64], got_r[64], got_rp[16];
    pthread_mutex_lock(&g_lock);
    build_state_line_locked(buf, sizeof(buf));
    pthread_mutex_unlock(&g_lock);
    extract_field(buf, "uncensor", got_all, sizeof(got_all));
    extract_field(buf, "fstate", got_f, sizeof(got_f));
    extract_field(buf, "rstate", got_r, sizeof(got_r));
    extract_field(buf, "rpatch", got_rp, sizeof(got_rp));
    if (strcmp(got_all, exp_all) != 0 || strcmp(got_f, exp_f) != 0 ||
        strcmp(got_r, exp_r) != 0 || (exp_rp && strcmp(got_rp, exp_rp) != 0)) {
        fprintf(stderr, "FAIL [%s]: exp=(%s, f=%s, r=%s, rp=%s) got=(%s, f=%s, r=%s, rp=%s)\n  %s\n",
                label, exp_all, exp_f, exp_r, exp_rp ? exp_rp : "*",
                got_all, got_f, got_r, got_rp, buf);
        exit(1);
    }
}

static void test_region_fail_closed(const char *tmpdir) {
    char root[512], app_exec[600], wtf_dir[600], wtf_file[640], cmd[700];
    snprintf(root, sizeof(root), "%s/wow_reg/_retail_", tmpdir);
    snprintf(wtf_dir, sizeof(wtf_dir), "%s/WTF", root);
    snprintf(wtf_file, sizeof(wtf_file), "%s/Config.wtf", wtf_dir);
    snprintf(app_exec, sizeof(app_exec), "%s/World of Warcraft.app/Contents/MacOS/World of Warcraft", root);

    snprintf(cmd, sizeof(cmd), "rm -rf '%s/wow_reg' && mkdir -p '%s'", tmpdir, wtf_dir);
    assert(system(cmd) == 0);

    char portal[64] = {0};
    assert(classify_region(app_exec, portal, sizeof(portal)) == REGION_UNKNOWN);

    FILE *f = fopen(wtf_file, "w"); assert(f);
    fprintf(f, "SET textLocale \"zhCN\"\n");
    fclose(f);
    assert(classify_region(app_exec, portal, sizeof(portal)) == REGION_UNKNOWN);

    f = fopen(wtf_file, "w"); assert(f);
    fprintf(f, "SET portal \"\"\n");
    fclose(f);
    assert(classify_region(app_exec, portal, sizeof(portal)) == REGION_UNKNOWN);

    f = fopen(wtf_file, "w"); assert(f);
    fprintf(f, "SET portal \"US\"\n");
    fclose(f);
    assert(classify_region(app_exec, portal, sizeof(portal)) == REGION_NON_CN && strcmp(portal, "US") == 0);

    f = fopen(wtf_file, "w"); assert(f);
    fprintf(f, "SET portal \"US\"\nSET portal \"CN\"\n");
    fclose(f);
    assert(classify_region(app_exec, portal, sizeof(portal)) == REGION_CN && strcmp(portal, "CN") == 0);

    f = fopen(wtf_file, "w"); assert(f);
    fprintf(f, "SET portal \"CN\"\nSET portal \"\"\n");
    fclose(f);
    assert(classify_region(app_exec, portal, sizeof(portal)) == REGION_UNKNOWN);

    f = fopen(wtf_file, "w"); assert(f);
    fprintf(f, "SET portal \"CN\"\nSET portal \"CN\n");
    fclose(f);
    assert(classify_region(app_exec, portal, sizeof(portal)) == REGION_UNKNOWN);

    if (geteuid() != 0) {
        f = fopen(wtf_file, "w"); assert(f);
        fprintf(f, "SET portal \"CN\"\n");
        fclose(f);
        assert(chmod(wtf_file, 0000) == 0);
        assert(classify_region(app_exec, portal, sizeof(portal)) == REGION_PERM_DENIED);
        assert(chmod(wtf_file, 0644) == 0);
    }

    snprintf(cmd, sizeof(cmd), "rm -rf '%s/wow_reg'", tmpdir);
    assert(system(cmd) == 0);
    printf("  [OK] Fail-Closed region classification (missing/empty/unterminated/perm_denied/US/CN)\n");
}

static void test_state_matrix(void) {
    g_uncensor_enabled = true;
    g_proc_count = 0;
    assert_states("idle", "idle", "idle", "0", "idle");

    g_uncensor_enabled = false;
    assert_states("paused", "idle", "idle", "0", "paused no game");
    g_uncensor_enabled = true;

    memset(g_procs, 0, sizeof(g_procs));
    g_proc_count = 1;
    g_procs[0].flavor = CNWOW_FLAVOR_FOREVER;
    g_procs[0].pin_done = true; g_procs[0].pin_ok = true; g_procs[0].cvar_val_after = 0;
    assert_states("active", "active", "idle", "0", "forever verified");

    g_procs[0].cvar_val_after = -1;
    assert_states("locked", "locked", "idle", "0", "forever locked unread");

    g_procs[0].cvar_val_after = 1;
    assert_states("failed", "failed", "idle", "0", "forever missed");

    memset(g_procs, 0, sizeof(g_procs));
    g_procs[0].flavor = CNWOW_FLAVOR_FOREVER;
    g_procs[0].region_unknown = true;
    assert_states("region_unknown", "region_unknown", "idle", "0", "forever region_unknown");

    memset(g_procs, 0, sizeof(g_procs));
    g_procs[0].flavor = CNWOW_FLAVOR_FOREVER;
    g_procs[0].region_perm_denied = true;
    assert_states("perm_denied", "perm_denied", "idle", "0", "forever perm_denied");

    /* Dual: Retail need_restart + Forever active */
    memset(g_procs, 0, sizeof(g_procs));
    g_proc_count = 2;
    g_procs[0].flavor = CNWOW_FLAVOR_RETAIL; g_procs[0].need_restart = true;
    g_procs[1].flavor = CNWOW_FLAVOR_FOREVER;
    g_procs[1].pin_done = true; g_procs[1].pin_ok = true; g_procs[1].cvar_val_after = 0;
    assert_states("need_restart", "active", "need_restart", "0", "dual retail need_restart + forever active");

    /* Dual: Forever active + Retail perm_denied (perm_denied must surface over active) */
    memset(&g_procs[0], 0, sizeof(g_procs[0]));
    g_procs[0].flavor = CNWOW_FLAVOR_RETAIL; g_procs[0].region_perm_denied = true;
    assert_states("perm_denied", "active", "perm_denied", "0", "dual forever active + retail perm_denied");

    /* Dual: Forever active + Retail region_unknown */
    memset(&g_procs[0], 0, sizeof(g_procs[0]));
    g_procs[0].flavor = CNWOW_FLAVOR_RETAIL; g_procs[0].region_unknown = true;
    assert_states("region_unknown", "active", "region_unknown", "0", "dual forever active + retail region_unknown");

    /* Dual: Forever active + Retail locked */
    memset(&g_procs[0], 0, sizeof(g_procs[0]));
    g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
    g_procs[0].pin_done = true; g_procs[0].pin_ok = true; g_procs[0].cvar_val_after = -1;
    assert_states("locked", "active", "locked", "0", "dual forever active + retail locked");

    /* Dual: Forever active + Retail non_cn */
    memset(&g_procs[0], 0, sizeof(g_procs[0]));
    g_procs[0].flavor = CNWOW_FLAVOR_RETAIL; g_procs[0].non_cn_skipped = true;
    assert_states("active", "active", "non_cn", "0", "dual forever active + retail non_cn");

    /* Same-flavor dual Forever: active + paused -> partial */
    memset(g_procs, 0, sizeof(g_procs));
    g_procs[0].flavor = CNWOW_FLAVOR_FOREVER;
    g_procs[0].pin_done = true; g_procs[0].pin_ok = true; g_procs[0].cvar_val_after = 0;
    g_procs[1].flavor = CNWOW_FLAVOR_FOREVER;
    g_procs[1].paused_launch = true;
    assert_states("partial", "partial", "idle", "0", "2x forever active + paused -> partial");

    /* Same-flavor dual Retail: 1 patched + 1 still scanning MUST report rpatch=4 (partial #12) */
    memset(g_procs, 0, sizeof(g_procs));
    g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
    g_procs[0].pin_done = true; g_procs[0].pin_ok = true; g_procs[0].cvar_val_after = 0;
    g_procs[0].retail_patched = true;
    g_procs[1].flavor = CNWOW_FLAVOR_RETAIL;
    g_procs[1].pin_done = true; g_procs[1].pin_ok = true; g_procs[1].cvar_val_after = 0;
    assert_states("active", "idle", "active", "4", "2x retail 1 patched + 1 scanning -> partial");

    g_procs[1].retail_gave_up = true;
    assert_states("active", "idle", "active", "4", "2x retail rpatch partial");

    g_procs[1].retail_write_failed = true;
    assert_states("active", "idle", "active", "3", "2x retail rpatch write_failed");

    /* Same-flavor dual Retail: 1 patched + 1 need_restart or calibrating MUST NOT degrade rpatch to 4 */
    memset(g_procs, 0, sizeof(g_procs));
    g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
    g_procs[0].pin_done = true; g_procs[0].pin_ok = true; g_procs[0].cvar_val_after = 0;
    g_procs[0].retail_patched = true;
    g_procs[1].flavor = CNWOW_FLAVOR_RETAIL;
    g_procs[1].need_restart = true;
    assert_states("need_restart", "idle", "need_restart", "1", "2x retail 1 patched + 1 need_restart -> rpatch=1");

    g_procs[1].need_restart = false;
    g_procs[1].calibrating = true;
    assert_states("calibrating", "idle", "calibrating", "1", "2x retail 1 patched + 1 calibrating -> rpatch=1");

    /* Same-flavor dual Retail: need_restart + perm_denied MUST still report perm=1 (#12) */
    memset(g_procs, 0, sizeof(g_procs));
    g_procs[0].flavor = CNWOW_FLAVOR_RETAIL; g_procs[0].need_restart = true;
    g_procs[1].flavor = CNWOW_FLAVOR_RETAIL; g_procs[1].region_perm_denied = true;
    assert_states("need_restart", "idle", "need_restart", "0", "2x retail need_restart + perm_denied");
    {
        char buf[512], got_perm[16];
        pthread_mutex_lock(&g_lock);
        build_state_line_locked(buf, sizeof(buf));
        pthread_mutex_unlock(&g_lock);
        extract_field(buf, "perm", got_perm, sizeof(got_perm));
        assert(strcmp(got_perm, "1") == 0);
    }

    /* Flavor allowlist: ONLY Retail & Forever are supported */
    assert(is_supported_flavor(CNWOW_FLAVOR_RETAIL));
    assert(is_supported_flavor(CNWOW_FLAVOR_FOREVER));
    assert(!is_supported_flavor(CNWOW_FLAVOR_CLASSIC));
    assert(!is_supported_flavor(CNWOW_FLAVOR_CLASSIC_ERA));
    assert(!is_supported_flavor(CNWOW_FLAVOR_CLASSIC_TITAN));
    assert(!is_supported_flavor(CNWOW_FLAVOR_ANNIVERSARY));
    assert(!is_supported_flavor(CNWOW_FLAVOR_OTHER));
    assert(!is_supported_flavor(CNWOW_FLAVOR_UNKNOWN));

    /* Unsupported flavor (e.g., Classic) MUST NOT pollute game/procs/uncensor/fstate/rstate */
    memset(g_procs, 0, sizeof(g_procs));
    g_proc_count = 1;
    g_procs[0].flavor = CNWOW_FLAVOR_CLASSIC;
    g_procs[0].unsupported_flavor_skipped = true;
    assert_states("idle", "idle", "idle", "0", "classic unsupported skipped alone");
    {
        char buf[512], got_game[16], got_procs[16];
        pthread_mutex_lock(&g_lock);
        build_state_line_locked(buf, sizeof(buf));
        pthread_mutex_unlock(&g_lock);
        extract_field(buf, "game", got_game, sizeof(got_game));
        extract_field(buf, "procs", got_procs, sizeof(got_procs));
        assert(strcmp(got_game, "0") == 0 && strcmp(got_procs, "0") == 0);
    }

    /* Dual: Forever active + Classic skipped -> Forever unaffected, procs=1 */
    g_proc_count = 2;
    g_procs[1].flavor = CNWOW_FLAVOR_FOREVER;
    g_procs[1].pin_done = true; g_procs[1].pin_ok = true; g_procs[1].cvar_val_after = 0;
    assert_states("active", "active", "idle", "0", "forever active + classic skipped");
    {
        char buf[512], got_procs[16];
        pthread_mutex_lock(&g_lock);
        build_state_line_locked(buf, sizeof(buf));
        pthread_mutex_unlock(&g_lock);
        extract_field(buf, "procs", got_procs, sizeof(got_procs));
        assert(strcmp(got_procs, "1") == 0);
    }

    g_proc_count = 0;
    printf("  [OK] 17 per-flavor, allowlist & aggregate state/rpatch matrices passed\n");
}

static void test_socket_framing_and_outbuf(void) {
    client_slot_t c;
    memset(&c, 0, sizeof(c));
    char lines[16][CLIENT_INBUF_CAP];

    const char *stream = "WAKE\r\nENABLED\t0\nPING";
    int total = 0;
    char got[8][64];
    for (size_t i = 0; i < strlen(stream); i++) {
        size_t cons = 0;
        int k = extract_client_lines(&c, stream + i, 1, false, lines, 16, &cons);
        assert(cons == 1);
        for (int j = 0; j < k; j++) snprintf(got[total++], sizeof(got[0]), "%s", lines[j]);
    }
    assert(total == 2);
    size_t eof_cons = 0;
    assert(extract_client_lines(&c, "", 0, true, lines, 16, &eof_cons) == 1);
    snprintf(got[total++], sizeof(got[0]), "%s", lines[0]);
    assert(total == 3);
    assert(strcmp(got[0], "WAKE") == 0);
    assert(strcmp(got[1], "ENABLED\t0") == 0);
    assert(strcmp(got[2], "PING") == 0);

    /* Burst > 16 lines in one chunk (16 PING + 1 ENABLED 0): MUST NOT drop 17th command! */
    memset(&c, 0, sizeof(c));
    char burst[512];
    burst[0] = '\0';
    for (int i = 0; i < 16; i++) strcat(burst, "PING\n");
    strcat(burst, "ENABLED\t0\n");
    size_t blen = strlen(burst);
    size_t boff = 0;
    int total_burst = 0;
    char last_cmd[64] = {0};
    while (boff < blen) {
        size_t cons = 0;
        int k = extract_client_lines(&c, burst + boff, blen - boff, false, lines, 16, &cons);
        assert(cons > 0 && k > 0);
        for (int j = 0; j < k; j++) snprintf(last_cmd, sizeof(last_cmd), "%s", lines[j]);
        total_burst += k;
        boff += cons;
    }
    assert(total_burst == 17 && strcmp(last_cmd, "ENABLED\t0") == 0);

    /* Overlong garbage line discarded cleanly */
    memset(&c, 0, sizeof(c));
    char huge[1500];
    memset(huge, 'A', sizeof(huge));
    assert(extract_client_lines(&c, huge, sizeof(huge), false, lines, 16, NULL) == 0 && c.in_discard);
    const char *tail = "BBB\nWAKE\n";
    assert(extract_client_lines(&c, tail, strlen(tail), false, lines, 16, NULL) == 1);
    assert(strcmp(lines[0], "WAKE") == 0 && !c.in_discard);

    /* Non-blocking outbound short-write buffering + flush drain */
    int sv[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    int tiny = 4096;
    setsockopt(sv[0], SOL_SOCKET, SO_SNDBUF, &tiny, sizeof(tiny));
    setsockopt(sv[1], SOL_SOCKET, SO_RCVBUF, &tiny, sizeof(tiny));
    fcntl(sv[0], F_SETFL, O_NONBLOCK);
    fcntl(sv[1], F_SETFL, O_NONBLOCK);

    memset(&c, 0, sizeof(c));
    c.fd = sv[0];
    char payload[256];
    memset(payload, 'X', sizeof(payload) - 1);
    payload[sizeof(payload) - 1] = '\n';
    size_t queued = 0;
    for (int i = 0; i < 64 && c.outlen == 0; i++) {
        queue_to_client_locked(&c, payload, sizeof(payload));
        assert(!c.dead);
        queued += sizeof(payload);
    }
    assert(c.outlen > 0 && !c.dead);

    size_t recvd = 0;
    char rbuf[4096];
    for (int iter = 0; iter < 50 && (c.outlen > 0 || recvd < queued); iter++) {
        while (1) {
            ssize_t r = recv(sv[1], rbuf, sizeof(rbuf), 0);
            if (r > 0) recvd += (size_t)r;
            else break;
        }
        flush_client_outbuf_locked(&c);
    }
    assert(c.outlen == 0 && !c.dead && recvd == queued);
    close(sv[0]); close(sv[1]);
    /* Exact command matching (#24) & LaunchDaemon-only invariant: QUIT is ignored, trailing garbage rejected */
    __atomic_store_n(&g_running, 1, __ATOMIC_RELAXED);
    g_uncensor_enabled = true;
    handle_client_cmd(-1, "QUIT");
    handle_client_cmd(-1, "QUIT_EXTRA");
    assert(helper_is_running());
    handle_client_cmd(-1, "ENABLED\t0_extra");
    assert(g_uncensor_enabled);
    handle_client_cmd(-1, "ENABLED\t0");
    assert(!g_uncensor_enabled);
    g_uncensor_enabled = true;

    printf("  [OK] socket framing, overlong drop, EOF flush & non-blocking outbuf (%zu bytes)\n", recvd);
}

static int g_eio_read_calls = 0;
static ssize_t mock_read_eio_after_first_line(int fd, void *buf, size_t len) {
    (void)len;
    g_eio_read_calls++;
    if (g_eio_read_calls > 1) {
        errno = EIO;
        return -1;
    }
    /* Read strictly up to the first '\n' so record #1 is seen before mid-stream EIO */
    char *dst = (char *)buf;
    size_t n = 0;
    while (n < 64) {
        char c = 0;
        ssize_t r = read(fd, &c, 1);
        if (r <= 0) break;
        dst[n++] = c;
        if (c == '\n') break;
    }
    return (ssize_t)n;
}

static bool read_file_bytes(const char *path, char *out, size_t cap, size_t *out_len) {
    int fd = open(path, O_RDONLY | O_NOFOLLOW);
    if (fd < 0) return false;
    ssize_t n = read(fd, out, cap);
    close(fd);
    if (n < 0 || (size_t)n >= cap) return false;
    out[n] = '\0';
    *out_len = (size_t)n;
    return true;
}

static void test_offset_cache(const char *tmpdir) {
    char dir[512], cfile[560], cmd[640];
    snprintf(dir, sizeof(dir), "%s/cache_t", tmpdir);
    snprintf(cfile, sizeof(cfile), "%s/offsets.tsv", dir);
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
    assert(system(cmd) == 0);

    uid_t my_uid = default_cache_required_uid();
    g_offset_count = 0;
    g_cache_load_degraded = false;
    bool ev = false;
    assert(add_offset_locked("BUILTIN-FOREVER", 0x1000, 0x1008, &ev) && !ev);
    assert(add_offset_locked("BUILTIN-RETAIL",  0x2000, 0x2008, &ev) && !ev);
    for (int i = 0; i < MAX_OFFSETS - BUILTIN_OFFSETS; i++) {
        char u[40];
        snprintf(u, sizeof(u), "DYN-%04d", i);
        assert(add_offset_locked(u, (uint64_t)(0x3000 + i), 0, &ev) && !ev);
    }
    assert(add_offset_locked("DYN-NEWEST", 0x9999, 0x9990, &ev) && ev);
    assert(strcmp(g_offsets[0].uuid, "BUILTIN-FOREVER") == 0);
    assert(strcmp(g_offsets[1].uuid, "BUILTIN-RETAIL") == 0);
    uint64_t rva = 0, cptr = 0;
    assert(!lookup_offset_locked("DYN-0000", &rva, &cptr));
    assert(lookup_offset_locked("DYN-NEWEST", &rva, &cptr) && rva == 0x9999 && cptr == 0x9990);

    assert(save_offsets_to_path_locked(dir, cfile));
    assert(!save_offsets_to_path_locked("/nonexistent_cnwow_dir/sub", "/nonexistent_cnwow_dir/sub/x"));

    /* Legacy 2-column disk cache MUST NOT overwrite built-in verified entries or clear cvar_ptr_rva (#05) */
    {
        FILE *lf = fopen(cfile, "w");
        assert(lf);
        fprintf(lf, "BUILTIN-FOREVER\t0xDEAD\n");
        fprintf(lf, "BUILTIN-RETAIL\t0xBEEF\t0x0\n");
        fprintf(lf, "DYN-NEWEST\t0x9999\n");
        fclose(lf);
        assert(load_offsets_from_dir_ex_locked(dir, cfile, my_uid, NULL) == CACHE_LOAD_OK);
        assert(lookup_offset_locked("BUILTIN-FOREVER", &rva, &cptr) && rva == 0x1000 && cptr == 0x1008);
        assert(lookup_offset_locked("BUILTIN-RETAIL", &rva, &cptr) && rva == 0x2000 && cptr == 0x2008);
        /* Dynamic entry with existing non-zero cvar_ptr_rva also preserves it on 2-column reload */
        assert(lookup_offset_locked("DYN-NEWEST", &rva, &cptr) && rva == 0x9999 && cptr == 0x9990);
        assert(!add_offset_locked("", 0x1000, 0x1008, NULL));

        /* Corrupted / zero-RVA / garbage lines in offsets.tsv MUST be safely ignored without hurting valid entries */
        lf = fopen(cfile, "w");
        assert(lf);
        fprintf(lf, "NOT_A_VALID_LINE\nZERO-UUID\t0x0\t0x100\n\t\nCORRUPT-HEX\tzzzz\nGOOD-EXTRA\t0xABCD\t0xABC0\n");
        fclose(lf);
        assert(load_offsets_from_dir_ex_locked(dir, cfile, my_uid, NULL) == CACHE_LOAD_OK);
        assert(!lookup_offset_locked("NOT_A_VALID_LINE", &rva, &cptr));
        assert(!lookup_offset_locked("ZERO-UUID", &rva, &cptr));
        assert(!lookup_offset_locked("CORRUPT-HEX", &rva, &cptr));
        assert(lookup_offset_locked("GOOD-EXTRA", &rva, &cptr) && rva == 0xABCD && cptr == 0xABC0);
        assert(lookup_offset_locked("BUILTIN-FOREVER", &rva, &cptr) && rva == 0x1000 && cptr == 0x1008);
    }

    /* R6 P1 #1: Verified cache directory gate — NEVER follow symlink dir or chown/chmod/modify anomalous paths! */
    {
        char target_dir[512], target_file[560], link_dir[512], link_file[560];
        snprintf(target_dir, sizeof(target_dir), "%s/cache_sym_target", tmpdir);
        snprintf(target_file, sizeof(target_file), "%s/offsets.tsv", target_dir);
        snprintf(link_dir, sizeof(link_dir), "%s/cache_sym_link", tmpdir);
        snprintf(link_file, sizeof(link_file), "%s/offsets.tsv", link_dir);
        snprintf(cmd, sizeof(cmd), "rm -rf '%s' '%s'", target_dir, link_dir);
        assert(system(cmd) == 0);

        assert(mkdir(target_dir, 0700) == 0 && chmod(target_dir, 0700) == 0);
        FILE *tf = fopen(target_file, "w");
        assert(tf);
        fputs("KEEP_TARGET_INTACT\n", tf);
        fclose(tf);
        assert(chmod(target_file, 0600) == 0);
        struct stat st_before, fst_before;
        assert(stat(target_dir, &st_before) == 0 && stat(target_file, &fst_before) == 0);
        assert(symlink(target_dir, link_dir) == 0);

        bool save_ok = true;
        assert(load_offsets_at_ex(link_dir, link_file, my_uid, NULL, &save_ok) == CACHE_LOAD_FAILED && !save_ok);
        g_cache_load_degraded = false;
        assert(!save_offsets_to_path_ex_locked(link_dir, link_file, my_uid, NULL));

        struct stat st_after, fst_after, lst_link;
        assert(lstat(link_dir, &lst_link) == 0 && S_ISLNK(lst_link.st_mode));
        assert(stat(target_dir, &st_after) == 0 && stat(target_file, &fst_after) == 0);
        assert((st_after.st_mode & 07777) == 0700 && st_after.st_uid == st_before.st_uid && st_after.st_gid == st_before.st_gid);
        assert((fst_after.st_mode & 07777) == 0600 && fst_after.st_uid == fst_before.st_uid);
        char tbuf[64] = {0};
        size_t tlen = 0;
        assert(read_file_bytes(target_file, tbuf, sizeof(tbuf), &tlen));
        assert(strcmp(tbuf, "KEEP_TARGET_INTACT\n") == 0);

        /* Regular file in place of cache directory -> rejected without changing mode or content */
        unlink(link_dir);
        FILE *rf = fopen(link_dir, "w"); assert(rf); fputs("NOT_A_DIR", rf); fclose(rf);
        assert(chmod(link_dir, 0600) == 0);
        assert(!save_offsets_to_path_ex_locked(link_dir, link_file, my_uid, NULL));
        assert(stat(link_dir, &st_after) == 0 && S_ISREG(st_after.st_mode) && (st_after.st_mode & 07777) == 0600);
        assert(read_file_bytes(link_dir, tbuf, sizeof(tbuf), &tlen) && strcmp(tbuf, "NOT_A_DIR") == 0);
        unlink(link_dir);

        /* Group/world-writable cache directory (0777) -> rejected without chmodding to 0755! */
        assert(mkdir(link_dir, 0777) == 0 && chmod(link_dir, 0777) == 0);
        assert(load_offsets_at_ex(link_dir, link_file, my_uid, NULL, &save_ok) == CACHE_LOAD_FAILED && !save_ok);
        g_cache_load_degraded = false;
        assert(!save_offsets_to_path_ex_locked(link_dir, link_file, my_uid, NULL));
        assert(stat(link_dir, &st_after) == 0 && (st_after.st_mode & 07777) == 0777);
        assert(access(link_file, F_OK) != 0);

        /* Ownership mismatch (required_uid != st_uid) -> rejected without chown/chmod/write! */
        assert(chmod(link_dir, 0755) == 0);
        uid_t other_uid = (my_uid == 0) ? (uid_t)501 : (uid_t)0;
        assert(load_offsets_at_ex(link_dir, link_file, other_uid, NULL, &save_ok) == CACHE_LOAD_FAILED && !save_ok);
        g_cache_load_degraded = false;
        assert(!save_offsets_to_path_ex_locked(link_dir, link_file, other_uid, NULL));
        assert(access(link_file, F_OK) != 0);

        /* Symlink at offsets.tsv inside a valid cache directory -> rejected without touching decoy! */
        assert(symlink(target_file, link_file) == 0);
        assert(load_offsets_at_ex(link_dir, link_file, my_uid, NULL, &save_ok) == CACHE_LOAD_FAILED && !save_ok);
        g_cache_load_degraded = false;
        assert(!save_offsets_to_path_ex_locked(link_dir, link_file, my_uid, NULL));
        assert(read_file_bytes(target_file, tbuf, sizeof(tbuf), &tlen) && strcmp(tbuf, "KEEP_TARGET_INTACT\n") == 0);

        snprintf(cmd, sizeof(cmd), "rm -rf '%s' '%s'", target_dir, link_dir);
        assert(system(cmd) == 0);
    }

    /* R6 P2 #6: Mid-read EIO and unreadable offsets.tsv MUST preserve original file byte-for-byte
     * across startup AND subsequent persistence attempts, then recover BOTH records once readable! */
    {
        char eio_dir[512], eio_file[560];
        snprintf(eio_dir, sizeof(eio_dir), "%s/cache_eio", tmpdir);
        snprintf(eio_file, sizeof(eio_file), "%s/offsets.tsv", eio_dir);
        snprintf(cmd, sizeof(cmd), "rm -rf '%s'", eio_dir);
        assert(system(cmd) == 0);

        /* First boot with missing dir/file -> CACHE_LOAD_MISSING, creates initial file cleanly */
        bool save_ok = false;
        assert(load_offsets_at_ex(eio_dir, eio_file, my_uid, NULL, &save_ok) == CACHE_LOAD_MISSING && save_ok);

        /* Write 2 dynamic records and capture exact pre-fault bytes */
        assert(add_offset_locked("DYN-REC-ONE", 0x6111118ULL, 0x6111100ULL, NULL));
        assert(add_offset_locked("DYN-REC-TWO", 0x6222228ULL, 0x6222200ULL, NULL));
        assert(save_offsets_to_path_ex_locked(eio_dir, eio_file, my_uid, NULL));

        char orig_bytes[4096] = {0}, post_bytes[4096] = {0};
        size_t orig_len = 0, post_len = 0;
        assert(read_file_bytes(eio_file, orig_bytes, sizeof(orig_bytes), &orig_len) && orig_len > 0);

        /* Fault A: Mid-read EIO right after DYN-REC-ONE during startup load */
        g_eio_read_calls = 0;
        save_ok = true;
        assert(load_offsets_at_ex(eio_dir, eio_file, my_uid, mock_read_eio_after_first_line, &save_ok) == CACHE_LOAD_FAILED);
        assert(!save_ok && g_cache_load_degraded);
        /* Subsequent persistence while EIO persists MUST also refuse to overwrite original file! */
        assert(add_offset_locked("DYN-SESSION-NEW", 0x6333338ULL, 0x6333300ULL, NULL));
        g_eio_read_calls = 0;
        assert(!save_offsets_to_path_ex_locked(eio_dir, eio_file, my_uid, mock_read_eio_after_first_line));
        assert(read_file_bytes(eio_file, post_bytes, sizeof(post_bytes), &post_len));
        assert(post_len == orig_len && memcmp(post_bytes, orig_bytes, orig_len) == 0);

        /* Recovery from Fault A: read succeeds again -> BOTH original records recovered & usable! */
        assert(recover_degraded_cache_locked(eio_dir, eio_file, my_uid, NULL) && !g_cache_load_degraded);
        assert(lookup_offset_locked("DYN-REC-ONE", &rva, &cptr) && rva == 0x6111118ULL && cptr == 0x6111100ULL);
        assert(lookup_offset_locked("DYN-REC-TWO", &rva, &cptr) && rva == 0x6222228ULL && cptr == 0x6222200ULL);
        assert(lookup_offset_locked("DYN-SESSION-NEW", &rva, &cptr) && rva == 0x6333338ULL);

        /* Fault B: Entire file unreadable (mode 0000 when non-root, or group-writable 0666 when root) */
        /* Re-write exact original 2-record snapshot first */
        g_offset_count = 0;
        (void)load_offsets_at_ex(eio_dir, eio_file, my_uid, NULL, NULL);
        g_offset_count = BUILTIN_OFFSETS;
        assert(add_offset_locked("DYN-REC-ONE", 0x6111118ULL, 0x6111100ULL, NULL));
        assert(add_offset_locked("DYN-REC-TWO", 0x6222228ULL, 0x6222200ULL, NULL));
        assert(save_offsets_to_path_ex_locked(eio_dir, eio_file, my_uid, NULL));
        assert(read_file_bytes(eio_file, orig_bytes, sizeof(orig_bytes), &orig_len));

        mode_t fault_mode = (geteuid() == 0) ? 0666 : 0000;
        assert(chmod(eio_file, fault_mode) == 0);
        save_ok = true;
        assert(load_offsets_at_ex(eio_dir, eio_file, my_uid, NULL, &save_ok) == CACHE_LOAD_FAILED && !save_ok);
        assert(!save_offsets_to_path_ex_locked(eio_dir, eio_file, my_uid, NULL));
        assert(chmod(eio_file, 0644) == 0);
        assert(read_file_bytes(eio_file, post_bytes, sizeof(post_bytes), &post_len));
        assert(post_len == orig_len && memcmp(post_bytes, orig_bytes, orig_len) == 0);

        /* Restore read -> both records immediately usable */
        assert(recover_degraded_cache_locked(eio_dir, eio_file, my_uid, NULL));
        assert(lookup_offset_locked("DYN-REC-ONE", &rva, &cptr) && rva == 0x6111118ULL);
        assert(lookup_offset_locked("DYN-REC-TWO", &rva, &cptr) && rva == 0x6222228ULL);

        snprintf(cmd, sizeof(cmd), "rm -rf '%s'", eio_dir);
        assert(system(cmd) == 0);
    }

    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
    assert(system(cmd) == 0);
    printf("  [OK] verified cache dir (*at + O_NOFOLLOW), EIO/unreadable byte-preserving load & 64-entry eviction\n");
}

static void wait_lockfile_ready(const char *pid_path, pid_t child) {
    struct stat st;
    for (int i = 0; i < 300; i++) {
        int wst = 0;
        assert(waitpid(child, &wst, WNOHANG) == 0);
        if (stat(pid_path, &st) == 0 && st.st_size > 0) return;
        usleep(10000);
    }
    assert(!"timed out waiting for child helper to acquire lockfile");
}

static void test_instance_lock(const char *tmpdir, const char *fake_helper_bin) {
    assert(cnwow_is_helper_exe_path("/Library/PrivilegedHelperTools/com.cnwow.patcher.helper"));
    assert(cnwow_is_helper_exe_path("/Applications/CN-WoW Patcher.app/Contents/Helpers/cnwow-helper"));
    assert(!cnwow_is_helper_exe_path("/Applications/Safari.app/Contents/MacOS/Safari"));
    assert(!cnwow_is_helper_exe_path("/tmp/cnwow-helper-evil"));
    assert(!cnwow_is_helper_exe_path(""));
    assert(!cnwow_is_helper_exe_path(NULL));

    uid_t my_uid = geteuid();
    assert(!cnwow_is_verified_helper_pid(-1, 1, my_uid));
    assert(!cnwow_is_verified_helper_pid(0, 1, my_uid));
    assert(!cnwow_is_verified_helper_pid(1, 1, my_uid));
    assert(!cnwow_is_verified_helper_pid(getpid(), 1, my_uid));

    char pid_path[512], decoy_path[512], fifo_path[512];
    snprintf(pid_path, sizeof(pid_path), "%s/lock.pid", tmpdir);
    snprintf(decoy_path, sizeof(decoy_path), "%s/decoy.txt", tmpdir);
    snprintf(fifo_path, sizeof(fifo_path), "%s/lock.fifo", tmpdir);
    unlink(pid_path); unlink(decoy_path); unlink(fifo_path);

    /* 1. Reused PID (/bin/sleep) in unlocked stale PID file MUST NOT be signaled */
    {
        pid_t victim = fork();
        assert(victim >= 0);
        if (victim == 0) { execl("/bin/sleep", "sleep", "30", (char *)NULL); _exit(127); }
        uint64_t vst = 0;
        char vexe[512] = {0};
        for (int i = 0; i < 200; i++) {
            if (cnwow_query_proc_info(victim, &vst, NULL, vexe, sizeof(vexe)) && strstr(vexe, "/sleep") != NULL) break;
            usleep(10000);
        }
        assert(cnwow_query_proc_info(victim, &vst, NULL, NULL, 0));
        assert(!cnwow_is_verified_helper_pid(victim, vst, my_uid));

        FILE *f = fopen(pid_path, "w"); assert(f);
        fprintf(f, "%d %llu\n", (int)victim, (unsigned long long)vst);
        fclose(f);

        int fd = cnwow_acquire_instance_lock(pid_path, my_uid);
        assert(fd >= 0);
        int st = 0;
        assert(waitpid(victim, &st, WNOHANG) == 0 && kill(victim, 0) == 0);

        struct stat st1, st2;
        assert(stat(pid_path, &st1) == 0);
        cnwow_release_instance_lock(&fd);
        assert(stat(pid_path, &st2) == 0 && st2.st_ino == st1.st_ino && st2.st_size == 0);

        kill(victim, SIGKILL); waitpid(victim, &st, 0);
    }

    /* 2. Symlink & FIFO rejected immediately without blocking or touching decoy */
    {
        unlink(pid_path);
        FILE *df = fopen(decoy_path, "w"); assert(df); fputs("SAFE", df); fclose(df);
        assert(symlink(decoy_path, pid_path) == 0);
        assert(cnwow_acquire_instance_lock(pid_path, my_uid) < 0);
        unlink(pid_path);
        char chk[16] = {0};
        df = fopen(decoy_path, "r"); assert(df); assert(fread(chk, 1, 4, df) == 4); fclose(df);
        assert(strcmp(chk, "SAFE") == 0);
        unlink(decoy_path);

        assert(mkfifo(fifo_path, 0644) == 0);
        uint64_t t0 = helper_monotonic_ms();
        assert(cnwow_acquire_instance_lock(fifo_path, my_uid) < 0);
        assert(helper_monotonic_ms() - t0 < 500);
        unlink(fifo_path);
    }

    /* 3. Non-root spoofed lockfile rejected when required_uid == 0 */
    if (my_uid != 0) {
        unlink(pid_path);
        FILE *f = fopen(pid_path, "w"); assert(f); fprintf(f, "99999 12345\n"); fclose(f);
        assert(cnwow_acquire_instance_lock(pid_path, 0) < 0);
        unlink(pid_path);
    }

    /* 4. Wrong start_time_us NOT killed even for cnwow-helper basename */
    {
        unlink(pid_path);
        pid_t child = fork();
        assert(child >= 0);
        if (child == 0) { execl(fake_helper_bin, "cnwow-helper", "--wrong-start", pid_path, (char *)NULL); _exit(127); }
        wait_lockfile_ready(pid_path, child);
        assert(cnwow_acquire_instance_lock(pid_path, my_uid) < 0);
        int st = 0;
        assert(waitpid(child, &st, WNOHANG) == 0 && kill(child, 0) == 0);
        kill(child, SIGKILL); waitpid(child, &st, 0);
    }

    /* 5. Verified live cnwow-helper cleanly replaced via SIGTERM on exact same inode */
    {
        unlink(pid_path);
        pid_t child = fork();
        assert(child >= 0);
        if (child == 0) { execl(fake_helper_bin, "cnwow-helper", "--real-lock", pid_path, (char *)NULL); _exit(127); }
        wait_lockfile_ready(pid_path, child);
        struct stat st_b, st_a;
        assert(stat(pid_path, &st_b) == 0);
        int fd = cnwow_acquire_instance_lock(pid_path, my_uid);
        assert(fd >= 0);
        assert(stat(pid_path, &st_a) == 0 && st_a.st_ino == st_b.st_ino);
        int st = 0;
        assert(waitpid(child, &st, 0) == child && WIFEXITED(st) && WEXITSTATUS(st) == 42);
        cnwow_release_instance_lock(&fd);
    }

    unlink(pid_path);
    printf("  [OK] instance_lock: reused PID, symlink, FIFO, UID, wrong start_us & verified handoff\n");
}

static void test_retail_state_machine(void) {
    /* 1. Cold start replay (PID 19131 scenario): raw at 3.0s, parsed #1 at 3.2s, parsed #2 late at 8.0s */
    {
        tracked_proc_t p;
        memset(&p, 0, sizeof(p));
        p.flavor = CNWOW_FLAVOR_RETAIL;
        p.launch_ms = 1000;

        bool urgent = false, bcast = false;
        assert(retail_plan_next(&p, 1000, &urgent, NULL) == RETAIL_PLAN_SCAN_INITIAL && urgent);
        p.last_retail_scan_ms = 1000;

        /* Within 150ms fast window: wait */
        urgent = false;
        assert(retail_plan_next(&p, 1100, &urgent, NULL) == RETAIL_PLAN_WAIT && urgent);

        /* Raw copy only at t=4000 (age=3.0s) */
        cnwow_retail_scan_t st = { .patched = 1, .raw_matched = 1, .parsed_matched = 0 };
        assert(retail_apply_scan_result(&p, RETAIL_PLAN_SCAN_INITIAL, &st, 4000, &bcast) == RETAIL_EVT_RAW_ONLY);
        assert(!p.retail_patched && !p.retail_done && p.retail_raw_seen && !bcast);

        /* 1st parsed copy at t=4200 (age=3.2s): MUST NOT stop or jump straight to 1.2s blind sleep */
        st = (cnwow_retail_scan_t){ .patched = 1, .raw_matched = 1, .parsed_matched = 1 };
        assert(retail_apply_scan_result(&p, RETAIL_PLAN_SCAN_INITIAL, &st, 4200, &bcast) == RETAIL_EVT_FIRST_PARSED);
        assert(p.retail_patched && !p.retail_done && p.retail_parsed_peak == 1 && bcast);

        /* Post-scan 250ms breather respected */
        urgent = false;
        assert(retail_plan_next(&p, 4350, &urgent, NULL) == RETAIL_PLAN_WAIT && urgent);
        urgent = false;
        assert(retail_plan_next(&p, 4450, &urgent, NULL) == RETAIL_PLAN_SCAN_INITIAL && urgent);

        /* No new copy yet -> silent (no log spam), keeps listening */
        st = (cnwow_retail_scan_t){ .patched = 0, .raw_matched = 1, .parsed_matched = 1 };
        assert(retail_apply_scan_result(&p, RETAIL_PLAN_SCAN_INITIAL, &st, 4650, &bcast) == RETAIL_EVT_NONE);
        assert(!p.retail_done && !bcast);

        /* Late cold-boot 2nd parsed copy arrives at t=9000 (4.8s after 1st parsed) */
        urgent = false;
        assert(retail_plan_next(&p, 8800, &urgent, NULL) == RETAIL_PLAN_SCAN_INITIAL && urgent);
        st = (cnwow_retail_scan_t){ .patched = 1, .raw_matched = 1, .parsed_matched = 2 };
        assert(retail_apply_scan_result(&p, RETAIL_PLAN_SCAN_INITIAL, &st, 9000, &bcast) == RETAIL_EVT_EXTRA_PARSED);
        assert(p.retail_parsed_peak == 2 && !p.retail_done && p.parsed_confirm_at_ms == 9000 + RETAIL_CONFIRM_DELAY_MS);

        /* Confirm wait -> confirm run -> clean completion */
        urgent = false;
        assert(retail_plan_next(&p, 10000, &urgent, NULL) == RETAIL_PLAN_WAIT && urgent);
        urgent = false;
        assert(retail_plan_next(&p, 10500, &urgent, NULL) == RETAIL_PLAN_SCAN_CONFIRM && urgent);
        st = (cnwow_retail_scan_t){ .patched = 0, .raw_matched = 1, .parsed_matched = 2 };
        assert(retail_apply_scan_result(&p, RETAIL_PLAN_SCAN_CONFIRM, &st, 10700, &bcast) == RETAIL_EVT_CONFIRM_DONE);
        assert(p.retail_done);

        urgent = false;
        assert(retail_plan_next(&p, 11000, &urgent, NULL) == RETAIL_PLAN_WAIT && !urgent);
    }

    /* 2. Warm start with confirm re-arm when memory is still changing */
    {
        tracked_proc_t p;
        memset(&p, 0, sizeof(p));
        p.flavor = CNWOW_FLAVOR_RETAIL;
        p.launch_ms = 1000;

        bool bcast = false;
        cnwow_retail_scan_t st = { .patched = 3, .raw_matched = 1, .parsed_matched = 2 };
        assert(retail_apply_scan_result(&p, RETAIL_PLAN_SCAN_INITIAL, &st, 3500, &bcast) == RETAIL_EVT_FIRST_PARSED);
        assert(p.retail_parsed_peak == 2 && !p.retail_done && p.parsed_confirm_at_ms == 5000);

        /* Confirm catches 1 extra change -> re-arms another confirm pass instead of stopping */
        st = (cnwow_retail_scan_t){ .patched = 1, .raw_matched = 1, .parsed_matched = 2 };
        assert(retail_apply_scan_result(&p, RETAIL_PLAN_SCAN_CONFIRM, &st, 5200, &bcast) == RETAIL_EVT_CONFIRM_REARMED);
        assert(!p.retail_done && p.parsed_confirm_at_ms == 6700);

        /* 2nd confirm sees 0 hits (e.g. read failure) -> MUST NOT report CONFIRM_DONE (#07) */
        st = (cnwow_retail_scan_t){ .patched = 0, .raw_matched = 0, .parsed_matched = 0 };
        assert(retail_apply_scan_result(&p, RETAIL_PLAN_SCAN_CONFIRM, &st, 6900, &bcast) == RETAIL_EVT_NONE);
        assert(!p.retail_done && p.parsed_confirm_at_ms == 8400);

        /* Valid 3rd confirm sees parsed=2, patched=0 -> cleanly finishes with CONFIRM_DONE */
        st = (cnwow_retail_scan_t){ .patched = 0, .raw_matched = 1, .parsed_matched = 2 };
        assert(retail_apply_scan_result(&p, RETAIL_PLAN_SCAN_CONFIRM, &st, 8600, &bcast) == RETAIL_EVT_CONFIRM_DONE);
        assert(p.retail_done);

        /* Zero-hit confirm past completion deadline -> stops with CONFIRM_UNVERIFIED (not CONFIRM_DONE) */
        tracked_proc_t p_unv;
        memset(&p_unv, 0, sizeof(p_unv));
        p_unv.flavor = CNWOW_FLAVOR_RETAIL;
        p_unv.launch_ms = 1000;
        st = (cnwow_retail_scan_t){ .patched = 2, .raw_matched = 1, .parsed_matched = 2 };
        assert(retail_apply_scan_result(&p_unv, RETAIL_PLAN_SCAN_INITIAL, &st, 3500, &bcast) == RETAIL_EVT_FIRST_PARSED);
        st = (cnwow_retail_scan_t){ .patched = 0, .raw_matched = 0, .parsed_matched = 0 };
        assert(retail_apply_scan_result(&p_unv, RETAIL_PLAN_SCAN_CONFIRM, &st,
                                        3500 + RETAIL_COMPLETION_LIMIT_MS + 100, &bcast) == RETAIL_EVT_CONFIRM_UNVERIFIED);
        assert(p_unv.retail_done);

        /* Raw-only match with write failure MUST NOT set retail_raw_ok (#14) */
        tracked_proc_t p_rawf;
        memset(&p_rawf, 0, sizeof(p_rawf));
        p_rawf.flavor = CNWOW_FLAVOR_RETAIL;
        p_rawf.launch_ms = 1000;
        st = (cnwow_retail_scan_t){ .patched = 0, .raw_matched = 1, .parsed_matched = 0, .write_failed = 1 };
        (void)retail_apply_scan_result(&p_rawf, RETAIL_PLAN_SCAN_INITIAL, &st, 2000, &bcast);
        assert(p_rawf.retail_raw_seen && !p_rawf.retail_raw_ok);
    }

    /* 3. Single-copy build fallback: drops to low-power 1s cadence after 12s, stops cleanly at 25s */
    {
        tracked_proc_t p;
        memset(&p, 0, sizeof(p));
        p.flavor = CNWOW_FLAVOR_RETAIL;
        p.launch_ms = 1000;

        bool urgent = false, bcast = false;
        cnwow_retail_scan_t st = { .patched = 1, .raw_matched = 0, .parsed_matched = 1 };
        assert(retail_apply_scan_result(&p, RETAIL_PLAN_SCAN_INITIAL, &st, 3000, &bcast) == RETAIL_EVT_FIRST_PARSED);
        assert(p.retail_first_parsed_ms == 3000 && p.retail_parsed_peak == 1);

        /* At since_first=12.5s (15500ms), last_end=15000 -> idle=500ms < 1000ms -> low-power wait */
        p.last_retail_scan_end_ms = 15000;
        urgent = false;
        assert(retail_plan_next(&p, 15500, &urgent, NULL) == RETAIL_PLAN_WAIT && !urgent);
        urgent = false;
        assert(retail_plan_next(&p, 16000, &urgent, NULL) == RETAIL_PLAN_SCAN_INITIAL && !urgent);

        /* At since_first=25s (28000ms) -> clean single-copy completion */
        assert(retail_plan_next(&p, 28000, &urgent, NULL) == RETAIL_PLAN_DONE_SINGLE);
    }

    /* 4. 2nd parsed copy arrives already matching 12.0 (patched=0, parsed=2): arms confirm without 25s wait */
    {
        tracked_proc_t p;
        memset(&p, 0, sizeof(p));
        p.flavor = CNWOW_FLAVOR_RETAIL;
        p.launch_ms = 1000;

        bool bcast = false;
        cnwow_retail_scan_t st = { .patched = 1, .raw_matched = 1, .parsed_matched = 1 };
        assert(retail_apply_scan_result(&p, RETAIL_PLAN_SCAN_INITIAL, &st, 3000, &bcast) == RETAIL_EVT_FIRST_PARSED);
        st = (cnwow_retail_scan_t){ .patched = 0, .raw_matched = 1, .parsed_matched = 2 };
        assert(retail_apply_scan_result(&p, RETAIL_PLAN_SCAN_INITIAL, &st, 4000, &bcast) == RETAIL_EVT_NONE);
        assert(p.retail_parsed_peak == 2 && p.parsed_confirm_at_ms == 5500);
    }

    /* 5. Write failure deduplication, recovery & confirm failure */
    {
        tracked_proc_t p;
        memset(&p, 0, sizeof(p));
        p.flavor = CNWOW_FLAVOR_RETAIL;
        p.launch_ms = 1000;

        bool bcast = false;
        cnwow_retail_scan_t wf = { .parsed_matched = 1, .write_failed = 1, .parsed_write_failed = 1 };
        assert(retail_apply_scan_result(&p, RETAIL_PLAN_SCAN_INITIAL, &wf, 2000, &bcast) == RETAIL_EVT_WRITE_FAILED);
        assert(p.retail_write_failed && !p.retail_patched && bcast);
        /* Repeat failure does not flood log */
        assert(retail_apply_scan_result(&p, RETAIL_PLAN_SCAN_INITIAL, &wf, 2200, &bcast) == RETAIL_EVT_NONE);
        assert(!bcast);
        /* Subsequent clean patch clears write_failed and advances to peak=2 */
        cnwow_retail_scan_t ok = { .patched = 2, .raw_matched = 1, .parsed_matched = 2 };
        assert(retail_apply_scan_result(&p, RETAIL_PLAN_SCAN_INITIAL, &ok, 2500, &bcast) == RETAIL_EVT_FIRST_PARSED);
        assert(!p.retail_write_failed && p.retail_patched && p.retail_parsed_peak == 2 && bcast);
        /* Confirm write failure stops scanning and flags retail_write_failed */
        assert(retail_apply_scan_result(&p, RETAIL_PLAN_SCAN_CONFIRM, &wf, 4100, &bcast) == RETAIL_EVT_WRITE_FAILED);
        assert(p.retail_write_failed && p.retail_done && bcast);
    }

    /* 6. 2-min give-up when no parsed copy ever appears */
    {
        tracked_proc_t p;
        memset(&p, 0, sizeof(p));
        p.flavor = CNWOW_FLAVOR_RETAIL;
        p.launch_ms = 1000;
        bool urgent = false;
        assert(retail_plan_next(&p, 1000 + (uint64_t)RETAIL_ACTIVE_S * 1000ULL, &urgent, NULL) == RETAIL_PLAN_GIVE_UP);
    }

    /* 7. Near-t2 focused burst: immediate 0ms launch, 15ms cadence, 250ms full fallback, cold-boot burst & exit */
    {
        tracked_proc_t p;
        memset(&p, 0, sizeof(p));
        p.flavor = CNWOW_FLAVOR_RETAIL;
        p.launch_ms = 1000;

        bool urgent = false, near_t2 = false, bcast = false;
        /* Cold boot: t2 appears late at t=16000 (age=15s > RETAIL_FAST_WINDOW_MS) with 2 raw addresses */
        cnwow_retail_scan_t raw2 = {
            .patched = 2, .raw_matched = 2, .parsed_matched = 0,
            .raw_addr_count = 2, .raw_addrs = { 0x120000004ULL, 0x130000004ULL }
        };
        p.last_retail_scan_ms = 15850;
        assert(retail_apply_scan_result(&p, RETAIL_PLAN_SCAN_INITIAL, &raw2, 16000, &bcast) == RETAIL_EVT_RAW_ONLY);
        assert(p.retail_t2_count == 2 && p.retail_t2_first_ms == 16000 && p.last_retail_full_scan_ms == 16000);

        /* Immediately at t=16000 (0ms after full scan): MUST fire RETAIL_PLAN_SCAN_NEAR_T2 */
        urgent = near_t2 = false;
        assert(retail_plan_next(&p, 16000, &urgent, &near_t2) == RETAIL_PLAN_SCAN_NEAR_T2 && urgent && near_t2);

        /* Near scan #1 finishes at 16005 with no t3 yet (raw unchanged -> silent) */
        cnwow_retail_scan_t miss = {
            .patched = 0, .raw_matched = 2, .parsed_matched = 0,
            .raw_addr_count = 2, .raw_addrs = { 0x120000004ULL, 0x130000004ULL }
        };
        assert(retail_apply_scan_result(&p, RETAIL_PLAN_SCAN_NEAR_T2, &miss, 16005, &bcast) == RETAIL_EVT_NONE);
        assert(p.retail_t2_count == 2); /* deduplicated */

        /* 15ms post-scan breather */
        urgent = near_t2 = false;
        assert(retail_plan_next(&p, 16015, &urgent, &near_t2) == RETAIL_PLAN_WAIT && urgent && near_t2);
        urgent = near_t2 = false;
        assert(retail_plan_next(&p, 16020, &urgent, &near_t2) == RETAIL_PLAN_SCAN_NEAR_T2 && urgent && near_t2);

        /* At t=16150 (150ms since last_retail_full_scan_ms): interleaved full-heap fallback triggers */
        urgent = near_t2 = false;
        assert(retail_plan_next(&p, 16150, &urgent, &near_t2) == RETAIL_PLAN_SCAN_INITIAL && urgent && near_t2);

        /* Full fallback finishes at 16410 -> immediately triggers near-t2 again (0ms delay) */
        assert(retail_apply_scan_result(&p, RETAIL_PLAN_SCAN_INITIAL, &miss, 16410, &bcast) == RETAIL_EVT_NONE);
        assert(p.last_retail_full_scan_ms == 16410);
        urgent = near_t2 = false;
        assert(retail_plan_next(&p, 16410, &urgent, &near_t2) == RETAIL_PLAN_SCAN_NEAR_T2 && urgent && near_t2);

        /* Near scan catches short-lived t3 at 16414 -> exits near-t2 burst immediately */
        cnwow_retail_scan_t hit = { .patched = 1, .raw_matched = 2, .parsed_matched = 1 };
        assert(retail_apply_scan_result(&p, RETAIL_PLAN_SCAN_NEAR_T2, &hit, 16414, &bcast) == RETAIL_EVT_FIRST_PARSED);
        assert(p.retail_patched && p.retail_parsed_peak == 1 && bcast);
        urgent = near_t2 = false;
        assert(retail_plan_next(&p, 16500, &urgent, &near_t2) == RETAIL_PLAN_WAIT && urgent && !near_t2);
        urgent = near_t2 = false;
        assert(retail_plan_next(&p, 16664, &urgent, &near_t2) == RETAIL_PLAN_SCAN_INITIAL && urgent && !near_t2);

        /* Verify 6s burst expiry drops back to 3s low-power polling if t3 never arrives */
        tracked_proc_t p2;
        memset(&p2, 0, sizeof(p2));
        p2.flavor = CNWOW_FLAVOR_RETAIL;
        p2.launch_ms = 1000;
        p2.last_retail_scan_ms = 16000;
        assert(retail_apply_scan_result(&p2, RETAIL_PLAN_SCAN_INITIAL, &raw2, 16000, &bcast) == RETAIL_EVT_RAW_ONLY);
        urgent = near_t2 = false;
        assert(retail_plan_next(&p2, 16000 + RETAIL_NEAR_T2_WINDOW_MS - 1, &urgent, &near_t2) == RETAIL_PLAN_SCAN_INITIAL && near_t2);
        p2.last_retail_scan_ms = 16000 + RETAIL_NEAR_T2_WINDOW_MS - 1;
        urgent = near_t2 = false;
        assert(retail_plan_next(&p2, 16000 + RETAIL_NEAR_T2_WINDOW_MS, &urgent, &near_t2) == RETAIL_PLAN_WAIT && !urgent && !near_t2);
    }

    printf("  [OK] retail cold-start / warm-start / near-t2 burst / single-copy / write-fail / give-up state machine\n");
}

static void test_client_uid_policy(void) {
    static const struct {
        uid_t uid;
        bool expected;
        const char *label;
    } cases[] = {
        { (uid_t)0,           true,  "root" },
        { (uid_t)1,           false, "daemon(1)" },
        { (uid_t)70,          false, "_www(70)" },
        { (uid_t)499,         false, "system_max(499)" },
        { (uid_t)500,         true,  "interactive_min(500)" },
        { (uid_t)501,         true,  "primary_user(501)" },
        { (uid_t)1000,        true,  "standard_user(1000)" },
        { (uid_t)65533,       true,  "user_65533" },
        { (uid_t)65534,       false, "reserved_nobody_65534" },
        { (uid_t)65536,       true,  "high_uid_65536" },
        { (uid_t)1000001,     true,  "enterprise_ad_uid(1000001)" },
        { (uid_t)2147483647u, true,  "enterprise_high_uid" },
        { (uid_t)-2,          false, "macos_nobody(-2/4294967294)" },
        { (uid_t)-1,          false, "invalid_sentinel(-1)" },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        bool got = is_permitted_client_uid(cases[i].uid);
        if (got != cases[i].expected) {
            fprintf(stderr, "FAIL UID policy [%s] uid=%u: exp=%d got=%d\n",
                    cases[i].label, (unsigned)cases[i].uid, cases[i].expected, got);
            exit(1);
        }
    }
    printf("  [OK] client UID policy table (14 cases: root, system, normal, nobody 65534/-2, invalid -1, high AD UIDs)\n");
}

int main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "--wrong-start") == 0) {
        signal(SIGTERM, child_on_term);
        int fd = open(argv[2], O_CREAT | O_RDWR | O_NOFOLLOW, 0644);
        if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB) != 0) return 2;
        char buf[64];
        int n = snprintf(buf, sizeof(buf), "%d 123456789\n", (int)getpid());
        (void)ftruncate(fd, 0);
        (void)pwrite(fd, buf, (size_t)n, 0);
        while (!g_child_got_term) usleep(20000);
        return 42;
    }
    if (argc == 3 && strcmp(argv[1], "--real-lock") == 0) {
        signal(SIGTERM, child_on_term);
        int fd = cnwow_acquire_instance_lock(argv[2], geteuid());
        if (fd < 0) return 3;
        while (!g_child_got_term) usleep(20000);
        cnwow_release_instance_lock(&fd);
        return 42;
    }

    assert(argc == 3);
    test_region_fail_closed(argv[1]);
    test_state_matrix();
    test_retail_state_machine();
    test_socket_framing_and_outbuf();
    test_client_uid_policy();
    test_offset_cache(argv[1]);
    test_instance_lock(argv[1], argv[2]);
    printf("=== HELPER TESTS: ALL PASSED ===\n");
    return 0;
}
