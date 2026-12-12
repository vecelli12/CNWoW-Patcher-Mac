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

    /* Same-flavor dual Retail: 1 patched/verifying + 1 need_restart -> rpatch=6; 1 confirmed + 1 need_restart -> rpatch=1 */
    memset(g_procs, 0, sizeof(g_procs));
    g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
    g_procs[0].pin_done = true; g_procs[0].pin_ok = true; g_procs[0].cvar_val_after = 0;
    g_procs[0].retail_patched = true;
    g_procs[1].flavor = CNWOW_FLAVOR_RETAIL;
    g_procs[1].need_restart = true;
    assert_states("need_restart", "idle", "need_restart", "6", "2x retail 1 verifying + 1 need_restart -> rpatch=6");

    g_procs[0].retail_confirmed = true;
    assert_states("need_restart", "idle", "need_restart", "1", "2x retail 1 confirmed + 1 need_restart -> rpatch=1");

    g_procs[1].need_restart = false;
    g_procs[1].calibrating = true;
    assert_states("calibrating", "idle", "calibrating", "1", "2x retail 1 confirmed + 1 calibrating -> rpatch=1");

    /* Dual Retail: 1 confirmed + 1 verifying MUST report rpatch=6, not prematurely rpatch=1 */
    memset(g_procs, 0, sizeof(g_procs));
    g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
    g_procs[0].pin_done = true; g_procs[0].pin_ok = true; g_procs[0].cvar_val_after = 0;
    g_procs[0].retail_patched = true; g_procs[0].retail_confirmed = true;
    g_procs[1].flavor = CNWOW_FLAVOR_RETAIL;
    g_procs[1].pin_done = true; g_procs[1].pin_ok = true; g_procs[1].cvar_val_after = 0;
    g_procs[1].retail_patched = true; g_procs[1].retail_confirmed = false;
    assert_states("active", "idle", "active", "6", "2x retail 1 confirmed + 1 verifying -> rpatch=6");

    /* Tri-state SIP IPC encoder: allowed=1, confirmed restricted=0, detection failed=-1 (R6 P3 #16) */
    assert(encode_sip_ipc_status(0) == 1);
    assert(encode_sip_ipc_status(1) == 0);
    assert(encode_sip_ipc_status(-1) == -1);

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
    assert(add_offset_locked("BUILTIN-FOREVER",       0x1000, 0x1008, &ev) && !ev);
    assert(add_offset_locked("BUILTIN-FOREVER-71346", 0x1800, 0x1808, &ev) && !ev);
    assert(add_offset_locked("BUILTIN-RETAIL",        0x2000, 0x2008, &ev) && !ev);
    assert(add_offset_locked("BUILTIN-RETAIL-71401",  0x2800, 0x2808, &ev) && !ev);
    for (int i = 0; i < MAX_OFFSETS - BUILTIN_OFFSETS; i++) {
        char u[40];
        snprintf(u, sizeof(u), "DYN-%04d", i);
        assert(add_offset_locked(u, (uint64_t)(0x3000 + i), 0, &ev) && !ev);
    }
    assert(add_offset_locked("DYN-NEWEST", 0x9999, 0x9990, &ev) && ev);
    assert(strcmp(g_offsets[0].uuid, "BUILTIN-FOREVER") == 0);
    assert(strcmp(g_offsets[1].uuid, "BUILTIN-FOREVER-71346") == 0);
    assert(strcmp(g_offsets[2].uuid, "BUILTIN-RETAIL") == 0);
    assert(strcmp(g_offsets[3].uuid, "BUILTIN-RETAIL-71401") == 0);
    uint64_t rva = 0, cptr = 0;
    assert(!lookup_offset_locked("DYN-0000", &rva, &cptr));
    assert(lookup_offset_locked("DYN-NEWEST", &rva, &cptr) && rva == 0x9999 && cptr == 0x9990);

    g_cache_dirty = true;
    assert(sync_and_persist_offsets_ex(dir, cfile, my_uid, NULL, NULL, false, NULL, 0, 0, NULL, NULL));
    g_cache_dirty = true;
    assert(!sync_and_persist_offsets_ex("/nonexistent_cnwow_dir/sub", "/nonexistent_cnwow_dir/sub/x",
                                        my_uid, NULL, NULL, false, NULL, 0, 0, NULL, NULL));
    g_cache_dirty = false;

    /* Legacy 2-column disk cache MUST NOT overwrite built-in verified entries or clear cvar_ptr_rva (#05)
     * & R7 P3 #13: strict TSV field parsing rejects malformed/trailing-junk rows while preserving valid 2/3-col rows */
    {
        FILE *lf = fopen(cfile, "w");
        assert(lf);
        fprintf(lf, "E95BF3DF-2B77-32EF-A9BB-E6FE867B8D70\t0xDEAD\n");
        fprintf(lf, "5289A0CD-ACD6-3AF0-82C4-2528928A1C50\t0xCAFE\t0x0\n");
        fprintf(lf, "6EB15B05-7B92-3E76-8213-395F6D31C1EC\t0xF00D\t0x0\n");
        fprintf(lf, "2457A31A-0036-32BA-AB04-B7F5F5FB60D1\t0xBEEF\t0x0\n");
        fprintf(lf, "DYN-LEGACY-2COL\t0x4444\n");
        fprintf(lf, "DYN-ZERO-CPTR\t0x5555\t0x0\n");
        fprintf(lf, "DYN-GOOD-3COL\t0xABCD\t0xABC0\n");
        /* Bad rows that MUST all be rejected without breaking valid rows above/below: */
        fprintf(lf, "NOT_A_VALID_LINE\n");
        fprintf(lf, "ZERO-UUID\t0x0\t0x100\n");
        fprintf(lf, "\t\n");
        fprintf(lf, "CORRUPT-HEX\tzzzz\n");
        fprintf(lf, "BAD-EMPTY-3RD\t0x1000\t\n");
        fprintf(lf, "BAD-NONHEX-3RD\t0x1000\tNOTHEX\n");
        fprintf(lf, "BAD-JUNK-3RD\t0x1000\t0x2000xyz\n");
        fprintf(lf, "BAD-JUNK-2ND\t0x1000xyz\t0x2000\n");
        fprintf(lf, "BAD-JUNK-2COL\t0x1000xyz\n");
        fprintf(lf, "BAD-EXTRA-COL\t0x1000\t0x2000\t0x3000\n");
        fprintf(lf, "BAD-NEG-3RD\t0x1000\t-0x8\n");
        fprintf(lf, "GOOD-AFTER-BAD\t0x7777\t0x7770\n");
        fclose(lf);

        bool save_ok = false;
        assert(load_offsets_at_ex(dir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_OK && save_ok);
        /* Built-in verified entries preserved intact */
        assert(lookup_offset_locked("E95BF3DF-2B77-32EF-A9BB-E6FE867B8D70", &rva, &cptr) && rva == 0x6326BD8ULL && cptr == 0x6326B20ULL);
        assert(lookup_offset_locked("5289A0CD-ACD6-3AF0-82C4-2528928A1C50", &rva, &cptr) && rva == 0x632EBD8ULL && cptr == 0x632EB20ULL);
        assert(lookup_offset_locked("6EB15B05-7B92-3E76-8213-395F6D31C1EC", &rva, &cptr) && rva == 0x63716B8ULL && cptr == 0x6371600ULL);
        assert(lookup_offset_locked("2457A31A-0036-32BA-AB04-B7F5F5FB60D1", &rva, &cptr) && rva == 0x63616B8ULL && cptr == 0x6361600ULL);
        /* Valid legacy 2-column, 0x0 default 3rd column, and 3-column rows all loaded */
        assert(lookup_offset_locked("DYN-LEGACY-2COL", &rva, &cptr) && rva == 0x4444ULL && cptr == 0ULL);
        assert(lookup_offset_locked("DYN-ZERO-CPTR", &rva, &cptr) && rva == 0x5555ULL && cptr == 0ULL);
        assert(lookup_offset_locked("DYN-GOOD-3COL", &rva, &cptr) && rva == 0xABCDULL && cptr == 0xABC0ULL);
        assert(lookup_offset_locked("GOOD-AFTER-BAD", &rva, &cptr) && rva == 0x7777ULL && cptr == 0x7770ULL);
        /* Every malformed / prefix-junk row rejected */
        assert(!lookup_offset_locked("NOT_A_VALID_LINE", &rva, &cptr));
        assert(!lookup_offset_locked("ZERO-UUID", &rva, &cptr));
        assert(!lookup_offset_locked("CORRUPT-HEX", &rva, &cptr));
        assert(!lookup_offset_locked("BAD-EMPTY-3RD", &rva, &cptr));
        assert(!lookup_offset_locked("BAD-NONHEX-3RD", &rva, &cptr));
        assert(!lookup_offset_locked("BAD-JUNK-3RD", &rva, &cptr));
        assert(!lookup_offset_locked("BAD-JUNK-2ND", &rva, &cptr));
        assert(!lookup_offset_locked("BAD-JUNK-2COL", &rva, &cptr));
        assert(!lookup_offset_locked("BAD-EXTRA-COL", &rva, &cptr));
        assert(!lookup_offset_locked("BAD-NEG-3RD", &rva, &cptr));
        assert(!add_offset_locked("", 0x1000, 0x1008, NULL));
    }

    /* Same-UUID conflict guard (Finding 4): NEVER Franken-merge conflicting primary/auxiliary RVAs,
     * covering both orders, auxiliary conflict, legacy 2-column backfill, and duplicate disk TSV lines! */
    {
        char cf_dir[512], cf_file[560];
        snprintf(cf_dir, sizeof(cf_dir), "%s/uuid_conflict_cache", tmpdir);
        snprintf(cf_file, sizeof(cf_file), "%s/offsets.tsv", cf_dir);
        snprintf(cmd, sizeof(cmd), "rm -rf '%s'", cf_dir);
        assert(system(cmd) == 0);

        bool save_ok = false;
        assert(load_offsets_at_ex(cf_dir, cf_file, my_uid, NULL, &save_ok) == CACHE_LOAD_MISSING && save_ok);

        /* Order 1: (0x1000, 0x1110) then conflicting (0x2000, 0) -> MUST reject & keep (0x1000, 0x1110) */
        assert(sync_and_persist_offsets_ex(cf_dir, cf_file, my_uid, NULL, NULL,
                                           true, "UUID-CONFLICT-1", 0x1000ULL, 0x1110ULL, NULL, NULL));
        char snap1[4096], after1[4096];
        size_t len1 = 0, alen1 = 0;
        assert(read_file_bytes(cf_file, snap1, sizeof(snap1), &len1));
        assert(!sync_and_persist_offsets_ex(cf_dir, cf_file, my_uid, NULL, NULL,
                                            true, "UUID-CONFLICT-1", 0x2000ULL, 0ULL, NULL, NULL));
        assert(lookup_offset_locked("UUID-CONFLICT-1", &rva, &cptr) && rva == 0x1000ULL && cptr == 0x1110ULL);
        assert(read_file_bytes(cf_file, after1, sizeof(after1), &alen1));
        assert(alen1 == len1 && memcmp(after1, snap1, len1) == 0);

        /* Auxiliary conflict: (0x1000, 0x1110) then (0x1000, 0x1220) -> MUST reject & preserve disk */
        assert(!sync_and_persist_offsets_ex(cf_dir, cf_file, my_uid, NULL, NULL,
                                            true, "UUID-CONFLICT-1", 0x1000ULL, 0x1220ULL, NULL, NULL));
        assert(lookup_offset_locked("UUID-CONFLICT-1", &rva, &cptr) && rva == 0x1000ULL && cptr == 0x1110ULL);
        assert(read_file_bytes(cf_file, after1, sizeof(after1), &alen1));
        assert(alen1 == len1 && memcmp(after1, snap1, len1) == 0);

        /* Order 2: (0x2000, 0) then conflicting (0x1000, 0x1110) -> MUST reject & keep (0x2000, 0) */
        assert(sync_and_persist_offsets_ex(cf_dir, cf_file, my_uid, NULL, NULL,
                                           true, "UUID-CONFLICT-2", 0x2000ULL, 0ULL, NULL, NULL));
        assert(read_file_bytes(cf_file, snap1, sizeof(snap1), &len1));
        assert(!sync_and_persist_offsets_ex(cf_dir, cf_file, my_uid, NULL, NULL,
                                            true, "UUID-CONFLICT-2", 0x1000ULL, 0x1110ULL, NULL, NULL));
        assert(lookup_offset_locked("UUID-CONFLICT-2", &rva, &cptr) && rva == 0x2000ULL && cptr == 0ULL);
        assert(read_file_bytes(cf_file, after1, sizeof(after1), &alen1));
        assert(alen1 == len1 && memcmp(after1, snap1, len1) == 0);

        /* Legacy 2-column recovery: same primary RVA (0x2000, 0) -> (0x2000, 0x2220) MUST backfill cleanly */
        assert(sync_and_persist_offsets_ex(cf_dir, cf_file, my_uid, NULL, NULL,
                                           true, "UUID-CONFLICT-2", 0x2000ULL, 0x2220ULL, NULL, NULL));
        assert(load_offsets_at_ex(cf_dir, cf_file, my_uid, NULL, &save_ok) == CACHE_LOAD_OK && save_ok);
        assert(lookup_offset_locked("UUID-CONFLICT-2", &rva, &cptr) && rva == 0x2000ULL && cptr == 0x2220ULL);

        /* Disk duplicate-line reload via parse_offset_line_into_stage(): same guards in both orders + backfill */
        FILE *df = fopen(cf_file, "w");
        assert(df);
        fprintf(df, "DISK-ORD1\t0x1000\t0x1110\n");
        fprintf(df, "DISK-ORD1\t0x2000\t0x0\n");      /* primary conflict -> ignored */
        fprintf(df, "DISK-ORD1\t0x1000\t0x1220\n");   /* aux conflict -> ignored */
        fprintf(df, "DISK-ORD2\t0x2000\n");           /* legacy 2-col */
        fprintf(df, "DISK-ORD2\t0x1000\t0x1110\n");   /* primary conflict -> ignored */
        fprintf(df, "DISK-BACKFILL\t0x3000\n");       /* legacy 2-col */
        fprintf(df, "DISK-BACKFILL\t0x3000\t0x3330\n"); /* matching primary -> backfills cvar_ptr_rva */
        fclose(df);
        assert(load_offsets_at_ex(cf_dir, cf_file, my_uid, NULL, &save_ok) == CACHE_LOAD_OK && save_ok);
        assert(lookup_offset_locked("DISK-ORD1", &rva, &cptr) && rva == 0x1000ULL && cptr == 0x1110ULL);
        assert(lookup_offset_locked("DISK-ORD2", &rva, &cptr) && rva == 0x2000ULL && cptr == 0ULL);
        assert(lookup_offset_locked("DISK-BACKFILL", &rva, &cptr) && rva == 0x3000ULL && cptr == 0x3330ULL);

        snprintf(cmd, sizeof(cmd), "rm -rf '%s'", cf_dir);
        assert(system(cmd) == 0);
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
        assert(!sync_and_persist_offsets_ex(link_dir, link_file, my_uid, NULL, NULL, true, "DYN-NO", 0x1000, 0x1008, NULL, NULL));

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
        assert(!sync_and_persist_offsets_ex(link_dir, link_file, my_uid, NULL, NULL, true, "DYN-NO", 0x1000, 0x1008, NULL, NULL));
        assert(stat(link_dir, &st_after) == 0 && S_ISREG(st_after.st_mode) && (st_after.st_mode & 07777) == 0600);
        assert(read_file_bytes(link_dir, tbuf, sizeof(tbuf), &tlen) && strcmp(tbuf, "NOT_A_DIR") == 0);
        unlink(link_dir);

        /* Group/world-writable cache directory (0777) -> rejected without chmodding to 0755! */
        assert(mkdir(link_dir, 0777) == 0 && chmod(link_dir, 0777) == 0);
        assert(load_offsets_at_ex(link_dir, link_file, my_uid, NULL, &save_ok) == CACHE_LOAD_FAILED && !save_ok);
        assert(!sync_and_persist_offsets_ex(link_dir, link_file, my_uid, NULL, NULL, true, "DYN-NO", 0x1000, 0x1008, NULL, NULL));
        assert(stat(link_dir, &st_after) == 0 && (st_after.st_mode & 07777) == 0777);
        assert(access(link_file, F_OK) != 0);

        /* Ownership mismatch (required_uid != st_uid) -> rejected without chown/chmod/write! */
        assert(chmod(link_dir, 0755) == 0);
        uid_t other_uid = (my_uid == 0) ? (uid_t)501 : (uid_t)0;
        assert(load_offsets_at_ex(link_dir, link_file, other_uid, NULL, &save_ok) == CACHE_LOAD_FAILED && !save_ok);
        assert(!sync_and_persist_offsets_ex(link_dir, link_file, other_uid, NULL, NULL, true, "DYN-NO", 0x1000, 0x1008, NULL, NULL));
        assert(access(link_file, F_OK) != 0);

        /* Symlink at offsets.tsv inside a valid cache directory -> rejected without touching decoy! */
        assert(symlink(target_file, link_file) == 0);
        assert(load_offsets_at_ex(link_dir, link_file, my_uid, NULL, &save_ok) == CACHE_LOAD_FAILED && !save_ok);
        assert(!sync_and_persist_offsets_ex(link_dir, link_file, my_uid, NULL, NULL, true, "DYN-NO", 0x1000, 0x1008, NULL, NULL));
        assert(read_file_bytes(target_file, tbuf, sizeof(tbuf), &tlen) && strcmp(tbuf, "KEEP_TARGET_INTACT\n") == 0);

        snprintf(cmd, sizeof(cmd), "rm -rf '%s' '%s'", target_dir, link_dir);
        assert(system(cmd) == 0);
    }

    /* R6 P2 #6: Mid-read EIO and unreadable offsets.tsv via unified production load_offsets_at_ex & sync_and_persist_offsets_ex */
    {
        char eio_dir[512], eio_file[560];
        snprintf(eio_dir, sizeof(eio_dir), "%s/cache_eio", tmpdir);
        snprintf(eio_file, sizeof(eio_file), "%s/offsets.tsv", eio_dir);
        snprintf(cmd, sizeof(cmd), "rm -rf '%s'", eio_dir);
        assert(system(cmd) == 0);

        /* First boot with missing dir/file -> CACHE_LOAD_MISSING, creates initial file cleanly */
        bool save_ok = false;
        assert(load_offsets_at_ex(eio_dir, eio_file, my_uid, NULL, &save_ok) == CACHE_LOAD_MISSING && save_ok);

        /* Write 2 dynamic records via production sync_and_persist_offsets_ex and capture exact pre-fault bytes */
        assert(sync_and_persist_offsets_ex(eio_dir, eio_file, my_uid, NULL, NULL, true, "DYN-REC-ONE", 0x6111118ULL, 0x6111100ULL, NULL, NULL));
        assert(sync_and_persist_offsets_ex(eio_dir, eio_file, my_uid, NULL, NULL, true, "DYN-REC-TWO", 0x6222228ULL, 0x6222200ULL, NULL, NULL));

        char orig_bytes[4096] = {0}, post_bytes[4096] = {0};
        size_t orig_len = 0, post_len = 0;
        assert(read_file_bytes(eio_file, orig_bytes, sizeof(orig_bytes), &orig_len) && orig_len > 0);

        /* Fault A: Mid-read EIO right after DYN-REC-ONE during startup load */
        g_eio_read_calls = 0;
        save_ok = true;
        assert(load_offsets_at_ex(eio_dir, eio_file, my_uid, mock_read_eio_after_first_line, &save_ok) == CACHE_LOAD_FAILED);
        assert(!save_ok && g_cache_load_degraded);
        /* Subsequent persistence while EIO persists MUST also refuse to overwrite original file! */
        g_eio_read_calls = 0;
        assert(!sync_and_persist_offsets_ex(eio_dir, eio_file, my_uid, mock_read_eio_after_first_line, NULL,
                                            true, "DYN-SESSION-NEW", 0x6333338ULL, 0x6333300ULL, NULL, NULL));
        assert(read_file_bytes(eio_file, post_bytes, sizeof(post_bytes), &post_len));
        assert(post_len == orig_len && memcmp(post_bytes, orig_bytes, orig_len) == 0);

        /* Recovery from Fault A via unified production entrypoint: merges & flushes ALL 3 records! */
        bool wrote_disk = false;
        assert(sync_and_persist_offsets_ex(eio_dir, eio_file, my_uid, NULL, NULL, false, NULL, 0, 0, NULL, &wrote_disk));
        assert(!g_cache_load_degraded && !g_cache_dirty && wrote_disk);
        assert(load_offsets_at_ex(eio_dir, eio_file, my_uid, NULL, &save_ok) == CACHE_LOAD_OK);
        assert(lookup_offset_locked("DYN-REC-ONE", &rva, &cptr) && rva == 0x6111118ULL && cptr == 0x6111100ULL);
        assert(lookup_offset_locked("DYN-REC-TWO", &rva, &cptr) && rva == 0x6222228ULL && cptr == 0x6222200ULL);
        assert(lookup_offset_locked("DYN-SESSION-NEW", &rva, &cptr) && rva == 0x6333338ULL);

        /* Fault B: Entire file unreadable (mode 0000 when non-root, or group-writable 0666 when root) */
        assert(unlink(eio_file) == 0);
        assert(load_offsets_at_ex(eio_dir, eio_file, my_uid, NULL, &save_ok) == CACHE_LOAD_MISSING && save_ok);
        assert(sync_and_persist_offsets_ex(eio_dir, eio_file, my_uid, NULL, NULL, true, "DYN-REC-ONE", 0x6111118ULL, 0x6111100ULL, NULL, NULL));
        assert(sync_and_persist_offsets_ex(eio_dir, eio_file, my_uid, NULL, NULL, true, "DYN-REC-TWO", 0x6222228ULL, 0x6222200ULL, NULL, NULL));
        assert(read_file_bytes(eio_file, orig_bytes, sizeof(orig_bytes), &orig_len));

        mode_t fault_mode = (geteuid() == 0) ? 0666 : 0000;
        assert(chmod(eio_file, fault_mode) == 0);
        save_ok = true;
        assert(load_offsets_at_ex(eio_dir, eio_file, my_uid, NULL, &save_ok) == CACHE_LOAD_FAILED && !save_ok);
        assert(!sync_and_persist_offsets_ex(eio_dir, eio_file, my_uid, NULL, NULL, false, NULL, 0, 0, NULL, NULL));
        assert(chmod(eio_file, 0644) == 0);
        assert(read_file_bytes(eio_file, post_bytes, sizeof(post_bytes), &post_len));
        assert(post_len == orig_len && memcmp(post_bytes, orig_bytes, orig_len) == 0);

        /* Restore read -> unified recovery restores both records */
        assert(sync_and_persist_offsets_ex(eio_dir, eio_file, my_uid, NULL, NULL, false, NULL, 0, 0, NULL, NULL));
        assert(lookup_offset_locked("DYN-REC-ONE", &rva, &cptr) && rva == 0x6111118ULL);
        assert(lookup_offset_locked("DYN-REC-TWO", &rva, &cptr) && rva == 0x6222228ULL);

        /* Finding 04a: Degraded-cache recovery with conflicting in-memory session record:
         *  - Preserves disk record, reports recovery_conflict==true, emits traceable warning log,
         *    and performs ZERO redundant disk write when no valid session record was accepted! */
        for (int cf_kind = 0; cf_kind < 2; cf_kind++) {
            /* cf_kind 0: primary RVA conflict; cf_kind 1: auxiliary cvar_ptr_rva conflict */
            assert(read_file_bytes(eio_file, orig_bytes, sizeof(orig_bytes), &orig_len));
            g_eio_read_calls = 0;
            save_ok = true;
            assert(load_offsets_at_ex(eio_dir, eio_file, my_uid, mock_read_eio_after_first_line, &save_ok) == CACHE_LOAD_FAILED);
            assert(g_cache_load_degraded);
            g_eio_read_calls = 0;
            uint64_t bad_rva  = (cf_kind == 0) ? 0x6999998ULL : 0x6111118ULL;
            uint64_t bad_cptr = (cf_kind == 0) ? 0x6999900ULL : 0x6111220ULL;
            assert(!sync_and_persist_offsets_ex(eio_dir, eio_file, my_uid, mock_read_eio_after_first_line, NULL,
                                                true, "DYN-REC-ONE", bad_rva, bad_cptr, NULL, NULL));

            int logs_before = g_log_ring_count;
            bool rec_wrote = true, rec_conflict = false;
            assert(sync_and_persist_offsets_full(eio_dir, eio_file, my_uid, NULL, NULL,
                                                 false, NULL, 0, 0, NULL, &rec_wrote, &rec_conflict));
            assert(!g_cache_load_degraded && !g_cache_dirty);
            assert(!rec_wrote && rec_conflict);
            assert(g_log_ring_count > logs_before);
            int last_idx = (g_log_ring_head + LOG_RING_CAP - 1) % LOG_RING_CAP;
            assert(strstr(g_log_ring[last_idx], "缓存恢复时发现同 UUID 会话记录冲突") != NULL);
            assert(lookup_offset_locked("DYN-REC-ONE", &rva, &cptr) && rva == 0x6111118ULL && cptr == 0x6111100ULL);
            assert(read_file_bytes(eio_file, post_bytes, sizeof(post_bytes), &post_len));
            assert(post_len == orig_len && memcmp(post_bytes, orig_bytes, orig_len) == 0);
        }

        /* Mixed recovery: 1 conflicting session record + 1 brand-new valid session record ->
         * preserves disk for conflicting UUID, persists new UUID (wrote_disk==true), AND sets rec_conflict==true! */
        g_eio_read_calls = 0;
        assert(load_offsets_at_ex(eio_dir, eio_file, my_uid, mock_read_eio_after_first_line, &save_ok) == CACHE_LOAD_FAILED);
        g_eio_read_calls = 0;
        assert(!sync_and_persist_offsets_ex(eio_dir, eio_file, my_uid, mock_read_eio_after_first_line, NULL,
                                            true, "DYN-REC-ONE", 0x6888888ULL, 0ULL, NULL, NULL));
        g_eio_read_calls = 0;
        assert(!sync_and_persist_offsets_ex(eio_dir, eio_file, my_uid, mock_read_eio_after_first_line, NULL,
                                            true, "DYN-REC-MIXED-NEW", 0x6777778ULL, 0x6777700ULL, NULL, NULL));
        {
            bool rec_wrote = false, rec_conflict = false;
            assert(sync_and_persist_offsets_full(eio_dir, eio_file, my_uid, NULL, NULL,
                                                 false, NULL, 0, 0, NULL, &rec_wrote, &rec_conflict));
            assert(rec_wrote && rec_conflict && !g_cache_load_degraded && !g_cache_dirty);
            assert(load_offsets_at_ex(eio_dir, eio_file, my_uid, NULL, &save_ok) == CACHE_LOAD_OK);
            assert(lookup_offset_locked("DYN-REC-ONE", &rva, &cptr) && rva == 0x6111118ULL && cptr == 0x6111100ULL);
            assert(lookup_offset_locked("DYN-REC-MIXED-NEW", &rva, &cptr) && rva == 0x6777778ULL && cptr == 0x6777700ULL);
        }

        /* Finding 04b: Full-table (64-entry) recovery with new session record N + conflicting K'
         * in BOTH session orders ([K', N] and [N, K']), plus 63-entry and 2nd-oldest controls,
         * plus same-call add_entry conflict against a just-evicted disk entry K:
         *  - Conflict MUST be judged against the pre-eviction disk snapshot so [N, K'] never
         *    evicts K first and resurrects conflicting K'=0x2000 as a brand-new record! */
        for (int scenario = 0; scenario < 6; scenario++) {
            /* scenario 0,1: 63 entries (59 dyn + 4 builtin), K oldest, order [K',N] / [N,K']
             * scenario 2,3: 64 entries (60 dyn + 4 builtin), K 2nd-oldest, order [K',N] / [N,K']
             * scenario 4,5: 64 entries (60 dyn + 4 builtin), K oldest, order [K',N] / [N,K'] */
            int ndyn = (scenario < 2) ? (MAX_OFFSETS - BUILTIN_OFFSETS - 1) : (MAX_OFFSETS - BUILTIN_OFFSETS);
            int k_pos = (scenario >= 2 && scenario < 4) ? 1 : 0;
            bool n_first = ((scenario & 1) != 0);

            char fdir[512], ffile[512];
            snprintf(fdir, sizeof(fdir), "%s/fullrec_%d", tmpdir, scenario);
            snprintf(ffile, sizeof(ffile), "%s/offsets.tsv", fdir);
            assert(mkdir(fdir, 0700) == 0);

            pthread_mutex_lock(&g_lock);
            g_offset_count = 0;
            g_cache_dirty = false;
            g_cache_load_degraded = false;
            pthread_mutex_unlock(&g_lock);
            assert(load_offsets_at_ex(fdir, ffile, my_uid, NULL, &save_ok) == CACHE_LOAD_MISSING);
            for (int d = 0; d < ndyn; d++) {
                char u[40];
                snprintf(u, sizeof(u), "FULL-DYN-%04d", d);
                assert(sync_and_persist_offsets_ex(fdir, ffile, my_uid, NULL, NULL,
                                                   true, u, 0x1000ULL + (uint64_t)d * 0x10ULL,
                                                   0x1008ULL + (uint64_t)d * 0x10ULL, NULL, NULL));
            }
            char k_uuid[40];
            snprintf(k_uuid, sizeof(k_uuid), "FULL-DYN-%04d", k_pos);
            uint64_t k_disk_rva = 0x1000ULL + (uint64_t)k_pos * 0x10ULL;

            /* Inject read failure -> enter degraded mode */
            g_eio_read_calls = 0;
            assert(load_offsets_at_ex(fdir, ffile, my_uid, mock_read_eio_after_first_line, &save_ok) == CACHE_LOAD_FAILED);
            assert(g_cache_load_degraded);
            if (n_first) {
                g_eio_read_calls = 0;
                assert(!sync_and_persist_offsets_ex(fdir, ffile, my_uid, mock_read_eio_after_first_line, NULL,
                                                    true, "FULL-SESS-NEW-N", 0x5555000ULL, 0x5555010ULL, NULL, NULL));
                g_eio_read_calls = 0;
                assert(!sync_and_persist_offsets_ex(fdir, ffile, my_uid, mock_read_eio_after_first_line, NULL,
                                                    true, k_uuid, 0x2000ULL, 0x2008ULL, NULL, NULL));
            } else {
                g_eio_read_calls = 0;
                assert(!sync_and_persist_offsets_ex(fdir, ffile, my_uid, mock_read_eio_after_first_line, NULL,
                                                    true, k_uuid, 0x2000ULL, 0x2008ULL, NULL, NULL));
                g_eio_read_calls = 0;
                assert(!sync_and_persist_offsets_ex(fdir, ffile, my_uid, mock_read_eio_after_first_line, NULL,
                                                    true, "FULL-SESS-NEW-N", 0x5555000ULL, 0x5555010ULL, NULL, NULL));
            }

            /* Restore read -> recover and reload from disk */
            pthread_mutex_lock(&g_lock);
            g_log_ring_head = 0;
            g_log_ring_count = 0;
            pthread_mutex_unlock(&g_lock);
            bool rec_wrote = false, rec_conflict = false;
            assert(sync_and_persist_offsets_full(fdir, ffile, my_uid, NULL, NULL,
                                                 false, NULL, 0, 0, NULL, &rec_wrote, &rec_conflict));
            assert(rec_wrote && rec_conflict && !g_cache_load_degraded && !g_cache_dirty);
            bool saw_conflict_log = false, saw_evict_log = false;
            for (int li = 0; li < g_log_ring_count; li++) {
                if (strstr(g_log_ring[li], "缓存恢复时发现同 UUID 会话记录冲突")) saw_conflict_log = true;
                if (strstr(g_log_ring[li], "按容量策略淘汰")) saw_evict_log = true;
            }
            assert(saw_conflict_log);
            if (scenario >= 2) assert(saw_evict_log);

            assert(load_offsets_at_ex(fdir, ffile, my_uid, NULL, &save_ok) == CACHE_LOAD_OK);
            assert(lookup_offset_locked("FULL-SESS-NEW-N", &rva, &cptr) && rva == 0x5555000ULL);
            bool has_k = lookup_offset_locked(k_uuid, &rva, &cptr);
            if (scenario < 4) {
                /* 63 entries or K 2nd-oldest: disk value of K MUST still be intact */
                assert(has_k && rva == k_disk_rva);
            } else {
                /* 64 entries & K oldest: K evicted by FIFO for N, and conflicting 0x2000 MUST NOT exist! */
                assert(!has_k);
            }

            /* Also test same-call add_entry conflict against K just evicted by N during recovery (scenario 4) */
            if (scenario == 4) {
                g_eio_read_calls = 0;
                assert(load_offsets_at_ex(fdir, ffile, my_uid, mock_read_eio_after_first_line, &save_ok) == CACHE_LOAD_FAILED);
                g_eio_read_calls = 0;
                /* Now FULL-DYN-0001 is the oldest entry on disk; add N2 in degraded session, then recover
                 * WITH add_entry=true submitting a conflicting value for FULL-DYN-0001 in the same call! */
                assert(!sync_and_persist_offsets_ex(fdir, ffile, my_uid, mock_read_eio_after_first_line, NULL,
                                                    true, "FULL-SESS-NEW-N2", 0x5556000ULL, 0ULL, NULL, NULL));
                assert(!sync_and_persist_offsets_full(fdir, ffile, my_uid, NULL, NULL,
                                                      true, "FULL-DYN-0001", 0x2999ULL, 0ULL,
                                                      NULL, &rec_wrote, &rec_conflict));
                assert(!lookup_offset_locked("FULL-DYN-0001", &rva, &cptr) || rva != 0x2999ULL);
            }

            snprintf(cmd, sizeof(cmd), "rm -rf '%s'", fdir);
            assert(system(cmd) == 0);
        }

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

        /* Zero-hit confirm past completion deadline -> stops with CONFIRM_UNVERIFIED, broadcasts & emits rpatch=5 (R6 P2 #7) */
        tracked_proc_t p_unv;
        memset(&p_unv, 0, sizeof(p_unv));
        p_unv.pid = 7701;
        p_unv.start_time_us = 100000ULL;
        p_unv.flavor = CNWOW_FLAVOR_RETAIL;
        p_unv.launch_ms = 1000;
        p_unv.pin_started = true;
        p_unv.pin_done = true;
        p_unv.pin_ok = true;
        p_unv.cvar_val_after = 0;
        st = (cnwow_retail_scan_t){ .patched = 2, .raw_matched = 1, .parsed_matched = 2 };
        assert(retail_apply_scan_result(&p_unv, RETAIL_PLAN_SCAN_INITIAL, &st, 3500, &bcast) == RETAIL_EVT_FIRST_PARSED);
        assert(bcast && p_unv.retail_patched && !p_unv.retail_unverified);
        bcast = false;
        st = (cnwow_retail_scan_t){ .patched = 0, .raw_matched = 0, .parsed_matched = 0 };
        assert(retail_apply_scan_result(&p_unv, RETAIL_PLAN_SCAN_CONFIRM, &st,
                                        3500 + RETAIL_COMPLETION_LIMIT_MS + 100, &bcast) == RETAIL_EVT_CONFIRM_UNVERIFIED);
        assert(p_unv.retail_done && p_unv.retail_patched && p_unv.retail_unverified && bcast);
        {
            char sline[512];
            pthread_mutex_lock(&g_lock);
            g_uncensor_enabled = true;
            g_proc_count = 1;
            g_procs[0] = p_unv;
            build_state_line_locked(sline, sizeof(sline));
            assert(strstr(sline, "uncensor=active") != NULL);
            assert(strstr(sline, "rstate=active") != NULL);
            assert(strstr(sline, "rpatch=5") != NULL);

            /* Dual-box Retail (1 confirmed + 1 unverified) MUST also surface rpatch=5 rather than claiming rpatch=1 */
            tracked_proc_t p_ok = p_unv;
            p_ok.pid = 7702;
            p_ok.retail_unverified = false;
            p_ok.retail_confirmed = true;
            g_proc_count = 2;
            g_procs[0] = p_ok;
            g_procs[1] = p_unv;
            build_state_line_locked(sline, sizeof(sline));
            assert(strstr(sline, "rpatch=5") != NULL);
            g_proc_count = 0;
            pthread_mutex_unlock(&g_lock);
        }

        /* R6 P2 #6: Written/verifying vs confirmed vs unverified, peak drop 2->1, deadline rewrite, raw vs parsed split */
        {
            tracked_proc_t p6;
            memset(&p6, 0, sizeof(p6));
            p6.pid = 7710;
            p6.start_time_us = 200000ULL;
            p6.flavor = CNWOW_FLAVOR_RETAIL;
            p6.launch_ms = 1000;
            p6.pin_started = true; p6.pin_done = true; p6.pin_ok = true; p6.cvar_val_after = 0;

            /* First match of 2 parsed tables MUST report rpatch=6 (verifying), NOT rpatch=1 */
            cnwow_retail_scan_t s2 = { .patched = 2, .raw_patched = 0, .parsed_patched = 2, .raw_matched = 1, .parsed_matched = 2 };
            assert(retail_apply_scan_result(&p6, RETAIL_PLAN_SCAN_INITIAL, &s2, 3000, &bcast) == RETAIL_EVT_FIRST_PARSED);
            assert(p6.retail_patched && !p6.retail_confirmed && !p6.retail_unverified && !p6.retail_done && bcast);
            pthread_mutex_lock(&g_lock);
            g_uncensor_enabled = true;
            g_proc_count = 1;
            g_procs[0] = p6;
            pthread_mutex_unlock(&g_lock);
            assert_states("active", "idle", "active", "6", "retail first parsed match -> rpatch=6 verifying");

            /* Confirm sees only 1 of 2 previously seen parsed tables (peak=2 -> matched=1) before deadline -> re-arm, NOT CONFIRM_DONE */
            cnwow_retail_scan_t drop1 = { .patched = 0, .raw_patched = 0, .parsed_patched = 0, .raw_matched = 1, .parsed_matched = 1 };
            assert(retail_apply_scan_result(&p6, RETAIL_PLAN_SCAN_CONFIRM, &drop1, 4600, &bcast) == RETAIL_EVT_NONE);
            assert(!p6.retail_done && !p6.retail_confirmed && !p6.retail_unverified);
            assert(p6.parsed_confirm_at_ms == 4600 + RETAIL_CONFIRM_DELAY_MS);

            /* Confirm still sees only 1 of 2 tables at deadline -> CONFIRM_UNVERIFIED (rpatch=5), NOT CONFIRM_DONE */
            assert(retail_apply_scan_result(&p6, RETAIL_PLAN_SCAN_CONFIRM, &drop1,
                                            3000 + RETAIL_COMPLETION_LIMIT_MS + 50, &bcast) == RETAIL_EVT_CONFIRM_UNVERIFIED);
            assert(p6.retail_done && !p6.retail_confirmed && p6.retail_unverified && bcast);
            pthread_mutex_lock(&g_lock);
            g_procs[0] = p6;
            pthread_mutex_unlock(&g_lock);
            assert_states("active", "idle", "active", "5", "retail peak drop 2->1 at deadline -> rpatch=5");

            /* Confirm still rewriting parsed tables at deadline -> CONFIRM_UNVERIFIED (rpatch=5), NOT CONFIRM_DONE */
            tracked_proc_t p_rw = p6;
            p_rw.retail_done = false; p_rw.retail_confirmed = false; p_rw.retail_unverified = false;
            cnwow_retail_scan_t still_p = { .patched = 1, .raw_patched = 0, .parsed_patched = 1, .raw_matched = 1, .parsed_matched = 2 };
            assert(retail_apply_scan_result(&p_rw, RETAIL_PLAN_SCAN_CONFIRM, &still_p,
                                            3000 + RETAIL_COMPLETION_LIMIT_MS + 50, &bcast) == RETAIL_EVT_CONFIRM_UNVERIFIED);
            assert(p_rw.retail_done && !p_rw.retail_confirmed && p_rw.retail_unverified && bcast);

            /* Separated raw vs parsed counts: raw_patched=1, parsed_patched=0 with parsed_matched==peak -> CONFIRM_DONE (rpatch=1)! */
            tracked_proc_t p_raw_only_write = p6;
            p_raw_only_write.retail_done = false; p_raw_only_write.retail_confirmed = false; p_raw_only_write.retail_unverified = false;
            cnwow_retail_scan_t raw_wr = { .patched = 1, .raw_patched = 1, .parsed_patched = 0, .raw_matched = 1, .parsed_matched = 2 };
            assert(retail_apply_scan_result(&p_raw_only_write, RETAIL_PLAN_SCAN_CONFIRM, &raw_wr, 6200, &bcast) == RETAIL_EVT_CONFIRM_DONE);
            assert(p_raw_only_write.retail_done && p_raw_only_write.retail_confirmed && !p_raw_only_write.retail_unverified && bcast);
            pthread_mutex_lock(&g_lock);
            g_procs[0] = p_raw_only_write;
            pthread_mutex_unlock(&g_lock);
            assert_states("active", "idle", "active", "1", "retail confirm clean parsed + raw write -> rpatch=1");
            pthread_mutex_lock(&g_lock);
            g_proc_count = 0;
            pthread_mutex_unlock(&g_lock);
        }

        /* Read-only raw beacon + runtime table write failure -> timeout log MUST blame runtime write failure, NOT raw copy! */
        tracked_proc_t p_rawf;
        memset(&p_rawf, 0, sizeof(p_rawf));
        p_rawf.flavor = CNWOW_FLAVOR_RETAIL;
        p_rawf.launch_ms = 1000;
        st = (cnwow_retail_scan_t){
            .patched = 0, .raw_patched = 0, .parsed_patched = 0,
            .raw_matched = 1, .parsed_matched = 1, .write_failed = 1, .parsed_write_failed = 1
        };
        assert(retail_apply_scan_result(&p_rawf, RETAIL_PLAN_SCAN_INITIAL, &st, 2000, &bcast) == RETAIL_EVT_WRITE_FAILED);
        st = (cnwow_retail_scan_t){ .patched = 0, .raw_matched = 0, .parsed_matched = 0 };
        assert(retail_apply_scan_result(&p_rawf, RETAIL_PLAN_SCAN_INITIAL, &st, 5000, &bcast) == RETAIL_EVT_NONE);
        assert(p_rawf.retail_raw_seen && p_rawf.retail_write_failed);
        {
            char gmsg[256] = {0};
            retail_format_give_up_log(1234, p_rawf.retail_raw_seen, p_rawf.retail_write_failed, gmsg, sizeof(gmsg));
            assert(strstr(gmsg, "原始信标") != NULL && strstr(gmsg, "运行时表写入失败") != NULL &&
                   strstr(gmsg, "原始副本但写入失败") == NULL);
            retail_format_give_up_log(1234, false, true, gmsg, sizeof(gmsg));
            assert(strstr(gmsg, "运行时解析表写入失败") != NULL);
            retail_format_give_up_log(1234, true, false, gmsg, sizeof(gmsg));
            assert(strstr(gmsg, "曾检测到原始信标") != NULL && strstr(gmsg, "写入失败") == NULL);
            retail_format_give_up_log(1234, false, false, gmsg, sizeof(gmsg));
            assert(strstr(gmsg, "未匹配到 DB2 特征") != NULL);
        }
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

        /* Without a clean rescan after the initial write, single-copy completion MUST mark unverified (rpatch=5) */
        {
            tracked_proc_t p_no_rescan = p;
            p_no_rescan.pin_done = true; p_no_rescan.pin_ok = true; p_no_rescan.cvar_val_after = 0;
            bool sb = false;
            assert(!retail_finish_single_copy(&p_no_rescan, &sb) && sb);
            assert(p_no_rescan.retail_done && !p_no_rescan.retail_confirmed && p_no_rescan.retail_unverified);
            pthread_mutex_lock(&g_lock);
            g_proc_count = 1; g_procs[0] = p_no_rescan;
            pthread_mutex_unlock(&g_lock);
            assert_states("active", "idle", "active", "5", "1-copy without clean rescan -> rpatch=5");
        }

        /* Legitimate 1-table build: subsequent clean rescan verifies stability -> RETAIL_PLAN_DONE_SINGLE reaches rpatch=1 */
        {
            tracked_proc_t p_single = p;
            p_single.pin_done = true; p_single.pin_ok = true; p_single.cvar_val_after = 0;
            cnwow_retail_scan_t clean1 = { .patched = 0, .raw_patched = 0, .parsed_patched = 0, .raw_matched = 1, .parsed_matched = 1 };
            assert(retail_apply_scan_result(&p_single, RETAIL_PLAN_SCAN_INITIAL, &clean1, 16000, &bcast) == RETAIL_EVT_NONE);
            assert(p_single.retail_single_verified && !p_single.retail_confirmed);
            pthread_mutex_lock(&g_lock);
            g_proc_count = 1; g_procs[0] = p_single;
            pthread_mutex_unlock(&g_lock);
            assert_states("active", "idle", "active", "6", "1-copy verifying before 25s -> rpatch=6");
            bool sb = false;
            assert(retail_finish_single_copy(&p_single, &sb) && sb);
            assert(p_single.retail_done && p_single.retail_confirmed && !p_single.retail_unverified);
            pthread_mutex_lock(&g_lock);
            g_procs[0] = p_single;
            pthread_mutex_unlock(&g_lock);
            assert_states("active", "idle", "active", "1", "1-copy verified clean -> rpatch=1");

            /* Clean rescan too early (< RETAIL_CONFIRM_DELAY_MS = 1500ms) then table vanishes MUST still mark unverified (rpatch=5) */
            tracked_proc_t p_early = p;
            p_early.pin_done = true; p_early.pin_ok = true; p_early.cvar_val_after = 0;
            assert(retail_apply_scan_result(&p_early, RETAIL_PLAN_SCAN_INITIAL, &clean1, 3500, &bcast) == RETAIL_EVT_NONE);
            assert(!p_early.retail_single_verified);
            cnwow_retail_scan_t gone = { .patched = 0, .raw_matched = 0, .parsed_matched = 0 };
            assert(retail_apply_scan_result(&p_early, RETAIL_PLAN_SCAN_INITIAL, &gone, 27000, &bcast) == RETAIL_EVT_NONE);
            assert(!p_early.retail_single_verified);
            sb = false;
            assert(!retail_finish_single_copy(&p_early, &sb) && sb);
            assert(p_early.retail_done && !p_early.retail_confirmed && p_early.retail_unverified);

            /* Once verified clean >= 1500ms after write, unloading the login table on entering world keeps verified (rpatch=1) */
            tracked_proc_t p_unload = p;
            p_unload.pin_done = true; p_unload.pin_ok = true; p_unload.cvar_val_after = 0;
            assert(retail_apply_scan_result(&p_unload, RETAIL_PLAN_SCAN_INITIAL, &clean1, 16000, &bcast) == RETAIL_EVT_NONE);
            assert(p_unload.retail_single_verified);
            assert(retail_apply_scan_result(&p_unload, RETAIL_PLAN_SCAN_INITIAL, &gone, 27000, &bcast) == RETAIL_EVT_NONE);
            assert(p_unload.retail_single_verified);
            sb = false;
            assert(retail_finish_single_copy(&p_unload, &sb) && sb);
            assert(p_unload.retail_done && p_unload.retail_confirmed && !p_unload.retail_unverified);

            /* If the client later overwrites the copy (parsed_writes > 0) and it then vanishes before re-verification -> unverified (rpatch=5) */
            tracked_proc_t p_overwrite = p;
            p_overwrite.pin_done = true; p_overwrite.pin_ok = true; p_overwrite.cvar_val_after = 0;
            assert(retail_apply_scan_result(&p_overwrite, RETAIL_PLAN_SCAN_INITIAL, &clean1, 16000, &bcast) == RETAIL_EVT_NONE);
            assert(p_overwrite.retail_single_verified);
            cnwow_retail_scan_t rewrite1 = { .patched = 1, .raw_patched = 0, .parsed_patched = 1, .raw_matched = 1, .parsed_matched = 1 };
            assert(retail_apply_scan_result(&p_overwrite, RETAIL_PLAN_SCAN_INITIAL, &rewrite1, 20000, &bcast) == RETAIL_EVT_EXTRA_PARSED);
            assert(!p_overwrite.retail_single_verified);
            assert(retail_apply_scan_result(&p_overwrite, RETAIL_PLAN_SCAN_INITIAL, &gone, 27000, &bcast) == RETAIL_EVT_NONE);
            assert(!p_overwrite.retail_single_verified);
            sb = false;
            assert(!retail_finish_single_copy(&p_overwrite, &sb) && sb);
            assert(p_overwrite.retail_done && !p_overwrite.retail_confirmed && p_overwrite.retail_unverified);
            pthread_mutex_lock(&g_lock);
            g_proc_count = 0;
            pthread_mutex_unlock(&g_lock);
        }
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
        /* Cold boot: t2 read-only beacon appears late at t=16000 (age=15s > RETAIL_FAST_WINDOW_MS) with 2 raw addresses */
        cnwow_retail_scan_t raw2 = {
            .patched = 0, .raw_patched = 0, .parsed_patched = 0,
            .raw_matched = 2, .parsed_matched = 0,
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

/* ---- Portable arm64 Mach-O 64-bit fixture writer (zero <mach-o/loader.h> dependency) ---- */
static void put_u32_le(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void put_u64_le(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

static void write_arm64_macho_fixture(
    const char *path,
    const uint8_t uuid_bytes[16],
    uint64_t data_rva_off,
    uint64_t data_vmsize
) {
    /* Layout (total 4096 bytes):
     *   0x000: mach_header_64 (32 B): ncmds=3, sizeofcmds=328
     *   0x020: LC_SEGMENT_64 "__TEXT" (72 B) + 2 section_64 ("__text", "__cstring", 2*80=160 B) = 232 B
     *   0x108: LC_SEGMENT_64 "__DATA" (72 B)
     *   0x150: LC_UUID (24 B)
     *   0x400..0x4FF: __text (256 B)
     *   0x500..0x57F: __cstring ("overrideArchive\0Whether or not the client loads alternate data\0")
     */
    uint8_t img[4096];
    memset(img, 0, sizeof(img));

    /* mach_header_64 */
    put_u32_le(img + 0,  0xFEEDFACFu); /* MH_MAGIC_64 */
    put_u32_le(img + 4,  0x0100000Cu); /* CPU_TYPE_ARM64 */
    put_u32_le(img + 8,  0u);
    put_u32_le(img + 12, 2u);          /* MH_EXECUTE */
    put_u32_le(img + 16, 3u);          /* ncmds */
    put_u32_le(img + 20, 232u + 72u + 24u);
    put_u32_le(img + 24, 0u);

    /* LC_SEGMENT_64 "__TEXT" at 0x20 */
    uint8_t *tseg = img + 0x20;
    put_u32_le(tseg + 0,  0x19u);      /* LC_SEGMENT_64 */
    put_u32_le(tseg + 4,  232u);
    memcpy(tseg + 8, "__TEXT", 6);
    put_u64_le(tseg + 24, 0x100000000ULL);
    put_u64_le(tseg + 32, 0x1000ULL);
    put_u64_le(tseg + 40, 0ULL);
    put_u64_le(tseg + 48, 0x1000ULL);
    put_u32_le(tseg + 56, 5u);
    put_u32_le(tseg + 60, 5u);
    put_u32_le(tseg + 64, 2u);         /* nsects = 2 */

    /* section_64 "__text" at 0x20 + 72 = 0x68 */
    uint8_t *s_text = img + 0x68;
    memcpy(s_text + 0, "__text", 6);
    memcpy(s_text + 16, "__TEXT", 6);
    put_u64_le(s_text + 32, 0x100000400ULL);
    put_u64_le(s_text + 40, 0x100ULL);
    put_u32_le(s_text + 48, 0x400u);

    /* section_64 "__cstring" at 0x68 + 80 = 0xB8 */
    uint8_t *s_cstr = img + 0xB8;
    memcpy(s_cstr + 0, "__cstring", 9);
    memcpy(s_cstr + 16, "__TEXT", 6);
    put_u64_le(s_cstr + 32, 0x100000500ULL);
    put_u64_le(s_cstr + 40, 0x80ULL);
    put_u32_le(s_cstr + 48, 0x500u);

    /* LC_SEGMENT_64 "__DATA" at 0x108 */
    uint8_t *dseg = img + 0x108;
    put_u32_le(dseg + 0,  0x19u);
    put_u32_le(dseg + 4,  72u);
    memcpy(dseg + 8, "__DATA", 6);
    put_u64_le(dseg + 24, 0x100000000ULL + data_rva_off);
    put_u64_le(dseg + 32, data_vmsize);
    put_u32_le(dseg + 56, 3u);
    put_u32_le(dseg + 60, 3u);

    /* LC_UUID at 0x150 */
    uint8_t *ulc = img + 0x150;
    put_u32_le(ulc + 0, 0x1Bu);        /* LC_UUID */
    put_u32_le(ulc + 4, 24u);
    memcpy(ulc + 8, uuid_bytes, 16);

    const char sig[] = "overrideArchive\0Whether or not the client loads alternate data";
    memcpy(img + 0x500, sig, sizeof(sig));

    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    assert(fwrite(img, 1, sizeof(img), fp) == sizeof(img));
    fclose(fp);
}

static struct {
    pid_t live_pid;
    uint64_t live_start_us;
    char running_fixture_path[512];
    bool running_readable;
    int pin_calls;
    int calibrate_calls;
    uint64_t last_pinned_rva;
    char last_pinned_uuid[40];
} g_id_test;

static bool mock_id_verify_instance(pid_t pid, uint64_t expected_start_us) {
    return (pid == g_id_test.live_pid && expected_start_us > 0 && expected_start_us == g_id_test.live_start_us);
}

static bool mock_id_inspect_running(
    pid_t pid,
    uint64_t expected_start_us,
    const char *path,
    bool scan_strings,
    cnwow_binary_info_t *out,
    char *err,
    size_t errcap
) {
    (void)path;
    if (!mock_id_verify_instance(pid, expected_start_us) || !g_id_test.running_readable) {
        if (err) snprintf(err, errcap, "mock running image unavailable");
        return false;
    }
    return cnwow_inspect_binary_ex(g_id_test.running_fixture_path, scan_strings, out, err, errcap);
}

static bool mock_id_calibrate_running(
    pid_t pid,
    uint64_t expected_start_us,
    const cnwow_binary_info_t *bin,
    cnwow_calibration_t *out
) {
    memset(out, 0, sizeof(*out));
    cnwow_binary_info_t live;
    char err[128] = {0};
    if (!mock_id_inspect_running(pid, expected_start_us, bin->binary_path, false, &live, err, sizeof(err))) {
        out->identity_fail = CNWOW_ID_FAIL_UNREADABLE;
        snprintf(out->error, sizeof(out->error), "%s", err[0] ? err : "running image unreadable");
        return false;
    }
    if (!cnwow_verify_running_binary_identity(bin, &live, out->error, sizeof(out->error))) {
        out->identity_fail = CNWOW_ID_FAIL_MISMATCH;
        out->terminal_error = true;
        return false;
    }
    g_id_test.calibrate_calls++;
    out->found = true;
    out->uncensor_rva = bin->data_rva_start + 0x100ULL;
    out->cvar_ptr_rva = bin->data_rva_start + 0x10ULL;
    return true;
}

static const uint32_t *g_ctor_cal_insns = NULL;
static int g_ctor_cal_count = 0;
static const uint32_t *g_ctor_callee_insns = NULL;
static int g_ctor_callee_count = 0;
static uint64_t g_ctor_callee_rva = 0;
static const uint32_t *g_ctor_cold_insns = NULL;
static int g_ctor_cold_count = 0;

static bool mock_ctor_calibrate_running(
    pid_t pid,
    uint64_t expected_start_us,
    const cnwow_binary_info_t *bin,
    cnwow_calibration_t *out
) {
    memset(out, 0, sizeof(*out));
    cnwow_binary_info_t live;
    char err[128] = {0};
    if (!mock_id_inspect_running(pid, expected_start_us, bin->binary_path, false, &live, err, sizeof(err))) {
        out->identity_fail = CNWOW_ID_FAIL_UNREADABLE;
        snprintf(out->error, sizeof(out->error), "%s", err[0] ? err : "running image unreadable");
        return false;
    }
    if (!cnwow_verify_running_binary_identity(bin, &live, out->error, sizeof(out->error))) {
        out->identity_fail = CNWOW_ID_FAIL_MISMATCH;
        out->terminal_error = true;
        return false;
    }
    g_id_test.calibrate_calls++;
    uint32_t field_off = cnwow_ctor_find_default_field_with_callee_ex(
        g_ctor_cal_insns, g_ctor_cal_count,
        g_ctor_callee_insns, g_ctor_callee_count,
        g_ctor_callee_rva,
        g_ctor_cold_insns, g_ctor_cold_count
    );
    if (field_off == 0) {
        snprintf(out->error, sizeof(out->error), "未能证实构造函数默认字段的对象来源");
        return false;
    }
    out->found = true;
    out->field_offset = field_off;
    out->uncensor_rva = bin->data_rva_start + field_off;
    out->cvar_ptr_rva = bin->data_rva_start + 0x10ULL;
    return true;
}

static bool mock_id_pin_target(
    pid_t pid,
    uint64_t expected_start_us,
    const cnwow_binary_info_t *bin,
    uint64_t rva,
    uint64_t cvar_ptr_rva,
    cnwow_pin_phase1_cb_t on_phase1,
    void *cb_ctx,
    cnwow_pin_report_t *rep
) {
    (void)cvar_ptr_rva;
    memset(rep, 0, sizeof(*rep));
    cnwow_binary_info_t live;
    char err[128] = {0};
    if (!mock_id_inspect_running(pid, expected_start_us, bin->binary_path, false, &live, err, sizeof(err))) {
        rep->identity_fail = CNWOW_ID_FAIL_UNREADABLE;
        snprintf(rep->error, sizeof(rep->error), "%s", err[0] ? err : "running image unreadable");
        if (on_phase1) on_phase1(rep, cb_ctx);
        return false;
    }
    if (!cnwow_verify_running_binary_identity(bin, &live, rep->error, sizeof(rep->error))) {
        rep->identity_fail = CNWOW_ID_FAIL_MISMATCH;
        if (on_phase1) on_phase1(rep, cb_ctx);
        return false;
    }
    g_id_test.pin_calls++;
    g_id_test.last_pinned_rva = rva;
    snprintf(g_id_test.last_pinned_uuid, sizeof(g_id_test.last_pinned_uuid), "%s", bin->uuid_str);
    rep->ok = true;
    rep->writes_ok = 1;
    rep->cvar_val_after = 0;
    if (on_phase1) on_phase1(rep, cb_ctx);
    return true;
}

static char g_02a_late_fixture[512];
static bool g_02a_late_unreadable = false;
static bool g_02b_attach_instance_changed = false;

static bool mock_02b_attach_fail_cal(
    pid_t pid,
    uint64_t expected_start_us,
    const cnwow_binary_info_t *bin,
    cnwow_calibration_t *out
) {
    (void)pid; (void)expected_start_us; (void)bin;
    memset(out, 0, sizeof(*out));
    out->cur_cvar_val = -1;
    out->identity_fail = g_02b_attach_instance_changed ? CNWOW_ID_FAIL_MISMATCH : CNWOW_ID_FAIL_UNREADABLE;
    snprintf(out->error, sizeof(out->error), "mock task_for_pid fail");
    return false;
}

static bool mock_02b_attach_fail_pin(
    pid_t pid,
    uint64_t expected_start_us,
    const cnwow_binary_info_t *bin,
    uint64_t rva,
    uint64_t cvar_ptr_rva,
    cnwow_pin_phase1_cb_t on_phase1,
    void *cb_ctx,
    cnwow_pin_report_t *rep
) {
    (void)pid; (void)expected_start_us; (void)bin; (void)rva; (void)cvar_ptr_rva;
    memset(rep, 0, sizeof(*rep));
    rep->cvar_val_after = -1;
    rep->last_kr = KERN_FAILURE;
    rep->identity_fail = g_02b_attach_instance_changed ? CNWOW_ID_FAIL_MISMATCH : CNWOW_ID_FAIL_UNREADABLE;
    snprintf(rep->error, sizeof(rep->error), "mock task_for_pid fail");
    if (on_phase1) on_phase1(rep, cb_ctx);
    return false;
}

static bool mock_02a_late_cal_reverify(
    pid_t pid,
    uint64_t expected_start_us,
    const cnwow_binary_info_t *bin,
    cnwow_calibration_t *out
) {
    /* Simulate running image changing or becoming unreadable AFTER pre-check passed! */
    if (g_02a_late_unreadable) {
        g_id_test.running_readable = false;
    } else if (g_02a_late_fixture[0]) {
        snprintf(g_id_test.running_fixture_path, sizeof(g_id_test.running_fixture_path), "%s", g_02a_late_fixture);
    }
    return mock_id_calibrate_running(pid, expected_start_us, bin, out);
}

static bool mock_02a_late_pin_reverify(
    pid_t pid,
    uint64_t expected_start_us,
    const cnwow_binary_info_t *bin,
    uint64_t rva,
    uint64_t cvar_ptr_rva,
    cnwow_pin_phase1_cb_t on_phase1,
    void *cb_ctx,
    cnwow_pin_report_t *rep
) {
    if (g_02a_late_unreadable) {
        g_id_test.running_readable = false;
    } else if (g_02a_late_fixture[0]) {
        snprintf(g_id_test.running_fixture_path, sizeof(g_id_test.running_fixture_path), "%s", g_02a_late_fixture);
    }
    return mock_id_pin_target(pid, expected_start_us, bin, rva, cvar_ptr_rva, on_phase1, cb_ctx, rep);
}

static bool mock_id_pin_fail(
    pid_t pid,
    uint64_t expected_start_us,
    const cnwow_binary_info_t *bin,
    uint64_t rva,
    uint64_t cvar_ptr_rva,
    cnwow_pin_phase1_cb_t on_phase1,
    void *cb_ctx,
    cnwow_pin_report_t *rep
) {
    (void)pid; (void)expected_start_us; (void)bin; (void)rva; (void)cvar_ptr_rva;
    g_id_test.pin_calls++;
    memset(rep, 0, sizeof(*rep));
    rep->ok = false;
    snprintf(rep->error, sizeof(rep->error), "simulated uncensor pin failure");
    if (on_phase1) on_phase1(rep, cb_ctx);
    return false;
}

static bool mock_id_cal_fail(
    pid_t pid,
    uint64_t expected_start_us,
    const cnwow_binary_info_t *bin,
    cnwow_calibration_t *out
) {
    (void)pid; (void)expected_start_us; (void)bin;
    g_id_test.calibrate_calls++;
    memset(out, 0, sizeof(*out));
    snprintf(out->error, sizeof(out->error), "simulated calibration business failure");
    return false;
}

static int g_mock_retail_op_calls = 0;
static int mock_retail_patch_full(pid_t p, uint64_t st_us, int exp, cnwow_retail_scan_t *o) {
    (void)p; (void)st_us; (void)exp;
    if (o) { memset(o, 0, sizeof(*o)); o->patched = 1; o->parsed_matched = 1; }
    g_mock_retail_op_calls++;
    return 1;
}
static int mock_retail_patch_near(pid_t p, uint64_t st_us, int exp,
                                  const uint64_t *c, int n, uint64_t r, cnwow_retail_scan_t *o) {
    (void)p; (void)st_us; (void)exp; (void)c; (void)n; (void)r;
    if (o) { memset(o, 0, sizeof(*o)); o->patched = 1; o->parsed_matched = 1; }
    g_mock_retail_op_calls++;
    return 1;
}

static void test_running_binary_identity_and_pid_reuse(const char *tmpdir) {
    char cdir[512], cfile[560], fix_a[512], fix_b[512], missing_disk[512], cmd[640];
    snprintf(cdir, sizeof(cdir), "%s/id_cache", tmpdir);
    snprintf(cfile, sizeof(cfile), "%s/offsets.tsv", cdir);
    snprintf(fix_a, sizeof(fix_a), "%s/wow_image_a.macho", tmpdir);
    snprintf(fix_b, sizeof(fix_b), "%s/wow_image_b.macho", tmpdir);
    snprintf(missing_disk, sizeof(missing_disk), "%s/unreadable_disk.macho", tmpdir);
    snprintf(cmd, sizeof(cmd), "rm -rf '%s' '%s' '%s' '%s'", cdir, fix_a, fix_b, missing_disk);
    assert(system(cmd) == 0);

    const uint8_t uuid_a[16] = { 0x11,0x11,0x11,0x11, 0x22,0x22, 0x33,0x33, 0x44,0x44, 0x55,0x55,0x55,0x55,0x55,0x55 };
    const uint8_t uuid_b[16] = { 0xAA,0xAA,0xAA,0xAA, 0xBB,0xBB, 0xCC,0xCC, 0xDD,0xDD, 0xEE,0xEE,0xEE,0xEE,0xEE,0xEE };
    write_arm64_macho_fixture(fix_a, uuid_a, 0x6000000ULL, 0x200000ULL);
    write_arm64_macho_fixture(fix_b, uuid_b, 0x6400000ULL, 0x200000ULL);

    cnwow_binary_info_t info_a, info_b;
    char err[128] = {0};
    assert(cnwow_inspect_binary_ex(fix_a, true, &info_a, err, sizeof(err)) && info_a.valid && info_a.has_override_str);
    assert(cnwow_inspect_binary_ex(fix_b, true, &info_b, err, sizeof(err)) && info_b.valid && info_b.has_override_str);
    assert(strcmp(info_a.uuid_str, info_b.uuid_str) != 0);
    assert(!cnwow_verify_running_binary_identity(&info_b, &info_a, err, sizeof(err)));
    assert(cnwow_verify_running_binary_identity(&info_a, &info_a, err, sizeof(err)));

    uid_t my_uid = default_cache_required_uid();
    bool save_ok = false;
    assert(load_offsets_at_ex(cdir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_MISSING && save_ok);
    /* Seed disk image B's UUID in cache via unified production entrypoint, while running process is image A! */
    assert(sync_and_persist_offsets_ex(cdir, cfile, my_uid, NULL, NULL, true, info_b.uuid_str, 0x6400128ULL, 0x6400010ULL, NULL, NULL));

    char before_tsv[4096] = {0}, after_tsv[4096] = {0};
    size_t before_len = 0, after_len = 0;
    assert(read_file_bytes(cfile, before_tsv, sizeof(before_tsv), &before_len));

    const uncensor_target_ops_t mock_ops = {
        .verify_instance   = mock_id_verify_instance,
        .inspect_disk      = cnwow_inspect_binary_ex,
        .inspect_running   = mock_id_inspect_running,
        .calibrate_running = mock_id_calibrate_running,
        .pin_target        = mock_id_pin_target,
    };

    /* 1. R6 P1 #2 (cached path): Disk has Image B (cached), running process is Image A -> 0 writes, 0 pin calls! */
    memset(&g_id_test, 0, sizeof(g_id_test));
    g_id_test.live_pid = 6001;
    g_id_test.live_start_us = 100000ULL;
    snprintf(g_id_test.running_fixture_path, sizeof(g_id_test.running_fixture_path), "%s", fix_a);
    g_id_test.running_readable = true;

    memset(g_procs, 0, sizeof(g_procs));
    g_proc_count = 1;
    g_procs[0].pid = 6001;
    g_procs[0].start_time_us = 100000ULL;
    g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
    g_procs[0].pin_started = true;

    run_uncensor_target_with_ops(6001, 100000ULL, CNWOW_FLAVOR_RETAIL, fix_b, &mock_ops, cdir, cfile, my_uid);
    assert(g_id_test.pin_calls == 0 && g_id_test.calibrate_calls == 0);
    assert(g_procs[0].pin_done && !g_procs[0].pin_ok);
    assert(read_file_bytes(cfile, after_tsv, sizeof(after_tsv), &after_len) &&
           after_len == before_len && memcmp(after_tsv, before_tsv, before_len) == 0);

    /* 2. R6 P1 #2 (uncached calibration path): Disk has Image A (uncached), running process is Image B -> 0 calibrates, 0 cache saves! */
    g_id_test.pin_calls = 0;
    g_id_test.calibrate_calls = 0;
    snprintf(g_id_test.running_fixture_path, sizeof(g_id_test.running_fixture_path), "%s", fix_b);
    run_uncensor_target_with_ops(6001, 100000ULL, CNWOW_FLAVOR_RETAIL, fix_a, &mock_ops, cdir, cfile, my_uid);
    assert(g_id_test.pin_calls == 0 && g_id_test.calibrate_calls == 0);
    uint64_t tmp_rva = 0, tmp_cptr = 0;
    assert(!lookup_offset_locked(info_a.uuid_str, &tmp_rva, &tmp_cptr));
    assert(read_file_bytes(cfile, after_tsv, sizeof(after_tsv), &after_len) &&
           after_len == before_len && memcmp(after_tsv, before_tsv, before_len) == 0);

    /* 3. R6 P1 #2 (running image identity unreadable while disk is readable & cached): 0 writes! */
    g_id_test.running_readable = false;
    run_uncensor_target_with_ops(6001, 100000ULL, CNWOW_FLAVOR_RETAIL, fix_b, &mock_ops, cdir, cfile, my_uid);
    assert(g_id_test.pin_calls == 0 && g_id_test.calibrate_calls == 0);

    /* 4. Matching disk & running image (Image B == Image B) -> succeeds cleanly */
    g_id_test.running_readable = true;
    snprintf(g_id_test.running_fixture_path, sizeof(g_id_test.running_fixture_path), "%s", fix_b);
    run_uncensor_target_with_ops(6001, 100000ULL, CNWOW_FLAVOR_RETAIL, fix_b, &mock_ops, cdir, cfile, my_uid);
    assert(g_id_test.pin_calls == 1 && strcmp(g_id_test.last_pinned_uuid, info_b.uuid_str) == 0);

    /* 5. External-drive fallback (disk unreadable, running Image B confirmed from VM) -> succeeds cleanly */
    g_id_test.pin_calls = 0;
    run_uncensor_target_with_ops(6001, 100000ULL, CNWOW_FLAVOR_RETAIL, missing_disk, &mock_ops, cdir, cfile, my_uid);
    assert(g_id_test.pin_calls == 1 && strcmp(g_id_test.last_pinned_uuid, info_b.uuid_str) == 0);

    /* 6. R6 P2 #5 + Finding 02: Queued Retail task gated by BOTH live (pid, start_time_us) AND
     *    shared binary-identity state (BIN_ID_PENDING / BIN_ID_VERIFIED / BIN_ID_REJECTED)! */
    {
        const retail_patch_ops_t mock_retail_ops = {
            .verify_instance = mock_id_verify_instance,
            .verify_bin_id   = is_tracked_bin_id_verified,
            .patch_full      = mock_retail_patch_full,
            .patch_near      = mock_retail_patch_near,
        };
        g_mock_retail_op_calls = 0;
        g_id_test.live_pid = 8888;
        g_id_test.live_start_us = 2000000ULL; /* New instance #2 now owns PID 8888! */

        pthread_mutex_lock(&g_lock);
        g_uncensor_enabled = true;
        memset(g_procs, 0, sizeof(g_procs));
        g_proc_count = 1;
        g_procs[0].pid = 8888;
        g_procs[0].start_time_us = 2000000ULL;
        g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
        g_procs[0].bin_id_state = BIN_ID_PENDING;
        assert(!retail_proc_eligible_locked(&g_procs[0]));
        pthread_mutex_unlock(&g_lock);

        cnwow_retail_scan_t rstats;
        uint64_t t2_center = 0x120000000ULL;
        /* (a) BIN_ID_PENDING MUST block Retail execution with 0 callbacks */
        assert(!retail_execute_todo_item(8888, 2000000ULL, RETAIL_PLAN_SCAN_INITIAL, NULL, 0, &mock_retail_ops, &rstats));
        assert(!retail_execute_todo_item(8888, 2000000ULL, RETAIL_PLAN_SCAN_NEAR_T2, &t2_center, 1, &mock_retail_ops, &rstats));
        assert(g_mock_retail_op_calls == 0);

        /* (b) Queued tasks from exited instance #1 (pid=8888, start=1000000ULL) MUST be rejected with 0 ops */
        set_tracked_bin_id_state(8888, 2000000ULL, BIN_ID_VERIFIED);
        assert(!retail_execute_todo_item(8888, 1000000ULL, RETAIL_PLAN_SCAN_INITIAL, NULL, 0, &mock_retail_ops, &rstats));
        assert(!retail_execute_todo_item(8888, 1000000ULL, RETAIL_PLAN_SCAN_NEAR_T2, &t2_center, 1, &mock_retail_ops, &rstats));
        assert(!retail_execute_todo_item(8888, 1000000ULL, RETAIL_PLAN_SCAN_CONFIRM, NULL, 0, &mock_retail_ops, &rstats));
        assert(!retail_execute_todo_item(8888, 0ULL, RETAIL_PLAN_SCAN_INITIAL, NULL, 0, &mock_retail_ops, &rstats));
        assert(g_mock_retail_op_calls == 0);

        /* (c) Queued while BIN_ID_VERIFIED, then rejected BEFORE execution -> MUST abort with 0 callbacks */
        pthread_mutex_lock(&g_lock);
        assert(retail_proc_eligible_locked(&g_procs[0]));
        pthread_mutex_unlock(&g_lock);
        set_tracked_bin_id_state(8888, 2000000ULL, BIN_ID_REJECTED);
        pthread_mutex_lock(&g_lock);
        assert(!retail_proc_eligible_locked(&g_procs[0]));
        pthread_mutex_unlock(&g_lock);
        assert(!retail_execute_todo_item(8888, 2000000ULL, RETAIL_PLAN_SCAN_INITIAL, NULL, 0, &mock_retail_ops, &rstats));
        assert(!retail_execute_todo_item(8888, 2000000ULL, RETAIL_PLAN_SCAN_NEAR_T2, &t2_center, 1, &mock_retail_ops, &rstats));
        assert(g_mock_retail_op_calls == 0);

        /* (d) Current live & verified instance #2 proceeds cleanly */
        set_tracked_bin_id_state(8888, 2000000ULL, BIN_ID_VERIFIED);
        assert(retail_execute_todo_item(8888, 2000000ULL, RETAIL_PLAN_SCAN_INITIAL, NULL, 0, &mock_retail_ops, &rstats));
        assert(g_mock_retail_op_calls == 1 && rstats.patched == 1);

        /* (e) End-to-end Finding 02: disk=Image B vs running=Image A mismatch -> run_uncensor_target_with_ops
         *     marks BIN_ID_REJECTED, Retail scheduler excludes it, and execution callback stays 0! */
        g_mock_retail_op_calls = 0;
        g_id_test.pin_calls = 0;
        g_id_test.calibrate_calls = 0;
        g_id_test.live_pid = 8890;
        g_id_test.live_start_us = 3000000ULL;
        g_id_test.running_readable = true;
        snprintf(g_id_test.running_fixture_path, sizeof(g_id_test.running_fixture_path), "%s", fix_a);
        pthread_mutex_lock(&g_lock);
        memset(g_procs, 0, sizeof(g_procs));
        g_proc_count = 1;
        g_procs[0].pid = 8890;
        g_procs[0].start_time_us = 3000000ULL;
        g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
        g_procs[0].pin_started = true;
        g_procs[0].bin_id_state = BIN_ID_PENDING;
        pthread_mutex_unlock(&g_lock);
        run_uncensor_target_with_ops(8890, 3000000ULL, CNWOW_FLAVOR_RETAIL, fix_b, &mock_ops, cdir, cfile, my_uid);
        pthread_mutex_lock(&g_lock);
        assert(g_procs[0].bin_id_state == BIN_ID_REJECTED);
        assert(!retail_proc_eligible_locked(&g_procs[0]));
        pthread_mutex_unlock(&g_lock);
        assert(!retail_execute_todo_item(8890, 3000000ULL, RETAIL_PLAN_SCAN_INITIAL, NULL, 0, &mock_retail_ops, &rstats));
        assert(g_id_test.pin_calls == 0 && g_id_test.calibrate_calls == 0 && g_mock_retail_op_calls == 0);

        /* (f) External-drive TCC positive case: disk unreadable, running Image B confirmed from VM ->
         *     BIN_ID_VERIFIED -> Retail eligible & executes cleanly! */
        g_mock_retail_op_calls = 0;
        g_id_test.pin_calls = 0;
        snprintf(g_id_test.running_fixture_path, sizeof(g_id_test.running_fixture_path), "%s", fix_b);
        pthread_mutex_lock(&g_lock);
        g_procs[0].bin_id_state = BIN_ID_PENDING;
        g_procs[0].pin_done = false;
        g_procs[0].pin_ok = false;
        pthread_mutex_unlock(&g_lock);
        run_uncensor_target_with_ops(8890, 3000000ULL, CNWOW_FLAVOR_RETAIL, missing_disk, &mock_ops, cdir, cfile, my_uid);
        pthread_mutex_lock(&g_lock);
        assert(g_procs[0].bin_id_state == BIN_ID_VERIFIED);
        assert(retail_proc_eligible_locked(&g_procs[0]));
        pthread_mutex_unlock(&g_lock);
        assert(retail_execute_todo_item(8890, 3000000ULL, RETAIL_PLAN_SCAN_INITIAL, NULL, 0, &mock_retail_ops, &rstats));
        assert(g_id_test.pin_calls == 1 && g_mock_retail_op_calls == 1);

        /* (g) Independence after identity verification: uncensor pin_target failure (AND uncached calibration
         *     business failure) MUST preserve BIN_ID_VERIFIED so Retail loading screen still executes! */
        uncensor_target_ops_t pin_fail_ops = mock_ops;
        pin_fail_ops.pin_target = mock_id_pin_fail;
        g_mock_retail_op_calls = 0;
        g_id_test.pin_calls = 0;
        pthread_mutex_lock(&g_lock);
        g_procs[0].bin_id_state = BIN_ID_PENDING;
        g_procs[0].pin_done = false;
        g_procs[0].pin_ok = false;
        pthread_mutex_unlock(&g_lock);
        run_uncensor_target_with_ops(8890, 3000000ULL, CNWOW_FLAVOR_RETAIL, fix_b, &pin_fail_ops, cdir, cfile, my_uid);
        pthread_mutex_lock(&g_lock);
        assert(g_procs[0].bin_id_state == BIN_ID_VERIFIED && g_procs[0].pin_done && !g_procs[0].pin_ok);
        assert(retail_proc_eligible_locked(&g_procs[0]));
        pthread_mutex_unlock(&g_lock);
        assert(retail_execute_todo_item(8890, 3000000ULL, RETAIL_PLAN_SCAN_INITIAL, NULL, 0, &mock_retail_ops, &rstats));
        assert(g_id_test.pin_calls == 1 && g_mock_retail_op_calls == 1);

        uncensor_target_ops_t cal_fail_ops = mock_ops;
        cal_fail_ops.calibrate_running = mock_id_cal_fail;
        g_mock_retail_op_calls = 0;
        g_id_test.calibrate_calls = 0;
        snprintf(g_id_test.running_fixture_path, sizeof(g_id_test.running_fixture_path), "%s", fix_a); /* uncached Image A */
        pthread_mutex_lock(&g_lock);
        g_procs[0].bin_id_state = BIN_ID_PENDING;
        g_procs[0].calibrating = false;
        g_procs[0].pin_done = false;
        g_procs[0].pin_ok = false;
        pthread_mutex_unlock(&g_lock);
        run_uncensor_target_with_ops(8890, 3000000ULL, CNWOW_FLAVOR_RETAIL, fix_a, &cal_fail_ops, cdir, cfile, my_uid);
        pthread_mutex_lock(&g_lock);
        assert(g_procs[0].bin_id_state == BIN_ID_VERIFIED && !g_procs[0].calibrating && g_procs[0].pin_done && !g_procs[0].pin_ok);
        assert(retail_proc_eligible_locked(&g_procs[0]));
        pthread_mutex_unlock(&g_lock);
        assert(retail_execute_todo_item(8890, 3000000ULL, RETAIL_PLAN_SCAN_INITIAL, NULL, 0, &mock_retail_ops, &rstats));
        assert(g_id_test.calibrate_calls == 1 && g_mock_retail_op_calls == 1);

        /* (h) Finding 02a: Pre-check passes (BIN_ID_VERIFIED), then subsequent re-verification discovers
         *     explicit mismatch (BIN_ID_REJECTED) OR unreadable running image (BIN_ID_PENDING) on BOTH
         *     uncached AND cached paths -> MUST revoke/pause Retail with 0 callbacks! */
        uncensor_target_ops_t late_ops = mock_ops;
        late_ops.calibrate_running = mock_02a_late_cal_reverify;
        late_ops.pin_target        = mock_02a_late_pin_reverify;

        for (int is_cached = 0; is_cached <= 1; is_cached++) {
            for (int fail_unreadable = 0; fail_unreadable <= 1; fail_unreadable++) {
                const char *target_fix = is_cached ? fix_b : fix_a;
                const char *other_fix  = is_cached ? fix_a : fix_b;
                g_mock_retail_op_calls = 0;
                g_id_test.pin_calls = 0;
                g_id_test.calibrate_calls = 0;
                g_id_test.running_readable = true;
                snprintf(g_id_test.running_fixture_path, sizeof(g_id_test.running_fixture_path), "%s", target_fix);
                g_02a_late_unreadable = (fail_unreadable != 0);
                snprintf(g_02a_late_fixture, sizeof(g_02a_late_fixture), "%s", fail_unreadable ? "" : other_fix);

                pthread_mutex_lock(&g_lock);
                g_procs[0].bin_id_state = BIN_ID_PENDING;
                g_procs[0].calibrating = false;
                g_procs[0].need_restart = false;
                g_procs[0].pin_done = false;
                g_procs[0].pin_ok = false;
                pthread_mutex_unlock(&g_lock);

                run_uncensor_target_with_ops(8890, 3000000ULL, CNWOW_FLAVOR_RETAIL, target_fix, &late_ops, cdir, cfile, my_uid);
                pthread_mutex_lock(&g_lock);
                bin_id_state_t expected_st = fail_unreadable ? BIN_ID_PENDING : BIN_ID_REJECTED;
                assert(g_procs[0].bin_id_state == expected_st);
                assert(!retail_proc_eligible_locked(&g_procs[0]));
                pthread_mutex_unlock(&g_lock);
                assert(!retail_execute_todo_item(8890, 3000000ULL, RETAIL_PLAN_SCAN_INITIAL, NULL, 0, &mock_retail_ops, &rstats));
                assert(!retail_execute_todo_item(8890, 3000000ULL, RETAIL_PLAN_SCAN_NEAR_T2, &t2_center, 1, &mock_retail_ops, &rstats));
                assert(g_mock_retail_op_calls == 0);
            }
        }
        g_id_test.running_readable = true;
        g_02a_late_unreadable = false;
        g_02a_late_fixture[0] = '\0';

        /* (i) Finding 02b: Deterministic 4-case offline attach-fail matrix (cached/uncached x same live
         *     instance -> BIN_ID_PENDING vs changed instance -> BIN_ID_REJECTED, 0 Retail callbacks &
         *     rpatch=0), PLUS real cnwow_pin_uncensor_inst_ex forked Apple-signed child check with explicit ran/skipped status! */
        {
            uncensor_target_ops_t att_ops = mock_ops;
            att_ops.calibrate_running = mock_02b_attach_fail_cal;
            att_ops.pin_target        = mock_02b_attach_fail_pin;
            for (int is_cached = 0; is_cached <= 1; is_cached++) {
                for (int inst_chg = 0; inst_chg <= 1; inst_chg++) {
                    const char *target_fix = is_cached ? fix_b : fix_a;
                    g_02b_attach_instance_changed = (inst_chg != 0);
                    g_mock_retail_op_calls = 0;
                    g_id_test.live_pid = 8890;
                    g_id_test.live_start_us = 3000000ULL;
                    g_id_test.running_readable = true;
                    snprintf(g_id_test.running_fixture_path, sizeof(g_id_test.running_fixture_path), "%s", target_fix);

                    pthread_mutex_lock(&g_lock);
                    g_procs[0].pid = 8890;
                    g_procs[0].start_time_us = 3000000ULL;
                    g_procs[0].bin_id_state = BIN_ID_PENDING;
                    g_procs[0].calibrating = false;
                    g_procs[0].need_restart = false;
                    g_procs[0].pin_done = false;
                    g_procs[0].pin_ok = false;
                    pthread_mutex_unlock(&g_lock);

                    run_uncensor_target_with_ops(8890, 3000000ULL, CNWOW_FLAVOR_RETAIL, target_fix, &att_ops, cdir, cfile, my_uid);
                    char st_line[512] = {0};
                    pthread_mutex_lock(&g_lock);
                    bin_id_state_t exp_st = inst_chg ? BIN_ID_REJECTED : BIN_ID_PENDING;
                    assert(g_procs[0].bin_id_state == exp_st);
                    assert(g_procs[0].pin_done && !g_procs[0].pin_ok);
                    assert(!retail_proc_eligible_locked(&g_procs[0]));
                    build_state_line_locked(st_line, sizeof(st_line));
                    pthread_mutex_unlock(&g_lock);
                    assert(strstr(st_line, "\trpatch=0\t") != NULL);
                    assert(!retail_execute_todo_item(8890, 3000000ULL, RETAIL_PLAN_SCAN_INITIAL, NULL, 0, &mock_retail_ops, &rstats));
                    assert(!retail_execute_todo_item(8890, 3000000ULL, RETAIL_PLAN_SCAN_NEAR_T2, &t2_center, 1, &mock_retail_ops, &rstats));
                    assert(g_mock_retail_op_calls == 0);
                }
            }
            g_02b_attach_instance_changed = false;

            const char *live_02b_status = "skipped";
            if (geteuid() != 0) {
                pid_t spid = fork();
                if (spid == 0) {
                    execl("/bin/sleep", "sleep", "5", (char *)NULL);
                    _exit(127);
                }
                if (spid > 0) {
                    uint64_t sstart = 0;
                    char spath[512] = {0};
                    for (int wi = 0; wi < 100; wi++) {
                        if (cnwow_query_proc_info(spid, &sstart, NULL, spath, sizeof(spath)) &&
                            strstr(spath, "/sleep") != NULL && sstart != 0) {
                            break;
                        }
                        usleep(10000);
                    }
                    if (sstart != 0 && cnwow_verify_proc_start_us(spid, sstart)) {
                        live_02b_status = "ran";
                        uncensor_target_ops_t real_pin_ops = mock_ops;
                        real_pin_ops.pin_target = real_pin_target_binary;

                        /* Cached hit on fix_b, live /bin/sleep child -> task_for_pid fails -> UNREADABLE -> BIN_ID_PENDING */
                        g_mock_retail_op_calls = 0;
                        g_id_test.live_pid = spid;
                        g_id_test.live_start_us = sstart;
                        g_id_test.running_readable = true;
                        snprintf(g_id_test.running_fixture_path, sizeof(g_id_test.running_fixture_path), "%s", fix_b);

                        pthread_mutex_lock(&g_lock);
                        g_procs[0].pid = spid;
                        g_procs[0].start_time_us = sstart;
                        g_procs[0].bin_id_state = BIN_ID_PENDING;
                        g_procs[0].calibrating = false;
                        g_procs[0].need_restart = false;
                        g_procs[0].pin_done = false;
                        g_procs[0].pin_ok = false;
                        pthread_mutex_unlock(&g_lock);

                        run_uncensor_target_with_ops(spid, sstart, CNWOW_FLAVOR_RETAIL, fix_b, &real_pin_ops, cdir, cfile, my_uid);
                        char st_line[512] = {0};
                        pthread_mutex_lock(&g_lock);
                        assert(g_procs[0].bin_id_state == BIN_ID_PENDING);
                        assert(g_procs[0].pin_done && !g_procs[0].pin_ok);
                        assert(!retail_proc_eligible_locked(&g_procs[0]));
                        build_state_line_locked(st_line, sizeof(st_line));
                        pthread_mutex_unlock(&g_lock);
                        assert(strstr(st_line, "\trpatch=0\t") != NULL);
                        assert(!retail_execute_todo_item(spid, sstart, RETAIL_PLAN_SCAN_INITIAL, NULL, 0, &mock_retail_ops, &rstats));
                        assert(!retail_execute_todo_item(spid, sstart, RETAIL_PLAN_SCAN_NEAR_T2, &t2_center, 1, &mock_retail_ops, &rstats));
                        assert(g_mock_retail_op_calls == 0);
                    }
                    kill(spid, SIGKILL);
                    (void)waitpid(spid, NULL, 0);
                }
            }
            printf("  [OK] 02b attach-fail parity (4 offline cases passed, 02b_live_attach=%s)\n", live_02b_status);
        }
    }

    /* 7. R6 P2 #8: Initial verify_instance failure ends pinning on matching live entry without polluting reused PID */
    {
        g_id_test.pin_calls = 0;
        g_id_test.calibrate_calls = 0;
        /* Live instance identity check fails (e.g., transient query error) while (6099, 111111) is still tracked */
        g_id_test.live_pid = 9999;
        g_id_test.live_start_us = 999999ULL;

        pthread_mutex_lock(&g_lock);
        g_uncensor_enabled = true;
        memset(g_procs, 0, sizeof(g_procs));
        g_proc_count = 1;
        g_procs[0].pid = 6099;
        g_procs[0].start_time_us = 111111ULL;
        g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
        g_procs[0].pin_started = true;
        pthread_mutex_unlock(&g_lock);
        assert_states("pinning", "idle", "pinning", "0", "before initial verify failure -> pinning");

        run_uncensor_target_with_ops(6099, 111111ULL, CNWOW_FLAVOR_RETAIL, fix_b, &mock_ops, cdir, cfile, my_uid);
        assert(g_id_test.pin_calls == 0 && g_id_test.calibrate_calls == 0);
        pthread_mutex_lock(&g_lock);
        assert(g_procs[0].pin_done && !g_procs[0].pin_ok);
        pthread_mutex_unlock(&g_lock);
        assert_states("failed", "idle", "failed", "0", "initial verify failure ends pinning -> failed");

        /* Late failure from old (6099, 111111) MUST NOT pollute new instance (6099, 222222) reusing same PID */
        pthread_mutex_lock(&g_lock);
        memset(g_procs, 0, sizeof(g_procs));
        g_proc_count = 1;
        g_procs[0].pid = 6099;
        g_procs[0].start_time_us = 222222ULL;
        g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
        g_procs[0].pin_started = true;
        pthread_mutex_unlock(&g_lock);

        run_uncensor_target_with_ops(6099, 111111ULL, CNWOW_FLAVOR_RETAIL, fix_b, &mock_ops, cdir, cfile, my_uid);
        assert(g_id_test.pin_calls == 0 && g_id_test.calibrate_calls == 0);
        pthread_mutex_lock(&g_lock);
        assert(!g_procs[0].pin_done && g_procs[0].pin_started);
        pthread_mutex_unlock(&g_lock);
        assert_states("pinning", "idle", "pinning", "0", "late failure from old start_us must not pollute new instance");
    }

    /* 8. Interprocedural object-identity gate on auto-calibration (all negative counterexamples +
     *    BOTH real Retail 12.1.7.71319 and real Forever 1.60.1.71346 end-to-end persist & reload):
     *    - 8a: Ordinary helper returning ANOTHER object + caller storing BOTH static table pointer
     *          (`ADRP+ADD -> STR [X0,#0]`) AND bool field (`STRB W19, [X0,#0x40]`).
     *    - 8b: Ambiguous dual-offset stores even with a proven Base::Base + noreturn trap.
     *    - 8c: Caller conditional branch skipping `MOV X0, X20` restore so one path passes another object.
     *    - 8d: Callee stack-canary cold `BL` targeting a RETURNING helper followed by a 2nd `RET`.
     *    - 8e: Real Retail 12.1.7.71319 CVarBool + Base::Base (@0xB6874) + WoW noreturn trap (@0x4000).
     *    - 8f: Real Forever 1.60.1.71346 CVarBool + Base::Base (@0xB5AE4) + WoW noreturn trap (@0x4000). */
    {
        static const uint32_t k_wow_noreturn_trap[] = {
            0xa9bf7bfdu, 0x910003fdu, 0xd0019703u, 0x911cfc63u,
            0x528010c0u, 0x72b0a200u, 0xd2800001u, 0x52800002u,
            0x94b5672cu, 0xd4200020u /* BRK #1 */
        };
        static const uint32_t k_retail_ctor[] = {
            0xd100c3ffu, 0xa9014ff4u, 0xa9027bfdu, 0x910083fdu,
            0xaa0603e8u, 0xaa0303e6u, 0xaa0203f3u, 0xaa0003f4u,
            0xf90003e7u, 0xd2800003u, 0xaa0803e7u, 0x97ffea28u,
            0x39032013u, 0xd001c388u, 0x910f0108u, 0xf9000008u,
            0x97ffff4bu, 0xaa0003e1u, 0xaa1403e0u, 0x97ffe9e9u,
            0xaa1403e0u, 0xa9427bfdu, 0xa9414ff4u, 0x9100c3ffu,
            0xd65f03c0u
        };
        static const uint32_t k_retail_base[] = {
            0xd10203ffu, 0xa90367fau, 0xa9045ff8u, 0xa90557f6u, 0xa9064ff4u, 0xa9077bfdu, 0x9101c3fdu, 0xaa0703f6u,
            0xaa0603f8u, 0xaa0503f7u, 0xaa0303f4u, 0xaa0203f5u, 0xaa0003f3u, 0xd001c2c8u, 0xf941f508u, 0xf9400108u,
            0xf90017e8u, 0xa900fc1fu, 0xd001c3a8u, 0x91360108u, 0x3203009au, 0xf9000008u, 0xb40002a1u, 0xd28464a8u,
            0xf2b08448u, 0xf2d39c88u, 0xf2f97e48u, 0x3940002bu, 0x3400024bu, 0x52800029u, 0xd280366au, 0xf2c0200au,
            0x13001d6bu, 0x5101056cu, 0x1100816du, 0x7100699fu, 0x1a8b31abu, 0xca0b0108u, 0x9b0a7d08u, 0x3869682bu,
            0x91000529u, 0x35fffeebu, 0x14000004u, 0xd2800008u, 0x90019181u, 0x911d6021u, 0xa9018668u, 0xaa0103e0u,
            0x94c88f85u, 0xaa1303e8u, 0x38058d1fu, 0xaa1303f9u, 0xf8040f28u, 0xa93ee320u, 0x293f5f3au, 0xb001a628u,
            0x3dc2e900u, 0x3c808320u, 0xb4000236u, 0xf9400bb7u, 0xd0fffe08u, 0x9139a108u, 0xd0fffe09u, 0x9139d129u,
            0xa9072668u, 0x52800300u, 0x52800101u, 0x52800122u, 0xd2800003u, 0x128000a4u, 0x52800005u, 0x94b2b7e4u,
            0xa9005c16u, 0xf9004260u, 0x14000004u, 0xb0fffca8u, 0x912ff108u, 0xa907227fu, 0x7901227fu, 0x2a1503e8u,
            0xf90003e8u, 0x900191a1u, 0x913d8021u, 0xaa1903e0u, 0x97fde5eeu, 0xaa1303e8u, 0x380b8d1fu, 0xa93e211fu,
            0x9001a609u, 0x3dc1ed20u, 0x3c9f0100u, 0xb40004d4u, 0xb9400688u, 0x29472a69u, 0x2a080128u, 0x32020108u,
            0xb9003a68u, 0x7100155fu, 0x54000061u, 0xb9400a88u, 0xb9003e68u, 0x91004289u, 0xf9400a8au, 0xf900066au,
            0xaa0a03e8u, 0xc8a8fd33u, 0xeb0a011fu, 0x54000100u, 0xaa0803e9u, 0xf9000668u, 0x9100428au, 0xc8a9fd53u,
            0xeb08013fu, 0xaa0903e8u, 0x54ffff61u, 0x39400288u, 0x340001a8u, 0xb0fffca8u, 0x912ff108u, 0xa900a3ffu,
            0x910023f4u, 0x910023e1u, 0xaa1303e0u, 0x97fffe6du, 0xf9400be8u, 0x91004280u, 0xd2800001u, 0x52800002u,
            0xd63f0100u, 0xf94017e8u, 0xd001c2c9u, 0xf941f529u, 0xf9400129u, 0xeb08013fu, 0x54000121u, 0xaa1303e0u,
            0xa9477bfdu, 0xa9464ff4u, 0xa94557f6u, 0xa9445ff8u, 0xa94367fau, 0x910203ffu, 0xd65f03c0u, 0x94c88000u
        };
        static const uint32_t k_forever_ctor[] = {
            0xd100c3ffu, 0xa9014ff4u, 0xa9027bfdu, 0x910083fdu,
            0xaa0603e8u, 0xaa0303e6u, 0xaa0203f3u, 0xaa0003f4u,
            0xf90003e7u, 0xd2800003u, 0xaa0803e7u, 0x97ffea2cu,
            0x39032013u, 0xd001c1c8u, 0x91094108u, 0xf9000008u,
            0x97ffff4bu, 0xaa0003e1u, 0xaa1403e0u, 0x97ffe9edu,
            0xaa1403e0u, 0xa9427bfdu, 0xa9414ff4u, 0x9100c3ffu,
            0xd65f03c0u
        };
        static const uint32_t k_forever_base[] = {
            0xd10203ffu, 0xa90367fau, 0xa9045ff8u, 0xa90557f6u, 0xa9064ff4u, 0xa9077bfdu, 0x9101c3fdu, 0xaa0703f6u,
            0xaa0603f8u, 0xaa0503f7u, 0xaa0303f4u, 0xaa0203f5u, 0xaa0003f3u, 0xf001c108u, 0xf941f508u, 0xf9400108u,
            0xf90017e8u, 0xa900fc1fu, 0xf001c1e8u, 0x9130c108u, 0x3203009au, 0xf9000008u, 0xb40002a1u, 0xd28464a8u,
            0xf2b08448u, 0xf2d39c88u, 0xf2f97e48u, 0x3940002bu, 0x3400024bu, 0x52800029u, 0xd280366au, 0xf2c0200au,
            0x13001d6bu, 0x5101056cu, 0x1100816du, 0x7100699fu, 0x1a8b31abu, 0xca0b0108u, 0x9b0a7d08u, 0x3869682bu,
            0x91000529u, 0x35fffeebu, 0x14000004u, 0xd2800008u, 0xb0018fa1u, 0x91235421u, 0xa9018668u, 0xaa0103e0u,
            0x94c7a31fu, 0xaa1303e8u, 0x38058d1fu, 0xaa1303f9u, 0xf8040f28u, 0xa93ee320u, 0x293f5f3au, 0xf001a468u,
            0x3dc11100u, 0x3c808320u, 0xb4000236u, 0xf9400bb7u, 0xf0fffe08u, 0x911b0108u, 0xf0fffe09u, 0x911b3129u,
            0xa9072668u, 0x52800300u, 0x52800101u, 0x52800122u, 0xd2800003u, 0x128000a4u, 0x52800005u, 0x94b0ab8eu,
            0xa9005c16u, 0xf9004260u, 0x14000004u, 0xf0fffca8u, 0x91215108u, 0xa907227fu, 0x7901227fu, 0x2a1503e8u,
            0xf90003e8u, 0xb0018fc1u, 0x913ae821u, 0xaa1903e0u, 0x97fdea75u, 0xaa1303e8u, 0x380b8d1fu, 0xa93e211fu,
            0xd001a449u, 0x3dc01520u, 0x3c9f0100u, 0xb40004d4u, 0xb9400688u, 0x29472a69u, 0x2a080128u, 0x32020108u,
            0xb9003a68u, 0x7100155fu, 0x54000061u, 0xb9400a88u, 0xb9003e68u, 0x91004289u, 0xf9400a8au, 0xf900066au,
            0xaa0a03e8u, 0xc8a8fd33u, 0xeb0a011fu, 0x54000100u, 0xaa0803e9u, 0xf9000668u, 0x9100428au, 0xc8a9fd53u,
            0xeb08013fu, 0xaa0903e8u, 0x54ffff61u, 0x39400288u, 0x340001a8u, 0xf0fffca8u, 0x91215108u, 0xa900a3ffu,
            0x910023f4u, 0x910023e1u, 0xaa1303e0u, 0x97fffe6du, 0xf9400be8u, 0x91004280u, 0xd2800001u, 0x52800002u,
            0xd63f0100u, 0xf94017e8u, 0xf001c109u, 0xf941f529u, 0xf9400129u, 0xeb08013fu, 0x54000121u, 0xaa1303e0u,
            0xa9477bfdu, 0xa9464ff4u, 0xa94557f6u, 0xa9445ff8u, 0xa94367fau, 0x910203ffu, 0xd65f03c0u, 0x94c7a000u
        };

        bool save_ok = false;
        assert(load_offsets_at_ex(cdir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_OK);
        uint64_t rva = 0, cptr = 0;
        assert(!lookup_offset_locked(info_a.uuid_str, &rva, &cptr));
        assert(read_file_bytes(cfile, before_tsv, sizeof(before_tsv), &before_len));

        uncensor_target_ops_t ctor_ops = mock_ops;
        ctor_ops.calibrate_running = mock_ctor_calibrate_running;
        g_id_test.live_pid = 6100;
        g_id_test.live_start_us = 333333ULL;
        g_id_test.running_readable = true;
        snprintf(g_id_test.running_fixture_path, sizeof(g_id_test.running_fixture_path), "%s", fix_a);

        /* 8a: Ordinary helper returning ANOTHER object + caller storing static table ptr [X0,#0] + bool [X0,#0x40] */
        static const uint32_t k_other_obj_caller[] = {
            0xaa0203f3u, 0xaa0003f4u, 0x94000010u,
            0xd001c388u, 0x910f0108u, 0xf9000008u,
            0x39010013u, 0xd65f03c0u
        };
        static const uint32_t k_other_obj_callee[] = { 0xf9401000u, 0xd65f03c0u };
        g_ctor_cal_insns    = k_other_obj_caller;
        g_ctor_cal_count    = (int)(sizeof(k_other_obj_caller) / sizeof(k_other_obj_caller[0]));
        g_ctor_callee_insns = k_other_obj_callee;
        g_ctor_callee_count = (int)(sizeof(k_other_obj_callee) / sizeof(k_other_obj_callee[0]));
        g_ctor_callee_rva   = 0x10000ULL;
        g_ctor_cold_insns   = NULL;
        g_ctor_cold_count   = 0;
        g_id_test.calibrate_calls = 0;
        g_id_test.pin_calls = 0;
        pthread_mutex_lock(&g_lock);
        memset(g_procs, 0, sizeof(g_procs));
        g_proc_count = 1;
        g_procs[0].pid = 6100; g_procs[0].start_time_us = 333333ULL; g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
        pthread_mutex_unlock(&g_lock);

        run_uncensor_target_with_ops(6100, 333333ULL, CNWOW_FLAVOR_RETAIL, fix_a, &ctor_ops, cdir, cfile, my_uid);
        assert(g_id_test.calibrate_calls == 1 && g_id_test.pin_calls == 0);
        assert(!lookup_offset_locked(info_a.uuid_str, &rva, &cptr));
        assert(read_file_bytes(cfile, after_tsv, sizeof(after_tsv), &after_len));
        assert(after_len == before_len && memcmp(after_tsv, before_tsv, before_len) == 0);
        assert_states("failed", "idle", "failed", "0", "8a other-object static-table BL X0 -> failed & not cached");
        assert(load_offsets_at_ex(cdir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_OK);
        assert(!lookup_offset_locked(info_a.uuid_str, &rva, &cptr));

        /* 8b: Ambiguous dual-offset stores even with proven Base::Base + noreturn trap -> rejected */
        static const uint32_t k_ambig[] = {
            0xaa0203f3u, 0xaa0003f4u, 0x94000010u,
            0xd001c388u, 0x910f0108u, 0xf9000008u,
            0x39010013u, 0x39032013u, 0xd65f03c0u
        };
        g_ctor_cal_insns    = k_ambig;
        g_ctor_cal_count    = (int)(sizeof(k_ambig) / sizeof(k_ambig[0]));
        g_ctor_callee_insns = k_retail_base;
        g_ctor_callee_count = (int)(sizeof(k_retail_base) / sizeof(k_retail_base[0]));
        g_ctor_callee_rva   = 0xB6874ULL;
        g_ctor_cold_insns   = k_wow_noreturn_trap;
        g_ctor_cold_count   = (int)(sizeof(k_wow_noreturn_trap) / sizeof(k_wow_noreturn_trap[0]));
        g_id_test.calibrate_calls = 0;
        pthread_mutex_lock(&g_lock);
        memset(g_procs, 0, sizeof(g_procs));
        g_proc_count = 1;
        g_procs[0].pid = 6100; g_procs[0].start_time_us = 333333ULL; g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
        pthread_mutex_unlock(&g_lock);

        run_uncensor_target_with_ops(6100, 333333ULL, CNWOW_FLAVOR_RETAIL, fix_a, &ctor_ops, cdir, cfile, my_uid);
        assert(g_id_test.calibrate_calls == 1 && g_id_test.pin_calls == 0);
        assert(!lookup_offset_locked(info_a.uuid_str, &rva, &cptr));
        assert(read_file_bytes(cfile, after_tsv, sizeof(after_tsv), &after_len));
        assert(after_len == before_len && memcmp(after_tsv, before_tsv, before_len) == 0);
        assert_states("failed", "idle", "failed", "0", "8b ambiguous ctor with proven base -> failed & not cached");

        /* 8c: Caller conditional branch skipping `MOV X0, X20` so one path passes another object -> rejected */
        static const uint32_t k_caller_branch_skip[] = {
            0xaa0203f3u, /* MOV X19, X2 */
            0xaa0003f4u, /* MOV X20, X0 */
            0xaa0803e0u, /* MOV X0, X8 (another object!) */
            0x34000041u, /* CBZ W1, +2 (skips MOV X0, X20!) */
            0xaa1403e0u, /* MOV X0, X20 */
            0x94000010u, /* BL identity (returns arg0) */
            0x39010013u, /* STRB W19, [X0, #0x40] */
            0xd65f03c0u  /* RET */
        };
        static const uint32_t k_leaf_identity[] = { 0xf9000401u, 0xd65f03c0u };
        g_ctor_cal_insns    = k_caller_branch_skip;
        g_ctor_cal_count    = (int)(sizeof(k_caller_branch_skip) / sizeof(k_caller_branch_skip[0]));
        g_ctor_callee_insns = k_leaf_identity;
        g_ctor_callee_count = (int)(sizeof(k_leaf_identity) / sizeof(k_leaf_identity[0]));
        g_ctor_callee_rva   = 0x10000ULL;
        g_ctor_cold_insns   = NULL;
        g_ctor_cold_count   = 0;
        g_id_test.calibrate_calls = 0;
        pthread_mutex_lock(&g_lock);
        memset(g_procs, 0, sizeof(g_procs));
        g_proc_count = 1;
        g_procs[0].pid = 6100; g_procs[0].start_time_us = 333333ULL; g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
        pthread_mutex_unlock(&g_lock);

        run_uncensor_target_with_ops(6100, 333333ULL, CNWOW_FLAVOR_RETAIL, fix_a, &ctor_ops, cdir, cfile, my_uid);
        assert(g_id_test.calibrate_calls == 1 && g_id_test.pin_calls == 0);
        assert(!lookup_offset_locked(info_a.uuid_str, &rva, &cptr));
        assert(read_file_bytes(cfile, after_tsv, sizeof(after_tsv), &after_len));
        assert(after_len == before_len && memcmp(after_tsv, before_tsv, before_len) == 0);
        assert_states("failed", "idle", "failed", "0", "8c caller conditional branch -> failed & not cached");
        assert(load_offsets_at_ex(cdir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_OK);
        assert(!lookup_offset_locked(info_a.uuid_str, &rva, &cptr));

        /* 8d: Callee stack-canary cold `BL` targeting a RETURNING helper followed by a 2nd RET -> rejected */
        uint32_t base_with_ret2[sizeof(k_retail_base) / sizeof(k_retail_base[0]) + 1];
        memcpy(base_with_ret2, k_retail_base, sizeof(k_retail_base));
        base_with_ret2[sizeof(k_retail_base) / sizeof(k_retail_base[0])] = 0xd65f03c0u; /* RET after cold BL */
        g_ctor_cal_insns    = k_retail_ctor;
        g_ctor_cal_count    = (int)(sizeof(k_retail_ctor) / sizeof(k_retail_ctor[0]));
        g_ctor_callee_insns = base_with_ret2;
        g_ctor_callee_count = (int)(sizeof(base_with_ret2) / sizeof(base_with_ret2[0]));
        g_ctor_callee_rva   = 0xB6874ULL;
        g_ctor_cold_insns   = k_other_obj_callee; /* cold BL returns another object instead of trapping! */
        g_ctor_cold_count   = (int)(sizeof(k_other_obj_callee) / sizeof(k_other_obj_callee[0]));
        g_id_test.calibrate_calls = 0;
        pthread_mutex_lock(&g_lock);
        memset(g_procs, 0, sizeof(g_procs));
        g_proc_count = 1;
        g_procs[0].pid = 6100; g_procs[0].start_time_us = 333333ULL; g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
        pthread_mutex_unlock(&g_lock);

        run_uncensor_target_with_ops(6100, 333333ULL, CNWOW_FLAVOR_RETAIL, fix_a, &ctor_ops, cdir, cfile, my_uid);
        assert(g_id_test.calibrate_calls == 1 && g_id_test.pin_calls == 0);
        assert(!lookup_offset_locked(info_a.uuid_str, &rva, &cptr));
        assert(read_file_bytes(cfile, after_tsv, sizeof(after_tsv), &after_len));
        assert(after_len == before_len && memcmp(after_tsv, before_tsv, before_len) == 0);
        assert_states("failed", "idle", "failed", "0", "8d returning cold BL -> failed & not cached");
        assert(load_offsets_at_ex(cdir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_OK);
        assert(!lookup_offset_locked(info_a.uuid_str, &rva, &cptr));

        /* 8e: Real Retail 12.1.7.71319 CVarBool + Base::Base (@0xB6874) + WoW noreturn trap (@0x4000) -> cached & reloaded */
        g_ctor_cal_insns    = k_retail_ctor;
        g_ctor_cal_count    = (int)(sizeof(k_retail_ctor) / sizeof(k_retail_ctor[0]));
        g_ctor_callee_insns = k_retail_base;
        g_ctor_callee_count = (int)(sizeof(k_retail_base) / sizeof(k_retail_base[0]));
        g_ctor_callee_rva   = 0xB6874ULL;
        g_ctor_cold_insns   = k_wow_noreturn_trap;
        g_ctor_cold_count   = (int)(sizeof(k_wow_noreturn_trap) / sizeof(k_wow_noreturn_trap[0]));
        g_id_test.calibrate_calls = 0;
        g_id_test.pin_calls = 0;
        pthread_mutex_lock(&g_lock);
        memset(g_procs, 0, sizeof(g_procs));
        g_proc_count = 1;
        g_procs[0].pid = 6100; g_procs[0].start_time_us = 333333ULL; g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
        pthread_mutex_unlock(&g_lock);

        run_uncensor_target_with_ops(6100, 333333ULL, CNWOW_FLAVOR_RETAIL, fix_a, &ctor_ops, cdir, cfile, my_uid);
        assert(g_id_test.calibrate_calls == 1 && g_id_test.pin_calls == 0);
        assert(lookup_offset_locked(info_a.uuid_str, &rva, &cptr) &&
               rva == info_a.data_rva_start + 0xC8ULL && cptr == info_a.data_rva_start + 0x10ULL);
        assert(read_file_bytes(cfile, after_tsv, sizeof(after_tsv), &after_len));
        assert(strstr(after_tsv, info_a.uuid_str) != NULL);
        assert_states("need_restart", "idle", "need_restart", "0", "8e real Retail ctor+base+trap -> cached & need_restart");

        assert(load_offsets_at_ex(cdir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_OK);
        g_id_test.calibrate_calls = 0;
        g_id_test.pin_calls = 0;
        g_id_test.last_pinned_rva = 0;
        g_id_test.live_pid = 6101;
        g_id_test.live_start_us = 444444ULL;
        pthread_mutex_lock(&g_lock);
        memset(g_procs, 0, sizeof(g_procs));
        g_proc_count = 1;
        g_procs[0].pid = 6101; g_procs[0].start_time_us = 444444ULL; g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
        pthread_mutex_unlock(&g_lock);
        run_uncensor_target_with_ops(6101, 444444ULL, CNWOW_FLAVOR_RETAIL, fix_a, &ctor_ops, cdir, cfile, my_uid);
        assert(g_id_test.calibrate_calls == 0 && g_id_test.pin_calls == 1 &&
               g_id_test.last_pinned_rva == info_a.data_rva_start + 0xC8ULL);

        /* 8f: Real Forever 1.60.1.71346 CVarBool + Base::Base (@0xB5AE4) + WoW noreturn trap -> cached & reloaded */
        char fix_c[512];
        snprintf(fix_c, sizeof(fix_c), "%s/wow_image_c_forever.macho", tmpdir);
        const uint8_t uuid_c[16] = { 0x33,0x33,0x33,0x33, 0x44,0x44, 0x55,0x55, 0x66,0x66, 0x77,0x77,0x77,0x77,0x77,0x77 };
        write_arm64_macho_fixture(fix_c, uuid_c, 0x6200000ULL, 0x200000ULL);
        cnwow_binary_info_t info_c;
        assert(cnwow_inspect_binary_ex(fix_c, true, &info_c, err, sizeof(err)) && info_c.valid && info_c.has_override_str);
        assert(!lookup_offset_locked(info_c.uuid_str, &rva, &cptr));

        g_ctor_cal_insns    = k_forever_ctor;
        g_ctor_cal_count    = (int)(sizeof(k_forever_ctor) / sizeof(k_forever_ctor[0]));
        g_ctor_callee_insns = k_forever_base;
        g_ctor_callee_count = (int)(sizeof(k_forever_base) / sizeof(k_forever_base[0]));
        g_ctor_callee_rva   = 0xB5AE4ULL;
        g_ctor_cold_insns   = k_wow_noreturn_trap;
        g_ctor_cold_count   = (int)(sizeof(k_wow_noreturn_trap) / sizeof(k_wow_noreturn_trap[0]));
        snprintf(g_id_test.running_fixture_path, sizeof(g_id_test.running_fixture_path), "%s", fix_c);
        g_id_test.live_pid = 6102;
        g_id_test.live_start_us = 555555ULL;
        g_id_test.calibrate_calls = 0;
        g_id_test.pin_calls = 0;
        pthread_mutex_lock(&g_lock);
        memset(g_procs, 0, sizeof(g_procs));
        g_proc_count = 1;
        g_procs[0].pid = 6102; g_procs[0].start_time_us = 555555ULL; g_procs[0].flavor = CNWOW_FLAVOR_FOREVER;
        pthread_mutex_unlock(&g_lock);

        run_uncensor_target_with_ops(6102, 555555ULL, CNWOW_FLAVOR_FOREVER, fix_c, &ctor_ops, cdir, cfile, my_uid);
        assert(g_id_test.calibrate_calls == 1 && g_id_test.pin_calls == 0);
        assert(lookup_offset_locked(info_c.uuid_str, &rva, &cptr) &&
               rva == info_c.data_rva_start + 0xC8ULL && cptr == info_c.data_rva_start + 0x10ULL);
        assert(read_file_bytes(cfile, after_tsv, sizeof(after_tsv), &after_len));
        assert(strstr(after_tsv, info_c.uuid_str) != NULL);
        assert_states("need_restart", "need_restart", "idle", "0", "8f real Forever ctor+base+trap -> cached & need_restart");

        assert(load_offsets_at_ex(cdir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_OK);
        g_id_test.calibrate_calls = 0;
        g_id_test.pin_calls = 0;
        g_id_test.last_pinned_rva = 0;
        g_id_test.live_pid = 6103;
        g_id_test.live_start_us = 666666ULL;
        pthread_mutex_lock(&g_lock);
        memset(g_procs, 0, sizeof(g_procs));
        g_proc_count = 1;
        g_procs[0].pid = 6103; g_procs[0].start_time_us = 666666ULL; g_procs[0].flavor = CNWOW_FLAVOR_FOREVER;
        pthread_mutex_unlock(&g_lock);
        run_uncensor_target_with_ops(6103, 666666ULL, CNWOW_FLAVOR_FOREVER, fix_c, &ctor_ops, cdir, cfile, my_uid);
        assert(g_id_test.calibrate_calls == 0 && g_id_test.pin_calls == 1 &&
               g_id_test.last_pinned_rva == info_c.data_rva_start + 0xC8ULL);

        unlink(fix_c);
        g_ctor_cal_insns = NULL;
        g_ctor_cal_count = 0;
        g_ctor_callee_insns = NULL;
        g_ctor_callee_count = 0;
        g_ctor_callee_rva = 0;
        g_ctor_cold_insns = NULL;
        g_ctor_cold_count = 0;
    }

    g_proc_count = 0;
    snprintf(cmd, sizeof(cmd), "rm -rf '%s' '%s' '%s'", cdir, fix_a, fix_b);
    assert(system(cmd) == 0);
    printf("  [OK] running Mach-O UUID identity gate (2 fixtures), initial verify fail & Retail pre-op (pid, start_time_us) reuse rejection\n");
}

/* ---- R7 P2 #1 & P3 #10: Concurrent calibration publish ordering & recovery hit dirty flush ---- */
static struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int cal_arrived;
    int write_calls;
    bool hold_first_write;
    bool first_write_entered;
    bool release_first_write;
    bool fail_write;
    int pin_calls;
    char fix_a[512];
    char fix_b[512];
    char cdir[512];
    char cfile[560];
    uid_t uid;
} g_conc_cache;

static bool conc_verify_instance(pid_t pid, uint64_t expected_start_us) {
    return (pid == 7001 && expected_start_us == 111111ULL) ||
           (pid == 7002 && expected_start_us == 222222ULL);
}

static bool conc_inspect_running(
    pid_t pid,
    uint64_t expected_start_us,
    const char *path,
    bool scan_strings,
    cnwow_binary_info_t *out,
    char *err,
    size_t errcap
) {
    (void)expected_start_us;
    (void)path;
    const char *fpath = (pid == 7001) ? g_conc_cache.fix_a : g_conc_cache.fix_b;
    return cnwow_inspect_binary_ex(fpath, scan_strings, out, err, errcap);
}

static bool conc_calibrate_running(
    pid_t pid,
    uint64_t expected_start_us,
    const cnwow_binary_info_t *bin,
    cnwow_calibration_t *out
) {
    (void)pid;
    (void)expected_start_us;
    memset(out, 0, sizeof(*out));
    /* Synchronize both threads so they race into cache commit/publish at the exact same instant */
    pthread_mutex_lock(&g_conc_cache.mu);
    g_conc_cache.cal_arrived++;
    if (g_conc_cache.cal_arrived < 2) {
        struct timespec dl;
        clock_gettime(CLOCK_REALTIME, &dl);
        dl.tv_sec += 2;
        while (g_conc_cache.cal_arrived < 2) {
            if (pthread_cond_timedwait(&g_conc_cache.cv, &g_conc_cache.mu, &dl) != 0) break;
        }
    } else {
        pthread_cond_broadcast(&g_conc_cache.cv);
    }
    pthread_mutex_unlock(&g_conc_cache.mu);

    out->found = true;
    out->uncensor_rva = bin->data_rva_start + 0x100ULL;
    out->cvar_ptr_rva = bin->data_rva_start + 0x10ULL;
    return true;
}

static bool conc_pin_target(
    pid_t pid,
    uint64_t expected_start_us,
    const cnwow_binary_info_t *bin,
    uint64_t rva,
    uint64_t cvar_ptr_rva,
    cnwow_pin_phase1_cb_t on_phase1,
    void *cb_ctx,
    cnwow_pin_report_t *rep
) {
    (void)pid; (void)expected_start_us; (void)bin; (void)rva; (void)cvar_ptr_rva;
    pthread_mutex_lock(&g_conc_cache.mu);
    g_conc_cache.pin_calls++;
    pthread_mutex_unlock(&g_conc_cache.mu);
    memset(rep, 0, sizeof(*rep));
    rep->ok = true;
    rep->cvar_val_after = 0;
    if (on_phase1) on_phase1(rep, cb_ctx);
    return true;
}

static bool conc_cache_write(
    const char *dir,
    const char *path,
    const char *content,
    size_t len,
    uid_t required_uid
) {
    pthread_mutex_lock(&g_conc_cache.mu);
    int call_no = ++g_conc_cache.write_calls;
    bool should_fail = g_conc_cache.fail_write;
    bool hold_now = (call_no == 1 && g_conc_cache.hold_first_write);
    if (hold_now) {
        g_conc_cache.first_write_entered = true;
        pthread_cond_broadcast(&g_conc_cache.cv);
        struct timespec dl;
        clock_gettime(CLOCK_REALTIME, &dl);
        dl.tv_sec += 5;
        while (!g_conc_cache.release_first_write) {
            if (pthread_cond_timedwait(&g_conc_cache.cv, &g_conc_cache.mu, &dl) != 0) break;
        }
        assert(g_conc_cache.release_first_write);
    }
    pthread_mutex_unlock(&g_conc_cache.mu);

    if (should_fail) return false;
    return atomic_write_file_in_dir(dir, path, content, len, required_uid);
}

typedef struct {
    pid_t pid;
    uint64_t start_us;
    const char *path;
    const uncensor_target_ops_t *ops;
} conc_worker_arg_t;

static void *conc_worker_thread(void *varg) {
    const conc_worker_arg_t *a = (const conc_worker_arg_t *)varg;
    run_uncensor_target_with_ops(
        a->pid, a->start_us, CNWOW_FLAVOR_RETAIL, a->path, a->ops,
        g_conc_cache.cdir, g_conc_cache.cfile, g_conc_cache.uid
    );
    return NULL;
}

static void test_concurrent_calibration_and_recovery_flush(const char *tmpdir) {
    memset(&g_conc_cache, 0, sizeof(g_conc_cache));
    pthread_mutex_init(&g_conc_cache.mu, NULL);
    pthread_cond_init(&g_conc_cache.cv, NULL);
    g_conc_cache.uid = default_cache_required_uid();

    snprintf(g_conc_cache.cdir, sizeof(g_conc_cache.cdir), "%s/conc_cache", tmpdir);
    snprintf(g_conc_cache.cfile, sizeof(g_conc_cache.cfile), "%s/offsets.tsv", g_conc_cache.cdir);
    snprintf(g_conc_cache.fix_a, sizeof(g_conc_cache.fix_a), "%s/conc_a.macho", tmpdir);
    snprintf(g_conc_cache.fix_b, sizeof(g_conc_cache.fix_b), "%s/conc_b.macho", tmpdir);

    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s' '%s' '%s'", g_conc_cache.cdir, g_conc_cache.fix_a, g_conc_cache.fix_b);
    assert(system(cmd) == 0);

    const uint8_t uuid_a[16] = { 0x10,0x11,0x12,0x13, 0x14,0x15, 0x46,0x17, 0x88,0x19, 0x1A,0x1B,0x1C,0x1D,0x1E,0x1F };
    const uint8_t uuid_b[16] = { 0x20,0x21,0x22,0x23, 0x24,0x25, 0x46,0x27, 0x88,0x29, 0x2A,0x2B,0x2C,0x2D,0x2E,0x2F };
    write_arm64_macho_fixture(g_conc_cache.fix_a, uuid_a, 0x6500000ULL, 0x10000ULL);
    write_arm64_macho_fixture(g_conc_cache.fix_b, uuid_b, 0x6600000ULL, 0x10000ULL);

    cnwow_binary_info_t info_a, info_b;
    char err[128] = {0};
    assert(cnwow_inspect_binary_ex(g_conc_cache.fix_a, true, &info_a, err, sizeof(err)) && info_a.valid);
    assert(cnwow_inspect_binary_ex(g_conc_cache.fix_b, true, &info_b, err, sizeof(err)) && info_b.valid);

    const uncensor_target_ops_t ops = {
        .verify_instance   = conc_verify_instance,
        .inspect_disk      = cnwow_inspect_binary_ex,
        .inspect_running   = conc_inspect_running,
        .calibrate_running = conc_calibrate_running,
        .pin_target        = conc_pin_target,
        .cache_read        = NULL,
        .cache_write       = conc_cache_write,
    };

    /* 1. R7 P2 #1: Two concurrent production worker threads calibrating A and B simultaneously ->
     *    hold 1st snapshot inside disk write, prove production IPC PING immediately replies STATE,
     *    then release and verify fresh disk reload retains BOTH A and B! */
    bool save_ok = false;
    assert(load_offsets_at_ex(g_conc_cache.cdir, g_conc_cache.cfile, g_conc_cache.uid, NULL, &save_ok) == CACHE_LOAD_MISSING && save_ok);

    int sv[2] = { -1, -1 };
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    assert(fcntl(sv[0], F_SETFL, O_NONBLOCK) == 0);
    assert(fcntl(sv[1], F_SETFL, O_NONBLOCK) == 0);

    pthread_mutex_lock(&g_lock);
    g_client_count = 1;
    memset(&g_clients[0], 0, sizeof(g_clients[0]));
    g_clients[0].fd = sv[0];
    g_clients[0].dead = false;
    g_proc_count = 2;
    memset(g_procs, 0, sizeof(g_procs[0]) * 2);
    g_procs[0].pid = 7001; g_procs[0].start_time_us = 111111ULL; g_procs[0].flavor = CNWOW_FLAVOR_RETAIL; g_procs[0].pin_started = true;
    g_procs[1].pid = 7002; g_procs[1].start_time_us = 222222ULL; g_procs[1].flavor = CNWOW_FLAVOR_RETAIL; g_procs[1].pin_started = true;
    pthread_mutex_unlock(&g_lock);

    pthread_mutex_lock(&g_conc_cache.mu);
    g_conc_cache.hold_first_write = true;
    g_conc_cache.first_write_entered = false;
    g_conc_cache.release_first_write = false;
    pthread_mutex_unlock(&g_conc_cache.mu);

    conc_worker_arg_t wa = { 7001, 111111ULL, g_conc_cache.fix_a, &ops };
    conc_worker_arg_t wb = { 7002, 222222ULL, g_conc_cache.fix_b, &ops };
    pthread_t t1, t2;
    assert(pthread_create(&t1, NULL, conc_worker_thread, &wa) == 0);
    assert(pthread_create(&t2, NULL, conc_worker_thread, &wb) == 0);

    /* Wait until 1st publisher pauses inside conc_cache_write */
    pthread_mutex_lock(&g_conc_cache.mu);
    {
        struct timespec dl;
        clock_gettime(CLOCK_REALTIME, &dl);
        dl.tv_sec += 5;
        while (!g_conc_cache.first_write_entered) {
            if (pthread_cond_timedwait(&g_conc_cache.cv, &g_conc_cache.mu, &dl) != 0) break;
        }
        assert(g_conc_cache.first_write_entered);
    }
    pthread_mutex_unlock(&g_conc_cache.mu);

    /* Drain any pre-existing LOG/STATE frames, then invoke production IPC PING while disk write is paused! */
    {
        char drain[2048];
        while (recv(sv[1], drain, sizeof(drain), 0) > 0) {}

        handle_client_cmd(sv[0], "PING");

        char ipc_buf[4096];
        size_t ipc_len = 0;
        bool saw_state = false;
        uint64_t t_end = helper_monotonic_ms() + 2000ULL;
        while (!saw_state && helper_monotonic_ms() < t_end && ipc_len + 1 < sizeof(ipc_buf)) {
            ssize_t r = recv(sv[1], ipc_buf + ipc_len, sizeof(ipc_buf) - 1 - ipc_len, 0);
            if (r > 0) {
                ipc_len += (size_t)r;
                ipc_buf[ipc_len] = '\0';
                const char *p = ipc_buf;
                while (p && *p) {
                    if (strncmp(p, "STATE\t", 6) == 0 && strchr(p, '\n') != NULL) {
                        assert(strstr(p, "uncensor=calibrating") != NULL);
                        saw_state = true;
                        break;
                    }
                    const char *nl = strchr(p, '\n');
                    p = nl ? (nl + 1) : NULL;
                }
            } else if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
                usleep(1000);
            } else {
                break;
            }
        }
        assert(saw_state);
    }

    /* Release paused 1st disk write so both serialized publishes complete */
    pthread_mutex_lock(&g_conc_cache.mu);
    g_conc_cache.release_first_write = true;
    g_conc_cache.hold_first_write = false;
    pthread_cond_broadcast(&g_conc_cache.cv);
    pthread_mutex_unlock(&g_conc_cache.mu);

    pthread_join(t1, NULL);
    pthread_join(t2, NULL);

    pthread_mutex_lock(&g_lock);
    g_client_count = 0;
    pthread_mutex_unlock(&g_lock);
    close(sv[0]);
    close(sv[1]);

    /* Fresh reload from disk MUST recover BOTH A and B! */
    assert(load_offsets_at_ex(g_conc_cache.cdir, g_conc_cache.cfile, g_conc_cache.uid, NULL, &save_ok) == CACHE_LOAD_OK);
    uint64_t rva = 0, cptr = 0;
    assert(lookup_offset_locked(info_a.uuid_str, &rva, &cptr) && rva == 0x6500100ULL && cptr == 0x6500010ULL);
    assert(lookup_offset_locked(info_b.uuid_str, &rva, &cptr) && rva == 0x6600100ULL && cptr == 0x6600010ULL);

    /* 2. R7 P3 #10: Startup unreadable (with A on disk) -> calibrate B in memory (disk A untouched) ->
     *    file recovers readable -> launch A (disk hit!) -> A pins AND B is durably flushed to disk! */
    assert(unlink(g_conc_cache.cfile) == 0);
    assert(load_offsets_at_ex(g_conc_cache.cdir, g_conc_cache.cfile, g_conc_cache.uid, NULL, &save_ok) == CACHE_LOAD_MISSING);
    assert(sync_and_persist_offsets_ex(g_conc_cache.cdir, g_conc_cache.cfile, g_conc_cache.uid, NULL, NULL,
                                       true, info_a.uuid_str, 0x6500100ULL, 0x6500010ULL, NULL, NULL));
    char orig_bytes[4096] = {0}, post_bytes[4096] = {0};
    size_t orig_len = 0, post_len = 0;
    assert(read_file_bytes(g_conc_cache.cfile, orig_bytes, sizeof(orig_bytes), &orig_len) && orig_len > 0);

    mode_t fault_mode = (geteuid() == 0) ? 0666 : 0000;
    assert(chmod(g_conc_cache.cfile, fault_mode) == 0);
    assert(load_offsets_at_ex(g_conc_cache.cdir, g_conc_cache.cfile, g_conc_cache.uid, NULL, &save_ok) == CACHE_LOAD_FAILED && !save_ok);

    /* Calibrate B while disk file is unreadable (single thread -> pre-bump cal_arrived=2) */
    pthread_mutex_lock(&g_conc_cache.mu);
    g_conc_cache.cal_arrived = 2;
    g_conc_cache.pin_calls = 0;
    g_conc_cache.fail_write = false;
    pthread_mutex_unlock(&g_conc_cache.mu);
    run_uncensor_target_with_ops(7002, 222222ULL, CNWOW_FLAVOR_RETAIL, g_conc_cache.fix_b, &ops,
                                 g_conc_cache.cdir, g_conc_cache.cfile, g_conc_cache.uid);
    /* Disk file MUST still match original byte-for-byte while unreadable */
    assert(chmod(g_conc_cache.cfile, 0644) == 0);
    assert(read_file_bytes(g_conc_cache.cfile, post_bytes, sizeof(post_bytes), &post_len));
    assert(post_len == orig_len && memcmp(post_bytes, orig_bytes, orig_len) == 0);

    /* Subcase 10a: Disk recovers readable, but write fails transiently -> g_cache_dirty stays true! */
    pthread_mutex_lock(&g_conc_cache.mu);
    g_conc_cache.fail_write = true;
    pthread_mutex_unlock(&g_conc_cache.mu);
    run_uncensor_target_with_ops(7001, 111111ULL, CNWOW_FLAVOR_RETAIL, g_conc_cache.fix_a, &ops,
                                 g_conc_cache.cdir, g_conc_cache.cfile, g_conc_cache.uid);
    assert(g_conc_cache.pin_calls == 1 && !g_cache_load_degraded && g_cache_dirty);

    /* Subcase 10b: Disk write recovers -> next hit on A flushes deferred B to disk without re-calibrating! */
    pthread_mutex_lock(&g_conc_cache.mu);
    g_conc_cache.fail_write = false;
    pthread_mutex_unlock(&g_conc_cache.mu);
    run_uncensor_target_with_ops(7001, 111111ULL, CNWOW_FLAVOR_RETAIL, g_conc_cache.fix_a, &ops,
                                 g_conc_cache.cdir, g_conc_cache.cfile, g_conc_cache.uid);
    assert(g_conc_cache.pin_calls == 2 && !g_cache_dirty);
    assert(load_offsets_at_ex(g_conc_cache.cdir, g_conc_cache.cfile, g_conc_cache.uid, NULL, &save_ok) == CACHE_LOAD_OK);
    assert(lookup_offset_locked(info_a.uuid_str, &rva, &cptr) && rva == 0x6500100ULL);
    assert(lookup_offset_locked(info_b.uuid_str, &rva, &cptr) && rva == 0x6600100ULL);

    /* Subcase 10c: Direct recovery on first hit when both read & write are healthy -> immediately persists B! */
    assert(unlink(g_conc_cache.cfile) == 0);
    assert(load_offsets_at_ex(g_conc_cache.cdir, g_conc_cache.cfile, g_conc_cache.uid, NULL, &save_ok) == CACHE_LOAD_MISSING);
    assert(sync_and_persist_offsets_ex(g_conc_cache.cdir, g_conc_cache.cfile, g_conc_cache.uid, NULL, NULL,
                                       true, info_a.uuid_str, 0x6500100ULL, 0x6500010ULL, NULL, NULL));
    assert(chmod(g_conc_cache.cfile, fault_mode) == 0);
    assert(load_offsets_at_ex(g_conc_cache.cdir, g_conc_cache.cfile, g_conc_cache.uid, NULL, &save_ok) == CACHE_LOAD_FAILED);
    run_uncensor_target_with_ops(7002, 222222ULL, CNWOW_FLAVOR_RETAIL, g_conc_cache.fix_b, &ops,
                                 g_conc_cache.cdir, g_conc_cache.cfile, g_conc_cache.uid);
    assert(chmod(g_conc_cache.cfile, 0644) == 0);
    run_uncensor_target_with_ops(7001, 111111ULL, CNWOW_FLAVOR_RETAIL, g_conc_cache.fix_a, &ops,
                                 g_conc_cache.cdir, g_conc_cache.cfile, g_conc_cache.uid);
    assert(!g_cache_load_degraded && !g_cache_dirty);
    assert(load_offsets_at_ex(g_conc_cache.cdir, g_conc_cache.cfile, g_conc_cache.uid, NULL, &save_ok) == CACHE_LOAD_OK);
    assert(lookup_offset_locked(info_a.uuid_str, &rva, &cptr) && rva == 0x6500100ULL);
    assert(lookup_offset_locked(info_b.uuid_str, &rva, &cptr) && rva == 0x6600100ULL);

    g_proc_count = 0;
    pthread_mutex_destroy(&g_conc_cache.mu);
    pthread_cond_destroy(&g_conc_cache.cv);
    snprintf(cmd, sizeof(cmd), "rm -rf '%s' '%s' '%s'", g_conc_cache.cdir, g_conc_cache.fix_a, g_conc_cache.fix_b);
    assert(system(cmd) == 0);
    printf("  [OK] concurrent calibration serialized publish (IPC unblocked) & degraded-recovery hit dirty flush\n");
}

static struct {
    int scan_rc;
    int proc_count;
    cnwow_proc_t procs[MAX_PROCS];
    bool bnet_running;
    int spawn_count;
    pid_t last_spawn_pid;
    uint64_t last_spawn_start_us;
} g_watch_mock;

static int mock_watch_scan_processes(cnwow_proc_t *out, int max_count, bool *out_bnet_running) {
    if (out_bnet_running) *out_bnet_running = g_watch_mock.bnet_running;
    if (g_watch_mock.scan_rc < 0) return g_watch_mock.scan_rc;
    int n = g_watch_mock.proc_count;
    if (n > max_count) n = max_count;
    for (int i = 0; i < n; i++) out[i] = g_watch_mock.procs[i];
    return n;
}

static cnwow_region_t mock_watch_classify_cn(const char *exec_path, char *out_portal, size_t cap) {
    (void)exec_path;
    if (out_portal && cap > 0) snprintf(out_portal, cap, "%s", "CN");
    return REGION_CN;
}

static bool mock_watch_spawn_worker(pid_t pid, uint64_t start_time_us, cnwow_flavor_t flavor, const char *path) {
    (void)flavor;
    (void)path;
    g_watch_mock.spawn_count++;
    g_watch_mock.last_spawn_pid = pid;
    g_watch_mock.last_spawn_start_us = start_time_us;
    return true;
}

static void test_watcher_boot_snapshot_retry(void) {
    const watch_ops_t mock_watch_ops = {
        .scan_processes     = mock_watch_scan_processes,
        .classify_region_fn = mock_watch_classify_cn,
        .spawn_worker       = mock_watch_spawn_worker,
    };

    cnwow_proc_t existing_retail;
    memset(&existing_retail, 0, sizeof(existing_retail));
    existing_retail.pid = 4242;
    existing_retail.start_time_us = 1000000ULL;
    existing_retail.flavor = CNWOW_FLAVOR_RETAIL;
    snprintf(existing_retail.path, sizeof(existing_retail.path), "%s",
             "/Applications/World of Warcraft/_retail_/World of Warcraft.app/Contents/MacOS/World of Warcraft");

    cnwow_proc_t new_forever;
    memset(&new_forever, 0, sizeof(new_forever));
    new_forever.pid = 5005;
    new_forever.start_time_us = 2000000ULL;
    new_forever.flavor = CNWOW_FLAVOR_FOREVER;
    snprintf(new_forever.path, sizeof(new_forever.path), "%s",
             "/Applications/World of Warcraft/_forever_/World of Warcraft.app/Contents/MacOS/World of Warcraft");

    /* Path A: Initial snapshot succeeds immediately -> pre-existing game marked need_restart, 0 worker dispatches */
    {
        memset(&g_watch_mock, 0, sizeof(g_watch_mock));
        g_watch_mock.scan_rc = 0;
        g_watch_mock.proc_count = 1;
        g_watch_mock.procs[0] = existing_retail;

        pthread_mutex_lock(&g_lock);
        g_proc_count = 0;
        g_uncensor_enabled = true;
        pthread_mutex_unlock(&g_lock);

        watch_ctx_t wctx;
        memset(&wctx, 0, sizeof(wctx));
        uint32_t sleep_ms = 0;
        uint64_t seq = 0;
        watch_step(&wctx, &mock_watch_ops, &sleep_ms, &seq);
        assert(wctx.baseline_established);
        assert(g_watch_mock.spawn_count == 0);

        char sline[512];
        pthread_mutex_lock(&g_lock);
        assert(g_proc_count == 1 && g_procs[0].pid == 4242 && g_procs[0].need_restart);
        build_state_line_locked(sline, sizeof(sline));
        assert(strstr(sline, "uncensor=need_restart") != NULL);
        pthread_mutex_unlock(&g_lock);
    }

    /* Path B (R6 P2 #4): Initial snapshots fail (-1), then return same pre-existing game -> MUST still mark need_restart & 0 dispatches! */
    {
        memset(&g_watch_mock, 0, sizeof(g_watch_mock));
        g_watch_mock.scan_rc = -1;
        g_watch_mock.proc_count = 1;
        g_watch_mock.procs[0] = existing_retail;

        pthread_mutex_lock(&g_lock);
        g_proc_count = 0;
        g_uncensor_enabled = true;
        pthread_mutex_unlock(&g_lock);

        watch_ctx_t wctx;
        memset(&wctx, 0, sizeof(wctx));
        uint32_t sleep_ms = 0;
        uint64_t seq = 0;

        /* Tick 1 & Tick 2: transient snapshot failures */
        watch_step(&wctx, &mock_watch_ops, &sleep_ms, &seq);
        assert(!wctx.baseline_established && sleep_ms == 100u && g_watch_mock.spawn_count == 0);
        watch_step(&wctx, &mock_watch_ops, &sleep_ms, &seq);
        assert(!wctx.baseline_established && sleep_ms == 100u && g_watch_mock.spawn_count == 0);

        /* Tick 3: first valid snapshot sees the pre-existing game -> establishes baseline WITHOUT dispatching worker! */
        g_watch_mock.scan_rc = 0;
        watch_step(&wctx, &mock_watch_ops, &sleep_ms, &seq);
        assert(wctx.baseline_established);
        assert(g_watch_mock.spawn_count == 0);

        char sline[512];
        pthread_mutex_lock(&g_lock);
        assert(g_proc_count == 1 && g_procs[0].pid == 4242 && g_procs[0].need_restart);
        build_state_line_locked(sline, sizeof(sline));
        assert(strstr(sline, "uncensor=need_restart") != NULL);
        pthread_mutex_unlock(&g_lock);

        /* Tick 4: steady tick with same pre-existing game -> still 0 dispatches */
        watch_step(&wctx, &mock_watch_ops, &sleep_ms, &seq);
        assert(g_watch_mock.spawn_count == 0);

        /* Tick 5: genuinely new game launches after baseline -> dispatched once, while pre-existing game keeps need_restart */
        g_watch_mock.proc_count = 2;
        g_watch_mock.procs[0] = existing_retail;
        g_watch_mock.procs[1] = new_forever;
        watch_step(&wctx, &mock_watch_ops, &sleep_ms, &seq);
        assert(g_watch_mock.spawn_count == 1);
        assert(g_watch_mock.last_spawn_pid == 5005 && g_watch_mock.last_spawn_start_us == 2000000ULL);

        pthread_mutex_lock(&g_lock);
        assert(g_proc_count == 2);
        assert(g_procs[0].pid == 4242 && g_procs[0].need_restart);
        assert(g_procs[1].pid == 5005 && !g_procs[1].need_restart && g_procs[1].pin_started);
        g_proc_count = 0;
        pthread_mutex_unlock(&g_lock);
    }

    printf("  [OK] watcher boot snapshot retry: deferred baseline on initial scan failure (0 false worker dispatches)\n");
}

static struct {
    int entry_count;
    cnwow_proc_entry_t entries[4];
    pid_t fail_pid;
    bool force_scan_fail;
    int spawn_count;
    pid_t last_spawn_pid;
    uint64_t last_spawn_start_us;
} g_pidpath_test;

static int mock_pidpath_lookup(pid_t pid, void *buf, uint32_t bufsize) {
    if (g_pidpath_test.fail_pid != 0 && pid == g_pidpath_test.fail_pid) {
        return 0; /* simulate transient proc_pidpath failure while sysctl still sees the process */
    }
    const char *p = NULL;
    if (pid == 4242) {
        p = "/Applications/World of Warcraft/_retail_/World of Warcraft.app/Contents/MacOS/World of Warcraft";
    } else if (pid == 5005) {
        p = "/Applications/World of Warcraft/_forever_/World of Warcraft.app/Contents/MacOS/World of Warcraft";
    } else if (pid == 7007) {
        p = "/Applications/Battle.net.app/Contents/MacOS/Battle.net";
    }
    if (!p || bufsize == 0) return 0;
    int n = snprintf((char *)buf, bufsize, "%s", p);
    return (n > 0 && (uint32_t)n < bufsize) ? n : 0;
}

static int mock_prod_candidate_scan(cnwow_proc_t *out, int max_count, bool *out_bnet_running) {
    if (g_pidpath_test.force_scan_fail) return -1;
    return cnwow_collect_wow_candidates(
        g_pidpath_test.entries,
        g_pidpath_test.entry_count,
        mock_pidpath_lookup,
        out,
        max_count,
        out_bnet_running,
        false,
        0,
        true
    );
}

static bool mock_pidpath_spawn(pid_t pid, uint64_t start_time_us, cnwow_flavor_t flavor, const char *path) {
    (void)flavor;
    (void)path;
    g_pidpath_test.spawn_count++;
    g_pidpath_test.last_spawn_pid = pid;
    g_pidpath_test.last_spawn_start_us = start_time_us;
    return true;
}

static void test_watcher_transient_pidpath_and_lifecycle(void) {
    const watch_ops_t ops = {
        .scan_processes     = mock_prod_candidate_scan,
        .classify_region_fn = mock_watch_classify_cn,
        .spawn_worker       = mock_pidpath_spawn,
    };

    /* 1. Steady-state single-PID proc_pidpath failure MUST NOT prune & re-dispatch pre-existing need_restart game */
    {
        memset(&g_pidpath_test, 0, sizeof(g_pidpath_test));
        g_pidpath_test.entry_count = 2;
        g_pidpath_test.entries[0] = (cnwow_proc_entry_t){ .pid = 4242, .uid = 501, .start_time_us = 1000000ULL, .comm = "World of Warcra" };
        g_pidpath_test.entries[1] = (cnwow_proc_entry_t){ .pid = 7007, .uid = 501, .start_time_us = 900000ULL,  .comm = "Battle.net" };

        pthread_mutex_lock(&g_lock);
        g_proc_count = 0;
        g_uncensor_enabled = true;
        pthread_mutex_unlock(&g_lock);

        watch_ctx_t wctx;
        memset(&wctx, 0, sizeof(wctx));
        uint32_t sleep_ms = 0;
        uint64_t seq = 0;

        /* Boot tick: pre-existing CN Retail marked need_restart, 0 worker dispatches */
        watch_step(&wctx, &ops, &sleep_ms, &seq);
        assert(wctx.baseline_established && g_pidpath_test.spawn_count == 0);
        assert_states("need_restart", "idle", "need_restart", "0", "pidpath boot existing retail");

        /* Tick 2: sysctl succeeds, ONLY proc_pidpath(4242) transiently fails -> MUST stay tracked (need_restart), NOT pruned */
        g_pidpath_test.fail_pid = 4242;
        watch_step(&wctx, &ops, &sleep_ms, &seq);
        assert(g_pidpath_test.spawn_count == 0);
        pthread_mutex_lock(&g_lock);
        assert(g_proc_count == 1 && g_procs[0].pid == 4242 && g_procs[0].need_restart);
        pthread_mutex_unlock(&g_lock);
        assert_states("need_restart", "idle", "need_restart", "0", "pidpath transient fail keeps need_restart");

        /* Tick 3: proc_pidpath(4242) recovers -> STILL 0 worker dispatches! */
        g_pidpath_test.fail_pid = 0;
        watch_step(&wctx, &ops, &sleep_ms, &seq);
        assert(g_pidpath_test.spawn_count == 0);
        assert_states("need_restart", "idle", "need_restart", "0", "pidpath recovery never re-dispatches old game");

        /* Tick 4: whole-snapshot failure in steady state preserves tracked games */
        g_pidpath_test.force_scan_fail = true;
        watch_step(&wctx, &ops, &sleep_ms, &seq);
        assert(g_pidpath_test.spawn_count == 0);
        pthread_mutex_lock(&g_lock);
        assert(g_proc_count == 1 && g_procs[0].pid == 4242 && g_procs[0].need_restart);
        pthread_mutex_unlock(&g_lock);
        g_pidpath_test.force_scan_fail = false;

        /* Tick 5: brand-new Forever (5005) appears with transient proc_pidpath failure -> deferred, 0 dispatches */
        g_pidpath_test.entry_count = 3;
        g_pidpath_test.entries[2] = (cnwow_proc_entry_t){ .pid = 5005, .uid = 501, .start_time_us = 2000000ULL, .comm = "World of Warcra" };
        g_pidpath_test.fail_pid = 5005;
        watch_step(&wctx, &ops, &sleep_ms, &seq);
        assert(g_pidpath_test.spawn_count == 0);

        /* Tick 6: proc_pidpath(5005) succeeds -> dispatched ONCE */
        g_pidpath_test.fail_pid = 0;
        watch_step(&wctx, &ops, &sleep_ms, &seq);
        assert(g_pidpath_test.spawn_count == 1 && g_pidpath_test.last_spawn_pid == 5005 && g_pidpath_test.last_spawn_start_us == 2000000ULL);

        /* Tick 7: steady-state proc_pidpath(5005) failure + recovery -> STILL dispatched only once */
        g_pidpath_test.fail_pid = 5005;
        watch_step(&wctx, &ops, &sleep_ms, &seq);
        g_pidpath_test.fail_pid = 0;
        watch_step(&wctx, &ops, &sleep_ms, &seq);
        assert(g_pidpath_test.spawn_count == 1);

        /* Tick 8: genuine exit of 4242 -> pruned cleanly; 5005 stays tracked */
        g_pidpath_test.entries[0] = g_pidpath_test.entries[1];
        g_pidpath_test.entries[1] = g_pidpath_test.entries[2];
        g_pidpath_test.entry_count = 2;
        watch_step(&wctx, &ops, &sleep_ms, &seq);
        pthread_mutex_lock(&g_lock);
        assert(g_proc_count == 1 && g_procs[0].pid == 5005);
        pthread_mutex_unlock(&g_lock);

        /* Tick 9: genuine new instance reusing PID 5005 with new start_time_us -> dispatched once more */
        g_pidpath_test.entries[1].start_time_us = 3000000ULL;
        watch_step(&wctx, &ops, &sleep_ms, &seq);
        assert(g_pidpath_test.spawn_count == 2 && g_pidpath_test.last_spawn_pid == 5005 && g_pidpath_test.last_spawn_start_us == 3000000ULL);
    }

    /* 2. Boot-time single-PID proc_pidpath failure -> placeholder upgraded in-place to need_restart with 0 dispatches */
    {
        memset(&g_pidpath_test, 0, sizeof(g_pidpath_test));
        g_pidpath_test.entry_count = 1;
        g_pidpath_test.entries[0] = (cnwow_proc_entry_t){ .pid = 4242, .uid = 501, .start_time_us = 1000000ULL, .comm = "World of Warcra" };
        g_pidpath_test.fail_pid = 4242;

        pthread_mutex_lock(&g_lock);
        g_proc_count = 0;
        g_uncensor_enabled = true;
        pthread_mutex_unlock(&g_lock);

        watch_ctx_t wctx;
        memset(&wctx, 0, sizeof(wctx));
        uint32_t sleep_ms = 0;
        uint64_t seq = 0;

        watch_step(&wctx, &ops, &sleep_ms, &seq);
        assert(wctx.baseline_established && g_pidpath_test.spawn_count == 0);
        pthread_mutex_lock(&g_lock);
        assert(g_proc_count == 1 && g_procs[0].pid == 4242 && g_procs[0].path_unknown_boot);
        pthread_mutex_unlock(&g_lock);

        /* Path recovers on next tick -> upgraded in-place to pre-existing need_restart with ZERO worker dispatches */
        g_pidpath_test.fail_pid = 0;
        watch_step(&wctx, &ops, &sleep_ms, &seq);
        assert(g_pidpath_test.spawn_count == 0);
        pthread_mutex_lock(&g_lock);
        assert(g_proc_count == 1 && g_procs[0].pid == 4242 && !g_procs[0].path_unknown_boot && g_procs[0].need_restart);
        g_proc_count = 0;
        pthread_mutex_unlock(&g_lock);
    }

    printf("  [OK] watcher single-PID proc_pidpath transient failure (boot & steady-state), exit & PID reuse lifecycle\n");
}

/* ---- Cross-layer calibration completeness, retry short-circuit & cache preservation ---- */
static uint32_t h_enc_adrp(int rd, uint64_t pc_rva, uint64_t target_rva) {
    int64_t delta_pages = ((int64_t)(target_rva & ~0xFFFULL) - (int64_t)(pc_rva & ~0xFFFULL)) >> 12;
    uint32_t imm = (uint32_t)delta_pages & 0x1fffffu;
    return 0x90000000u | ((imm & 0x3u) << 29) | (((imm >> 2) & 0x7ffffu) << 5) | ((uint32_t)rd & 0x1fu);
}

static uint32_t h_enc_add_imm(int rd, int rn, uint32_t imm12) {
    return 0x91000000u | ((imm12 & 0xfffu) << 10) | (((uint32_t)rn & 0x1fu) << 5) | ((uint32_t)rd & 0x1fu);
}

static uint32_t h_enc_bl(uint64_t pc_rva, uint64_t target_rva) {
    int64_t rel_insns = ((int64_t)target_rva - (int64_t)pc_rva) >> 2;
    return 0x94000000u | ((uint32_t)rel_insns & 0x03ffffffu);
}

static struct {
    pid_t live_pid;
    uint64_t live_start_us;
    char fix_path[512];
    uint64_t base;
    uint64_t text_rva;
    uint64_t text_size;
    uint64_t str_rva;
    uint64_t data_lo;
    uint64_t data_size;
    uint8_t text_mem[0x4000];
    uint8_t data_mem[0x10000];
    uint64_t fail_addr_lo;
    uint64_t fail_addr_hi;
    size_t fail_max_len;
    int fail_until_attempt; /* 0 = always fail matching reads; >0 = fail only while cur_attempt < fail_until_attempt */
    int cur_attempt;
    int last_attempts;
    bool last_cur_default_readable;
    int pin_calls;
} g_e2e_cal;

static void e2e_put_insn(uint64_t rva, uint32_t insn) {
    assert(rva >= g_e2e_cal.text_rva && rva + 4 <= g_e2e_cal.text_rva + g_e2e_cal.text_size);
    put_u32_le(g_e2e_cal.text_mem + (rva - g_e2e_cal.text_rva), insn);
}

static void e2e_emit_site(uint64_t site_rva, uint64_t guard_rva, uint32_t obj_delta, uint64_t ctor_rva) {
    e2e_put_insn(site_rva + 0,  h_enc_adrp(8, site_rva + 0, guard_rva));
    e2e_put_insn(site_rva + 4,  h_enc_add_imm(8, 8, (uint32_t)(guard_rva & 0xFFFULL)));
    e2e_put_insn(site_rva + 8,  h_enc_add_imm(0, 8, obj_delta));
    e2e_put_insn(site_rva + 12, h_enc_adrp(1, site_rva + 12, g_e2e_cal.str_rva));
    e2e_put_insn(site_rva + 16, h_enc_add_imm(1, 1, (uint32_t)(g_e2e_cal.str_rva & 0xFFFULL)));
    e2e_put_insn(site_rva + 20, h_enc_bl(site_rva + 20, ctor_rva));
}

static void e2e_emit_simple_ctor(uint64_t ctor_rva) {
    e2e_put_insn(ctor_rva + 0, 0x39032002u); /* STRB W2, [X0, #0xC8] */
    e2e_put_insn(ctor_rva + 4, 0xd65f03c0u); /* RET */
}

static bool e2e_vm_read(void *ctx, uint64_t addr, void *buf, size_t len) {
    (void)ctx;
    if (!buf || len == 0 || UINT64_MAX - addr < len) return false;
    uint64_t end = addr + len;
    bool fault_active = (g_e2e_cal.fail_until_attempt == 0) ||
                        (g_e2e_cal.cur_attempt < g_e2e_cal.fail_until_attempt);
    if (fault_active && g_e2e_cal.fail_addr_hi > g_e2e_cal.fail_addr_lo &&
        addr < g_e2e_cal.fail_addr_hi && end > g_e2e_cal.fail_addr_lo &&
        (g_e2e_cal.fail_max_len == 0 || len <= g_e2e_cal.fail_max_len)) {
        return false;
    }
    uint64_t t_lo = g_e2e_cal.base + g_e2e_cal.text_rva;
    uint64_t t_hi = t_lo + g_e2e_cal.text_size;
    if (addr >= t_lo && end <= t_hi) {
        memcpy(buf, g_e2e_cal.text_mem + (addr - t_lo), len);
        return true;
    }
    uint64_t d_lo = g_e2e_cal.base + g_e2e_cal.data_lo;
    uint64_t d_hi = d_lo + g_e2e_cal.data_size;
    if (addr >= d_lo && end <= d_hi) {
        memcpy(buf, g_e2e_cal.data_mem + (addr - d_lo), len);
        return true;
    }
    return false;
}

static bool e2e_verify_instance(pid_t pid, uint64_t expected_start_us) {
    return pid == g_e2e_cal.live_pid && expected_start_us == g_e2e_cal.live_start_us;
}

static bool e2e_inspect_disk(const char *path, bool scan_strings, cnwow_binary_info_t *out, char *err, size_t errcap) {
    if (!cnwow_inspect_binary_ex(path, scan_strings, out, err, errcap)) return false;
    out->text_sect_rva = g_e2e_cal.text_rva;
    out->text_sect_size = g_e2e_cal.text_size;
    out->override_str_rva = g_e2e_cal.str_rva;
    out->has_override_str = true;
    return true;
}

static bool e2e_inspect_running(
    pid_t pid, uint64_t expected_start_us, const char *path, bool scan_strings,
    cnwow_binary_info_t *out, char *err, size_t errcap
) {
    (void)pid; (void)expected_start_us; (void)path;
    return e2e_inspect_disk(g_e2e_cal.fix_path, scan_strings, out, err, errcap);
}

static cal_step_result_t e2e_cal_attempt(void *vctx, cnwow_calibration_t *out) {
    const cnwow_binary_info_t *bin = (const cnwow_binary_info_t *)vctx;
    g_e2e_cal.cur_attempt++;
    if (cnwow_calibrate_scan_with_reader(e2e_vm_read, NULL, g_e2e_cal.base, bin, out)) {
        return CAL_STEP_OK;
    }
    return out->terminal_error ? CAL_STEP_TERMINAL : CAL_STEP_RETRY;
}

static bool e2e_calibrate_running(
    pid_t pid, uint64_t expected_start_us, const cnwow_binary_info_t *bin, cnwow_calibration_t *out
) {
    (void)pid; (void)expected_start_us;
    g_e2e_cal.cur_attempt = 0;
    g_e2e_cal.last_attempts = 0;
    bool ok = run_calibrate_retry_loop(e2e_cal_attempt, (void *)bin, 5, 0, out, &g_e2e_cal.last_attempts);
    g_e2e_cal.last_cur_default_readable = out->cur_default_readable;
    return ok;
}

static bool e2e_pin_target(
    pid_t pid, uint64_t expected_start_us, const cnwow_binary_info_t *bin,
    uint64_t rva, uint64_t cvar_ptr_rva,
    cnwow_pin_phase1_cb_t on_phase1, void *cb_ctx, cnwow_pin_report_t *rep
) {
    (void)pid; (void)expected_start_us; (void)bin; (void)rva; (void)cvar_ptr_rva;
    g_e2e_cal.pin_calls++;
    memset(rep, 0, sizeof(*rep));
    rep->ok = true;
    if (on_phase1) on_phase1(rep, cb_ctx);
    return true;
}

static void test_calibration_e2e_retry_and_cache(const char *tmpdir) {
    char cdir[512], cfile[560], fix1[512], fix2[512], cmd[1024];
    snprintf(cdir, sizeof(cdir), "%s/e2e_cal_cache", tmpdir);
    snprintf(cfile, sizeof(cfile), "%s/offsets.tsv", cdir);
    snprintf(fix1, sizeof(fix1), "%s/e2e_cal_1.macho", tmpdir);
    snprintf(fix2, sizeof(fix2), "%s/e2e_cal_2.macho", tmpdir);
    snprintf(cmd, sizeof(cmd), "rm -rf '%s' '%s' '%s'", cdir, fix1, fix2);
    assert(system(cmd) == 0);

    uid_t my_uid = default_cache_required_uid();
    const uint8_t uuid1[16] = { 0xA1,0xA2,0xA3,0xA4, 0xB1,0xB2, 0x4C,0xC2, 0x8D,0xD2, 0xE1,0xE2,0xE3,0xE4,0xE5,0xE6 };
    const uint8_t uuid2[16] = { 0xB1,0xB2,0xB3,0xB4, 0xC1,0xC2, 0x4D,0xD2, 0x8E,0xE2, 0xF1,0xF2,0xF3,0xF4,0xF5,0xF6 };
    write_arm64_macho_fixture(fix1, uuid1, 0x90000ULL, 0x10000ULL);
    write_arm64_macho_fixture(fix2, uuid2, 0x90000ULL, 0x10000ULL);

    memset(&g_e2e_cal, 0, sizeof(g_e2e_cal));
    g_e2e_cal.base = 0x100000000ULL;
    g_e2e_cal.text_rva = 0x4000ULL;
    g_e2e_cal.text_size = 0x4000ULL;
    g_e2e_cal.str_rva = 0x80123ULL;
    g_e2e_cal.data_lo = 0x90000ULL;
    g_e2e_cal.data_size = 0x10000ULL;

    cnwow_binary_info_t info1, info2;
    char err[128] = {0};
    assert(e2e_inspect_disk(fix1, true, &info1, err, sizeof(err)) && info1.valid);
    assert(e2e_inspect_disk(fix2, true, &info2, err, sizeof(err)) && info2.valid);

    /* Seed pre-existing cache entry and capture exact disk bytes */
    const char *pre_uuid = "AAAAAAAA-BBBB-4CCC-8DDD-EEEEEEEEEEEE";
    bool save_ok = false;
    assert(load_offsets_at_ex(cdir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_MISSING && save_ok);
    assert(sync_and_persist_offsets_ex(cdir, cfile, my_uid, NULL, NULL,
                                       true, pre_uuid, 0x6123456ULL, 0x6123400ULL, NULL, NULL));

    char before_tsv[4096], after_tsv[4096];
    size_t before_len = 0, after_len = 0;
    assert(read_file_bytes(cfile, before_tsv, sizeof(before_tsv), &before_len));
    assert(strstr(before_tsv, pre_uuid) != NULL);

    const uncensor_target_ops_t ops = {
        .verify_instance   = e2e_verify_instance,
        .inspect_disk      = e2e_inspect_disk,
        .inspect_running   = e2e_inspect_running,
        .calibrate_running = e2e_calibrate_running,
        .pin_target        = e2e_pin_target,
        .cache_read        = NULL,
        .cache_write       = NULL,
    };

    const uint64_t SITE0 = 0x4100ULL;
    const uint64_t SITE1 = 0x4300ULL;
    const uint64_t CTOR0 = 0x4600ULL;
    const uint64_t GUARD_A = 0x90100ULL; /* obj=0x90120, uncensor=0x901E8, cvar=0x90130 */
    const uint64_t GUARD_B = 0x90400ULL;
    uint64_t rva = 0, cptr = 0;

    snprintf(g_e2e_cal.fix_path, sizeof(g_e2e_cal.fix_path), "%s", fix1);
    g_e2e_cal.live_pid = 8100;
    g_e2e_cal.live_start_us = 101010ULL;

    /* 9a: Persistent incomplete read -> retries all 5 attempts, fails, preserves pre-existing disk cache */
    memset(g_e2e_cal.text_mem, 0, sizeof(g_e2e_cal.text_mem));
    e2e_emit_simple_ctor(CTOR0);
    e2e_emit_site(SITE0, GUARD_A, 0x20u, CTOR0);
    e2e_emit_site(SITE1, GUARD_A, 0x20u, CTOR0);
    g_e2e_cal.fail_addr_lo = g_e2e_cal.base + SITE1 + 12ULL;
    g_e2e_cal.fail_addr_hi = g_e2e_cal.base + SITE1 + 16ULL;
    g_e2e_cal.fail_max_len = 0x400u;
    g_e2e_cal.fail_until_attempt = 0; /* fail on every attempt */
    pthread_mutex_lock(&g_lock);
    memset(g_procs, 0, sizeof(g_procs));
    g_proc_count = 1;
    g_procs[0].pid = 8100; g_procs[0].start_time_us = 101010ULL; g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
    pthread_mutex_unlock(&g_lock);

    run_uncensor_target_with_ops(8100, 101010ULL, CNWOW_FLAVOR_RETAIL, fix1, &ops, cdir, cfile, my_uid);
    assert(g_e2e_cal.last_attempts == 5);
    assert(g_e2e_cal.pin_calls == 0);
    assert(!lookup_offset_locked(info1.uuid_str, &rva, &cptr));
    assert(lookup_offset_locked(pre_uuid, &rva, &cptr) && rva == 0x6123456ULL);
    assert(read_file_bytes(cfile, after_tsv, sizeof(after_tsv), &after_len));
    assert(after_len == before_len && memcmp(after_tsv, before_tsv, before_len) == 0);
    assert_states("failed", "idle", "failed", "0", "9a persistent incomplete retries all 5 & preserves cache");

    /* 9b: Deterministic conflict -> short-circuits on attempt 1 (NOT 5), preserves pre-existing disk cache */
    memset(g_e2e_cal.text_mem, 0, sizeof(g_e2e_cal.text_mem));
    e2e_emit_simple_ctor(CTOR0);
    e2e_emit_site(SITE0, GUARD_A, 0x20u, CTOR0);
    e2e_emit_site(SITE1, GUARD_B, 0x20u, CTOR0);
    g_e2e_cal.fail_addr_lo = g_e2e_cal.fail_addr_hi = 0;
    g_e2e_cal.fail_max_len = 0;
    pthread_mutex_lock(&g_lock);
    memset(g_procs, 0, sizeof(g_procs));
    g_proc_count = 1;
    g_procs[0].pid = 8100; g_procs[0].start_time_us = 101010ULL; g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
    pthread_mutex_unlock(&g_lock);

    run_uncensor_target_with_ops(8100, 101010ULL, CNWOW_FLAVOR_RETAIL, fix1, &ops, cdir, cfile, my_uid);
    assert(g_e2e_cal.last_attempts == 1);
    assert(!lookup_offset_locked(info1.uuid_str, &rva, &cptr));
    assert(read_file_bytes(cfile, after_tsv, sizeof(after_tsv), &after_len));
    assert(after_len == before_len && memcmp(after_tsv, before_tsv, before_len) == 0);
    assert_states("failed", "idle", "failed", "0", "9b deterministic conflict stops at attempt 1 & preserves cache");

    /* 9c: Deterministic 257-ref truncation -> short-circuits on attempt 1, preserves pre-existing disk cache */
    memset(g_e2e_cal.text_mem, 0, sizeof(g_e2e_cal.text_mem));
    e2e_emit_simple_ctor(CTOR0);
    e2e_emit_site(SITE0, GUARD_A, 0x20u, CTOR0);
    for (int d = 0; d < 256; d++) {
        uint64_t drva = 0x5000ULL + (uint64_t)d * 12ULL;
        e2e_put_insn(drva + 0, h_enc_adrp(1, drva + 0, g_e2e_cal.str_rva));
        e2e_put_insn(drva + 4, h_enc_add_imm(1, 1, (uint32_t)(g_e2e_cal.str_rva & 0xFFFULL)));
    }
    pthread_mutex_lock(&g_lock);
    memset(g_procs, 0, sizeof(g_procs));
    g_proc_count = 1;
    g_procs[0].pid = 8100; g_procs[0].start_time_us = 101010ULL; g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
    pthread_mutex_unlock(&g_lock);

    run_uncensor_target_with_ops(8100, 101010ULL, CNWOW_FLAVOR_RETAIL, fix1, &ops, cdir, cfile, my_uid);
    assert(g_e2e_cal.last_attempts == 1);
    assert(!lookup_offset_locked(info1.uuid_str, &rva, &cptr));
    assert(read_file_bytes(cfile, after_tsv, sizeof(after_tsv), &after_len));
    assert(after_len == before_len && memcmp(after_tsv, before_tsv, before_len) == 0);
    assert_states("failed", "idle", "failed", "0", "9c deterministic 257-ref overflow stops at attempt 1");

    /* 9d: Transient incomplete recovering on attempt 3 -> retries & succeeds on attempt 3, saves & preserves pre-existing */
    memset(g_e2e_cal.text_mem, 0, sizeof(g_e2e_cal.text_mem));
    e2e_emit_simple_ctor(CTOR0);
    e2e_emit_site(SITE0, GUARD_A, 0x20u, CTOR0);
    e2e_emit_site(SITE1, GUARD_A, 0x20u, CTOR0);
    g_e2e_cal.fail_addr_lo = g_e2e_cal.base + SITE1 + 12ULL;
    g_e2e_cal.fail_addr_hi = g_e2e_cal.base + SITE1 + 16ULL;
    g_e2e_cal.fail_max_len = 0x400u;
    g_e2e_cal.fail_until_attempt = 3; /* fails attempts 1 & 2, succeeds on attempt 3 */
    pthread_mutex_lock(&g_lock);
    memset(g_procs, 0, sizeof(g_procs));
    g_proc_count = 1;
    g_procs[0].pid = 8100; g_procs[0].start_time_us = 101010ULL; g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
    pthread_mutex_unlock(&g_lock);

    run_uncensor_target_with_ops(8100, 101010ULL, CNWOW_FLAVOR_RETAIL, fix1, &ops, cdir, cfile, my_uid);
    assert(g_e2e_cal.last_attempts == 3);
    assert(lookup_offset_locked(info1.uuid_str, &rva, &cptr) && rva == GUARD_A + 0xE8ULL && cptr == GUARD_A + 0x30ULL);
    assert(lookup_offset_locked(pre_uuid, &rva, &cptr) && rva == 0x6123456ULL);
    assert(load_offsets_at_ex(cdir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_OK);
    assert(lookup_offset_locked(info1.uuid_str, &rva, &cptr) && rva == GUARD_A + 0xE8ULL);
    assert(lookup_offset_locked(pre_uuid, &rva, &cptr) && rva == 0x6123456ULL);
    assert_states("need_restart", "idle", "need_restart", "0", "9d transient incomplete recovers on attempt 3");

    /* 9e: Exact 256-ref boundary + unreadable cur_default_val -> succeeds on attempt 1 & persists cache */
    snprintf(g_e2e_cal.fix_path, sizeof(g_e2e_cal.fix_path), "%s", fix2);
    g_e2e_cal.live_pid = 8101;
    g_e2e_cal.live_start_us = 202020ULL;
    memset(g_e2e_cal.text_mem, 0, sizeof(g_e2e_cal.text_mem));
    e2e_emit_simple_ctor(CTOR0);
    e2e_emit_site(SITE0, GUARD_A, 0x20u, CTOR0);
    for (int d = 0; d < 255; d++) {
        uint64_t drva = 0x5000ULL + (uint64_t)d * 12ULL;
        e2e_put_insn(drva + 0, h_enc_adrp(1, drva + 0, g_e2e_cal.str_rva));
        e2e_put_insn(drva + 4, h_enc_add_imm(1, 1, (uint32_t)(g_e2e_cal.str_rva & 0xFFFULL)));
    }
    g_e2e_cal.fail_addr_lo = g_e2e_cal.base + GUARD_A + 0xE8ULL;
    g_e2e_cal.fail_addr_hi = g_e2e_cal.base + GUARD_A + 0xE9ULL;
    g_e2e_cal.fail_max_len = 1u;
    g_e2e_cal.fail_until_attempt = 0;
    pthread_mutex_lock(&g_lock);
    memset(g_procs, 0, sizeof(g_procs));
    g_proc_count = 1;
    g_procs[0].pid = 8101; g_procs[0].start_time_us = 202020ULL; g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
    pthread_mutex_unlock(&g_lock);

    run_uncensor_target_with_ops(8101, 202020ULL, CNWOW_FLAVOR_RETAIL, fix2, &ops, cdir, cfile, my_uid);
    assert(g_e2e_cal.last_attempts == 1);
    assert(!g_e2e_cal.last_cur_default_readable);
    assert(load_offsets_at_ex(cdir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_OK);
    assert(lookup_offset_locked(info2.uuid_str, &rva, &cptr) && rva == GUARD_A + 0xE8ULL);
    assert(lookup_offset_locked(info1.uuid_str, &rva, &cptr) && rva == GUARD_A + 0xE8ULL);
    assert(lookup_offset_locked(pre_uuid, &rva, &cptr) && rva == 0x6123456ULL);
    assert_states("need_restart", "idle", "need_restart", "0", "9e 256-ref + unreadable cur_default_val succeeds & persists");

    /* 9f (Finding 01 cross-layer cache verification): Replicate reviewer's 4-row table + unproven callsite
     *     variants (X0 clobbered, ADD X0 after BL) in BOTH orders through run_uncensor_target_with_ops + disk reload! */
    {
        char fix3[512], fix4[512];
        snprintf(fix3, sizeof(fix3), "%s/e2e_cal_f01_a.macho", tmpdir);
        snprintf(fix4, sizeof(fix4), "%s/e2e_cal_f01_b.macho", tmpdir);
        const uint8_t uuid3[16] = { 0xC1,0xC2,0xC3,0xC4, 0xD1,0xD2,0x4E,0xE2, 0x8F,0xF2,0x11,0x12,0x13,0x14,0x15,0x16 };
        const uint8_t uuid4[16] = { 0xD1,0xD2,0xD3,0xD4, 0xE1,0xE2,0x4F,0xF2, 0x90,0x02,0x21,0x22,0x23,0x24,0x25,0x26 };
        write_arm64_macho_fixture(fix3, uuid3, 0x90000ULL, 0x10000ULL);
        write_arm64_macho_fixture(fix4, uuid4, 0x90000ULL, 0x10000ULL);
        cnwow_binary_info_t info3, info4;
        assert(cnwow_inspect_binary_ex(fix3, false, &info3, NULL, 0));
        assert(cnwow_inspect_binary_ex(fix4, false, &info4, NULL, 0));

        g_e2e_cal.fail_addr_lo = g_e2e_cal.fail_addr_hi = 0;
        g_e2e_cal.fail_max_len = 0;
        g_e2e_cal.fail_until_attempt = 0;
        g_e2e_cal.pin_calls = 0;

        char base_tsv[4096], chk_tsv[4096];
        size_t base_len = 0, chk_len = 0;
        assert(read_file_bytes(cfile, base_tsv, sizeof(base_tsv), &base_len));

        /* Row 1 & Row 2: A & B with unrelated ADD X9 (matching B's offset!) in BOTH orders ->
         * MUST reject on attempt 1 with ZERO cache mutation (byte-identical offsets.tsv)! */
        for (int swap = 0; swap <= 1; swap++) {
            snprintf(g_e2e_cal.fix_path, sizeof(g_e2e_cal.fix_path), "%s", fix3);
            g_e2e_cal.live_pid = 8110;
            g_e2e_cal.live_start_us = 303030ULL;
            memset(g_e2e_cal.text_mem, 0, sizeof(g_e2e_cal.text_mem));
            e2e_emit_simple_ctor(CTOR0);
            uint64_t sa = swap ? SITE1 : SITE0;
            uint64_t sb = swap ? SITE0 : SITE1;
            /* Site A: unrelated ADD X9 = GUARD_A+0x20 (== B!), actual X0 = GUARD_A+0x40 (A = 0x90208) */
            e2e_put_insn(sa + 0,  h_enc_adrp(8, sa + 0, GUARD_A));
            e2e_put_insn(sa + 4,  h_enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
            e2e_put_insn(sa + 8,  h_enc_add_imm(9, 8, 0x20u));
            e2e_put_insn(sa + 12, h_enc_add_imm(0, 8, 0x40u));
            e2e_put_insn(sa + 16, h_enc_adrp(1, sa + 16, g_e2e_cal.str_rva));
            e2e_put_insn(sa + 20, h_enc_add_imm(1, 1, (uint32_t)(g_e2e_cal.str_rva & 0xFFFULL)));
            e2e_put_insn(sa + 24, h_enc_bl(sa + 24, CTOR0));
            /* Site B: X0 = GUARD_A+0x20 (B = 0x901E8) */
            e2e_emit_site(sb, GUARD_A, 0x20u, CTOR0);

            pthread_mutex_lock(&g_lock);
            memset(g_procs, 0, sizeof(g_procs));
            g_proc_count = 1;
            g_procs[0].pid = 8110; g_procs[0].start_time_us = 303030ULL; g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
            pthread_mutex_unlock(&g_lock);

            run_uncensor_target_with_ops(8110, 303030ULL, CNWOW_FLAVOR_RETAIL, fix3, &ops, cdir, cfile, my_uid);
            assert(g_e2e_cal.last_attempts == 1);
            assert(!lookup_offset_locked(info3.uuid_str, &rva, &cptr));
            assert(read_file_bytes(cfile, chk_tsv, sizeof(chk_tsv), &chk_len));
            assert(chk_len == base_len && memcmp(chk_tsv, base_tsv, base_len) == 0);
        }

        /* Unproven Site A (X0 overwritten by LDR X0, [X9] OR ADD X0 after BL) paired with valid Site B
         * in BOTH orders -> MUST reject entire calibration on attempt 1 & preserve byte-identical disk cache! */
        for (int bad_kind = 0; bad_kind < 2; bad_kind++) {
            for (int swap = 0; swap <= 1; swap++) {
                memset(g_e2e_cal.text_mem, 0, sizeof(g_e2e_cal.text_mem));
                e2e_emit_simple_ctor(CTOR0);
                uint64_t sb = swap ? SITE0 : SITE1;
                uint64_t sa = swap ? SITE1 : SITE0;
                e2e_emit_site(sb, GUARD_B, 0x20u, CTOR0);
                if (bad_kind == 0) {
                    e2e_put_insn(sa + 0,  h_enc_adrp(8, sa + 0, GUARD_A));
                    e2e_put_insn(sa + 4,  h_enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
                    e2e_put_insn(sa + 8,  h_enc_add_imm(0, 8, 0x40u));
                    e2e_put_insn(sa + 12, h_enc_adrp(1, sa + 12, g_e2e_cal.str_rva));
                    e2e_put_insn(sa + 16, h_enc_add_imm(1, 1, (uint32_t)(g_e2e_cal.str_rva & 0xFFFULL)));
                    e2e_put_insn(sa + 20, 0xf9400120u); /* LDR X0, [X9] */
                    e2e_put_insn(sa + 24, h_enc_bl(sa + 24, CTOR0));
                } else {
                    e2e_put_insn(sa + 0,  h_enc_adrp(8, sa + 0, GUARD_A));
                    e2e_put_insn(sa + 4,  h_enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
                    e2e_put_insn(sa + 8,  h_enc_adrp(1, sa + 8, g_e2e_cal.str_rva));
                    e2e_put_insn(sa + 12, h_enc_add_imm(1, 1, (uint32_t)(g_e2e_cal.str_rva & 0xFFFULL)));
                    e2e_put_insn(sa + 16, h_enc_bl(sa + 16, CTOR0));
                    e2e_put_insn(sa + 20, h_enc_add_imm(0, 8, 0x40u)); /* AFTER BL */
                }

                pthread_mutex_lock(&g_lock);
                memset(g_procs, 0, sizeof(g_procs));
                g_proc_count = 1;
                g_procs[0].pid = 8110; g_procs[0].start_time_us = 303030ULL; g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
                pthread_mutex_unlock(&g_lock);

                run_uncensor_target_with_ops(8110, 303030ULL, CNWOW_FLAVOR_RETAIL, fix3, &ops, cdir, cfile, my_uid);
                assert(g_e2e_cal.last_attempts == 1);
                assert(!lookup_offset_locked(info3.uuid_str, &rva, &cptr));
                assert(read_file_bytes(cfile, chk_tsv, sizeof(chk_tsv), &chk_len));
                assert(chk_len == base_len && memcmp(chk_tsv, base_tsv, base_len) == 0);
            }
        }

        /* Only A with unrelated ADD X9 (GUARD_A+0x20) + real X0 (GUARD_A+0x40) ->
         * MUST persist exact A (GUARD_A + 0x40 + 0xC8 = 0x90208) and survive disk reload! */
        snprintf(g_e2e_cal.fix_path, sizeof(g_e2e_cal.fix_path), "%s", fix4);
        g_e2e_cal.live_pid = 8111;
        g_e2e_cal.live_start_us = 404040ULL;
        memset(g_e2e_cal.text_mem, 0, sizeof(g_e2e_cal.text_mem));
        e2e_emit_simple_ctor(CTOR0);
        e2e_put_insn(SITE0 + 0,  h_enc_adrp(8, SITE0 + 0, GUARD_A));
        e2e_put_insn(SITE0 + 4,  h_enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
        e2e_put_insn(SITE0 + 8,  h_enc_add_imm(9, 8, 0x20u));  /* unrelated X9 */
        e2e_put_insn(SITE0 + 12, h_enc_add_imm(0, 8, 0x40u));  /* real X0 = GUARD_A + 0x40 */
        e2e_put_insn(SITE0 + 16, h_enc_adrp(1, SITE0 + 16, g_e2e_cal.str_rva));
        e2e_put_insn(SITE0 + 20, h_enc_add_imm(1, 1, (uint32_t)(g_e2e_cal.str_rva & 0xFFFULL)));
        e2e_put_insn(SITE0 + 24, h_enc_bl(SITE0 + 24, CTOR0));
        pthread_mutex_lock(&g_lock);
        memset(g_procs, 0, sizeof(g_procs));
        g_proc_count = 1;
        g_procs[0].pid = 8111; g_procs[0].start_time_us = 404040ULL; g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
        pthread_mutex_unlock(&g_lock);

        run_uncensor_target_with_ops(8111, 404040ULL, CNWOW_FLAVOR_RETAIL, fix4, &ops, cdir, cfile, my_uid);
        assert(g_e2e_cal.last_attempts == 1);
        assert(g_e2e_cal.pin_calls == 0);
        assert(load_offsets_at_ex(cdir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_OK);
        assert(lookup_offset_locked(info4.uuid_str, &rva, &cptr) &&
               rva == GUARD_A + 0x40ULL + 0xC8ULL && cptr == GUARD_A + 0x40ULL + 0x10ULL);
        assert(!lookup_offset_locked(info3.uuid_str, &rva, &cptr));
        assert(lookup_offset_locked(pre_uuid, &rva, &cptr) && rva == 0x6123456ULL);

        /* 9g (Finding 01a cross-layer): Single hoisted string address (X19) shared across 2 calls:
         *    A,B / B,A / A+unproven / tail-call B(A,B & B,A) -> ALL reject on attempt 1 with byte-identical cache;
         *    Single-ref A,A -> succeeds & persists exact A! */
        assert(read_file_bytes(cfile, base_tsv, sizeof(base_tsv), &base_len));
        snprintf(g_e2e_cal.fix_path, sizeof(g_e2e_cal.fix_path), "%s", fix3);
        g_e2e_cal.live_pid = 8112;
        g_e2e_cal.live_start_us = 505050ULL;
        for (int tc = 0; tc < 5; tc++) {
            /* tc 0: A,B (BL+BL); tc 1: B,A (BL+BL); tc 2: A+unproven (BL+BL); tc 3: A,B (BL+tail B); tc 4: B,A (BL+tail B) */
            memset(g_e2e_cal.text_mem, 0, sizeof(g_e2e_cal.text_mem));
            e2e_emit_simple_ctor(CTOR0);
            uint64_t g1 = (tc == 1 || tc == 4) ? GUARD_B : GUARD_A;
            uint64_t g2 = (tc == 1 || tc == 4) ? GUARD_A : GUARD_B;
            e2e_put_insn(SITE0 + 0,  h_enc_adrp(19, SITE0 + 0, g_e2e_cal.str_rva));
            e2e_put_insn(SITE0 + 4,  h_enc_add_imm(19, 19, (uint32_t)(g_e2e_cal.str_rva & 0xFFFULL)));
            e2e_put_insn(SITE0 + 8,  h_enc_adrp(8, SITE0 + 8, g1));
            e2e_put_insn(SITE0 + 12, h_enc_add_imm(8, 8, (uint32_t)(g1 & 0xFFFULL)));
            e2e_put_insn(SITE0 + 16, h_enc_add_imm(0, 8, 0x20u));
            e2e_put_insn(SITE0 + 20, 0xaa1303e1u); /* MOV X1, X19 */
            e2e_put_insn(SITE0 + 24, h_enc_bl(SITE0 + 24, CTOR0));
            if (tc == 2) {
                e2e_put_insn(SITE0 + 28, 0xf9400120u); /* LDR X0, [X9] -> unproven */
                e2e_put_insn(SITE0 + 32, 0xd503201fu);
                e2e_put_insn(SITE0 + 36, 0xd503201fu);
            } else {
                e2e_put_insn(SITE0 + 28, h_enc_adrp(8, SITE0 + 28, g2));
                e2e_put_insn(SITE0 + 32, h_enc_add_imm(8, 8, (uint32_t)(g2 & 0xFFFULL)));
                e2e_put_insn(SITE0 + 36, h_enc_add_imm(0, 8, 0x20u));
            }
            e2e_put_insn(SITE0 + 40, 0xaa1303e1u); /* MOV X1, X19 */
            if (tc >= 3) {
                e2e_put_insn(SITE0 + 44, 0xa8c24ff4u); /* LDP X20, X19, [SP], #32 */
                int64_t rel = ((int64_t)CTOR0 - (int64_t)(SITE0 + 48)) >> 2;
                e2e_put_insn(SITE0 + 48, 0x14000000u | ((uint32_t)rel & 0x03ffffffu)); /* B CTOR0 */
            } else {
                e2e_put_insn(SITE0 + 44, h_enc_bl(SITE0 + 44, CTOR0));
                e2e_put_insn(SITE0 + 48, 0xa8c24ff4u); /* LDP X20, X19, [SP], #32 */
                e2e_put_insn(SITE0 + 52, 0xd65f03c0u); /* RET */
            }
            pthread_mutex_lock(&g_lock);
            memset(g_procs, 0, sizeof(g_procs));
            g_proc_count = 1;
            g_procs[0].pid = 8112; g_procs[0].start_time_us = 505050ULL; g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
            pthread_mutex_unlock(&g_lock);

            run_uncensor_target_with_ops(8112, 505050ULL, CNWOW_FLAVOR_RETAIL, fix3, &ops, cdir, cfile, my_uid);
            assert(g_e2e_cal.last_attempts == 1);
            assert(g_e2e_cal.pin_calls == 0);
            assert(!lookup_offset_locked(info3.uuid_str, &rva, &cptr));
            assert(read_file_bytes(cfile, chk_tsv, sizeof(chk_tsv), &chk_len));
            assert(chk_len == base_len && memcmp(chk_tsv, base_tsv, base_len) == 0);
        }

        /* Equivalent shared-string A,A -> MUST succeed and persist A cleanly */
        memset(g_e2e_cal.text_mem, 0, sizeof(g_e2e_cal.text_mem));
        e2e_emit_simple_ctor(CTOR0);
        e2e_put_insn(SITE0 + 0,  h_enc_adrp(19, SITE0 + 0, g_e2e_cal.str_rva));
        e2e_put_insn(SITE0 + 4,  h_enc_add_imm(19, 19, (uint32_t)(g_e2e_cal.str_rva & 0xFFFULL)));
        e2e_put_insn(SITE0 + 8,  h_enc_adrp(8, SITE0 + 8, GUARD_A));
        e2e_put_insn(SITE0 + 12, h_enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
        e2e_put_insn(SITE0 + 16, h_enc_add_imm(0, 8, 0x20u));
        e2e_put_insn(SITE0 + 20, 0xaa1303e1u);
        e2e_put_insn(SITE0 + 24, h_enc_bl(SITE0 + 24, CTOR0));
        e2e_put_insn(SITE0 + 28, h_enc_adrp(8, SITE0 + 28, GUARD_A));
        e2e_put_insn(SITE0 + 32, h_enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
        e2e_put_insn(SITE0 + 36, h_enc_add_imm(0, 8, 0x20u));
        e2e_put_insn(SITE0 + 40, 0xaa1303e1u);
        e2e_put_insn(SITE0 + 44, h_enc_bl(SITE0 + 44, CTOR0));
        e2e_put_insn(SITE0 + 48, 0xa8c24ff4u);
        e2e_put_insn(SITE0 + 52, 0xd65f03c0u);
        pthread_mutex_lock(&g_lock);
        memset(g_procs, 0, sizeof(g_procs));
        g_proc_count = 1;
        g_procs[0].pid = 8112; g_procs[0].start_time_us = 505050ULL; g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
        pthread_mutex_unlock(&g_lock);
        run_uncensor_target_with_ops(8112, 505050ULL, CNWOW_FLAVOR_RETAIL, fix3, &ops, cdir, cfile, my_uid);
        assert(g_e2e_cal.last_attempts == 1);
        assert(load_offsets_at_ex(cdir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_OK);
        assert(lookup_offset_locked(info3.uuid_str, &rva, &cptr) &&
               rva == GUARD_A + 0x20ULL + 0xC8ULL && cptr == GUARD_A + 0x20ULL + 0x10ULL);

        /* 9h (Findings 01b & 01c cross-layer):
         *    - Adjacent in-window tail-call B (A+B, B+A) & conditional CSEL key (A+B_csel, B_csel+A)
         *      ALL reject on attempt 1 with byte-identical disk cache & need_restart==false;
         *    - Adjacent in-window single-A tail-call B succeeds and persists exact A! */
        char fix5[512];
        snprintf(fix5, sizeof(fix5), "%s/e2e_cal_01bc.macho", tmpdir);
        const uint8_t uuid5[16] = { 0xE1,0xE2,0xE3,0xE4, 0xF1,0xF2,0x4A,0xA2, 0x91,0x12,0x31,0x32,0x33,0x34,0x35,0x36 };
        write_arm64_macho_fixture(fix5, uuid5, 0x90000ULL, 0x10000ULL);
        cnwow_binary_info_t info5;
        assert(cnwow_inspect_binary_ex(fix5, true, &info5, NULL, 0));
        snprintf(g_e2e_cal.fix_path, sizeof(g_e2e_cal.fix_path), "%s", fix5);
        g_e2e_cal.str_rva = info5.override_str_rva;
        g_e2e_cal.live_pid = 8113;
        g_e2e_cal.live_start_us = 606060ULL;
        assert(read_file_bytes(cfile, base_tsv, sizeof(base_tsv), &base_len));
        uint64_t adj_ctor = SITE0 + 64ULL;
        uint64_t other_key_rva = g_e2e_cal.str_rva + 0x20ULL;
        for (int tc = 0; tc < 4; tc++) {
            /* tc 0: 01b in-window A+B; tc 1: 01b in-window B+A;
             * tc 2: 01c CSEL A+B(cond); tc 3: 01c CSEL B(cond)+A */
            memset(g_e2e_cal.text_mem, 0, sizeof(g_e2e_cal.text_mem));
            uint64_t tgt_ctor = (tc < 2) ? adj_ctor : CTOR0;
            e2e_put_insn(tgt_ctor + 0, 0xf9000401u); /* STR X1, [X0, #8] */
            e2e_put_insn(tgt_ctor + 4, 0x39032002u); /* STRB W2, [X0, #0xC8] */
            e2e_put_insn(tgt_ctor + 8, 0xd65f03c0u); /* RET */

            e2e_put_insn(SITE0 + 0,  h_enc_adrp(19, SITE0 + 0, g_e2e_cal.str_rva));
            e2e_put_insn(SITE0 + 4,  h_enc_add_imm(19, 19, (uint32_t)(g_e2e_cal.str_rva & 0xFFFULL)));
            if (tc < 2) {
                uint64_t g1 = (tc == 1) ? GUARD_B : GUARD_A;
                uint64_t g2 = (tc == 1) ? GUARD_A : GUARD_B;
                e2e_put_insn(SITE0 + 8,  h_enc_adrp(8, SITE0 + 8, g1));
                e2e_put_insn(SITE0 + 12, h_enc_add_imm(8, 8, (uint32_t)(g1 & 0xFFFULL)));
                e2e_put_insn(SITE0 + 16, h_enc_add_imm(0, 8, 0x20u));
                e2e_put_insn(SITE0 + 20, 0xaa1303e1u); /* MOV X1, X19 */
                e2e_put_insn(SITE0 + 24, h_enc_bl(SITE0 + 24, tgt_ctor));
                e2e_put_insn(SITE0 + 28, h_enc_adrp(8, SITE0 + 28, g2));
                e2e_put_insn(SITE0 + 32, h_enc_add_imm(8, 8, (uint32_t)(g2 & 0xFFFULL)));
                e2e_put_insn(SITE0 + 36, h_enc_add_imm(0, 8, 0x20u));
                e2e_put_insn(SITE0 + 40, 0xaa1303e1u); /* MOV X1, X19 */
                e2e_put_insn(SITE0 + 44, 0xa8c24ff4u); /* LDP X20, X19, [SP], #32 */
                int64_t rel = ((int64_t)tgt_ctor - (int64_t)(SITE0 + 48)) >> 2;
                e2e_put_insn(SITE0 + 48, 0x14000000u | ((uint32_t)rel & 0x03ffffffu)); /* B adj_ctor */
            } else if (tc == 2) {
                e2e_put_insn(SITE0 + 8,  h_enc_adrp(9, SITE0 + 8, GUARD_A));
                e2e_put_insn(SITE0 + 12, h_enc_add_imm(9, 9, (uint32_t)(GUARD_A & 0xFFFULL)));
                e2e_put_insn(SITE0 + 16, h_enc_add_imm(0, 9, 0x20u));
                e2e_put_insn(SITE0 + 20, 0xaa1303e1u);
                e2e_put_insn(SITE0 + 24, h_enc_bl(SITE0 + 24, tgt_ctor));
                e2e_put_insn(SITE0 + 28, h_enc_adrp(8, SITE0 + 28, other_key_rva));
                e2e_put_insn(SITE0 + 32, h_enc_add_imm(8, 8, (uint32_t)(other_key_rva & 0xFFFULL)));
                e2e_put_insn(SITE0 + 36, 0x9a881261u); /* CSEL X1, X19, X8, NE */
                e2e_put_insn(SITE0 + 40, h_enc_adrp(9, SITE0 + 40, GUARD_B));
                e2e_put_insn(SITE0 + 44, h_enc_add_imm(9, 9, (uint32_t)(GUARD_B & 0xFFFULL)));
                e2e_put_insn(SITE0 + 48, h_enc_add_imm(0, 9, 0x20u));
                e2e_put_insn(SITE0 + 52, 0xa8c24ff4u);
                int64_t rel = ((int64_t)tgt_ctor - (int64_t)(SITE0 + 56)) >> 2;
                e2e_put_insn(SITE0 + 56, 0x14000000u | ((uint32_t)rel & 0x03ffffffu));
            } else {
                e2e_put_insn(SITE0 + 8,  h_enc_adrp(8, SITE0 + 8, other_key_rva));
                e2e_put_insn(SITE0 + 12, h_enc_add_imm(8, 8, (uint32_t)(other_key_rva & 0xFFFULL)));
                e2e_put_insn(SITE0 + 16, 0x9a881261u); /* CSEL X1, X19, X8, NE */
                e2e_put_insn(SITE0 + 20, h_enc_adrp(9, SITE0 + 20, GUARD_B));
                e2e_put_insn(SITE0 + 24, h_enc_add_imm(9, 9, (uint32_t)(GUARD_B & 0xFFFULL)));
                e2e_put_insn(SITE0 + 28, h_enc_add_imm(0, 9, 0x20u));
                e2e_put_insn(SITE0 + 32, h_enc_bl(SITE0 + 32, tgt_ctor));
                e2e_put_insn(SITE0 + 36, h_enc_adrp(9, SITE0 + 36, GUARD_A));
                e2e_put_insn(SITE0 + 40, h_enc_add_imm(9, 9, (uint32_t)(GUARD_A & 0xFFFULL)));
                e2e_put_insn(SITE0 + 44, h_enc_add_imm(0, 9, 0x20u));
                e2e_put_insn(SITE0 + 48, 0xaa1303e1u);
                e2e_put_insn(SITE0 + 52, 0xa8c24ff4u);
                int64_t rel = ((int64_t)tgt_ctor - (int64_t)(SITE0 + 56)) >> 2;
                e2e_put_insn(SITE0 + 56, 0x14000000u | ((uint32_t)rel & 0x03ffffffu));
            }

            pthread_mutex_lock(&g_lock);
            memset(g_procs, 0, sizeof(g_procs));
            g_proc_count = 1;
            g_procs[0].pid = 8113; g_procs[0].start_time_us = 606060ULL; g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
            pthread_mutex_unlock(&g_lock);

            run_uncensor_target_with_ops(8113, 606060ULL, CNWOW_FLAVOR_RETAIL, fix5, &ops, cdir, cfile, my_uid);
            assert(g_e2e_cal.last_attempts == 1);
            assert(g_e2e_cal.pin_calls == 0);
            assert(!g_procs[0].need_restart);
            assert(!lookup_offset_locked(info5.uuid_str, &rva, &cptr));
            assert(read_file_bytes(cfile, chk_tsv, sizeof(chk_tsv), &chk_len));
            assert(chk_len == base_len && memcmp(chk_tsv, base_tsv, base_len) == 0);
        }

        /* Positive 01b single-A adjacent in-window tail-call B -> MUST succeed & persist exact A */
        memset(g_e2e_cal.text_mem, 0, sizeof(g_e2e_cal.text_mem));
        e2e_put_insn(adj_ctor + 0, 0xf9000401u); /* STR X1, [X0, #8] */
        e2e_put_insn(adj_ctor + 4, 0x39032002u); /* STRB W2, [X0, #0xC8] */
        e2e_put_insn(adj_ctor + 8, 0xd65f03c0u); /* RET */
        e2e_put_insn(SITE0 + 0,  h_enc_adrp(1, SITE0 + 0, g_e2e_cal.str_rva));
        e2e_put_insn(SITE0 + 4,  h_enc_add_imm(1, 1, (uint32_t)(g_e2e_cal.str_rva & 0xFFFULL)));
        e2e_put_insn(SITE0 + 8,  h_enc_adrp(8, SITE0 + 8, GUARD_A));
        e2e_put_insn(SITE0 + 12, h_enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
        e2e_put_insn(SITE0 + 16, h_enc_add_imm(0, 8, 0x20u));
        {
            int64_t rel = ((int64_t)adj_ctor - (int64_t)(SITE0 + 20)) >> 2;
            e2e_put_insn(SITE0 + 20, 0x14000000u | ((uint32_t)rel & 0x03ffffffu)); /* B adj_ctor */
        }
        pthread_mutex_lock(&g_lock);
        memset(g_procs, 0, sizeof(g_procs));
        g_proc_count = 1;
        g_procs[0].pid = 8113; g_procs[0].start_time_us = 606060ULL; g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
        pthread_mutex_unlock(&g_lock);
        run_uncensor_target_with_ops(8113, 606060ULL, CNWOW_FLAVOR_RETAIL, fix5, &ops, cdir, cfile, my_uid);
        assert(g_e2e_cal.last_attempts == 1);
        assert(g_procs[0].need_restart);
        assert(load_offsets_at_ex(cdir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_OK);
        assert(lookup_offset_locked(info5.uuid_str, &rva, &cptr) &&
               rva == GUARD_A + 0x20ULL + 0xC8ULL && cptr == GUARD_A + 0x20ULL + 0x10ULL);

        snprintf(cmd, sizeof(cmd), "rm -rf '%s' '%s' '%s'", fix3, fix4, fix5);
        assert(system(cmd) == 0);
    }

    g_proc_count = 0;
    snprintf(cmd, sizeof(cmd), "rm -rf '%s' '%s' '%s'", cdir, fix1, fix2);
    assert(system(cmd) == 0);
    printf("  [OK] cross-layer calibration read completeness, terminal retry short-circuit (1 vs 5) & cache preservation\n");
}

/* Finding 04c: Full 5-case caller-level regression distinguishing:
 *   1) current submission REJECTED (same-UUID conflict against pre-eviction disk snapshot) ->
 *      rstate=failed, need_restart==false, 0 write callbacks, NO success/write-fail log, N preserved in memory;
 *   2) current submission ACCEPTED & persisted -> rstate=need_restart, 1 write callback, "已自动缓存";
 *   3) current submission ACCEPTED into memory, write callback fails -> rstate=need_restart, 1 write callback,
 *      "缓存写盘失败" warning, and subsequent game restart hits in-memory K with 0 recalibrations & flushes cleanly! */
typedef struct {
    int read_fail_remaining;
    int write_calls;
    bool write_should_fail;
    uint64_t cal_rva;
    uint64_t cal_cptr;
    int cal_calls;
    int pin_calls;
    uint64_t last_pin_rva;
    char fix_path[512];
} mock_04c_ctx_t;

static mock_04c_ctx_t g_04c;

static ssize_t mock_04c_cache_read(int fd, void *buf, size_t len) {
    if (g_04c.read_fail_remaining > 0) {
        g_04c.read_fail_remaining--;
        errno = EIO;
        return -1;
    }
    return read(fd, buf, len);
}

static bool mock_04c_cache_write(const char *dir, const char *path, const char *content, size_t len, uid_t uid) {
    g_04c.write_calls++;
    if (g_04c.write_should_fail) return false;
    return atomic_write_file_in_dir(dir, path, content, len, uid);
}

static bool mock_04c_verify_inst(pid_t pid, uint64_t start_us) {
    return (pid == 9400 && start_us == 940000ULL);
}

static bool mock_04c_inspect_running(
    pid_t pid, uint64_t expected_start_us, const char *path, bool scan_strings,
    cnwow_binary_info_t *out, char *err, size_t errcap
) {
    (void)pid; (void)expected_start_us; (void)path;
    return cnwow_inspect_binary_ex(g_04c.fix_path, scan_strings, out, err, errcap);
}

static bool mock_04c_calibrate(
    pid_t pid, uint64_t expected_start_us, const cnwow_binary_info_t *bin, cnwow_calibration_t *out
) {
    (void)pid; (void)expected_start_us; (void)bin;
    g_04c.cal_calls++;
    memset(out, 0, sizeof(*out));
    out->cur_cvar_val = -1;
    out->found = true;
    out->uncensor_rva = g_04c.cal_rva;
    out->cvar_ptr_rva = g_04c.cal_cptr;
    return true;
}

static bool mock_04c_pin(
    pid_t pid, uint64_t expected_start_us, const cnwow_binary_info_t *bin,
    uint64_t rva, uint64_t cvar_ptr_rva,
    cnwow_pin_phase1_cb_t on_phase1, void *cb_ctx, cnwow_pin_report_t *rep
) {
    (void)pid; (void)expected_start_us; (void)bin; (void)cvar_ptr_rva;
    g_04c.pin_calls++;
    g_04c.last_pin_rva = rva;
    memset(rep, 0, sizeof(*rep));
    rep->ok = true;
    rep->cvar_val_after = 0;
    if (on_phase1) on_phase1(rep, cb_ctx);
    return true;
}

static void test_04c_submit_rejection_vs_write_error(const char *tmpdir) {
    uid_t my_uid = geteuid();
    char fix_k[512];
    snprintf(fix_k, sizeof(fix_k), "%s/fix_04c_k.macho", tmpdir);
    const uint8_t uuid_k[16] = { 0x4C,0x04,0xC0,0x01, 0xAA,0xBB,0x4C,0xCD, 0x8E,0xEF,0x10,0x20,0x30,0x40,0x50,0x60 };
    write_arm64_macho_fixture(fix_k, uuid_k, 0x8000ULL, 0x10000ULL);
    cnwow_binary_info_t info_k;
    assert(cnwow_inspect_binary_ex(fix_k, false, &info_k, NULL, 0));

    uncensor_target_ops_t ops;
    memset(&ops, 0, sizeof(ops));
    ops.verify_instance   = mock_04c_verify_inst;
    ops.inspect_disk      = cnwow_inspect_binary_ex;
    ops.inspect_running   = mock_04c_inspect_running;
    ops.calibrate_running = mock_04c_calibrate;
    ops.pin_target        = mock_04c_pin;
    ops.cache_read        = mock_04c_cache_read;
    ops.cache_write       = mock_04c_cache_write;

    /* 5 scenarios matching Finding 04c table:
     *   0: 63 entries, K oldest, conflict (0x8100 vs disk 0x8200) -> failed, 0 writes, K intact in mem
     *   1: 64 entries, K 2nd-oldest, conflict                     -> failed, 0 writes, K intact in mem
     *   2: 64 entries, K oldest, conflict (Finding 04c!)          -> failed, 0 writes, K evicted from mem, N preserved
     *   3: 64 entries, K oldest, same value (0x8200)              -> need_restart, 1 write, persisted
     *   4: 64 entries, K oldest, same value + write fail          -> need_restart, 1 write, restart hits mem (0 recal) & flushes */
    for (int sc = 0; sc < 5; sc++) {
        char cdir[512], cfile[512], cmd[600];
        snprintf(cdir, sizeof(cdir), "%s/c04c_%d", tmpdir, sc);
        snprintf(cfile, sizeof(cfile), "%s/offsets.tsv", cdir);
        assert(mkdir(cdir, 0700) == 0);

        int ndyn = (sc == 0) ? (MAX_OFFSETS - BUILTIN_OFFSETS - 1) : (MAX_OFFSETS - BUILTIN_OFFSETS);
        int k_idx = (sc == 1) ? 1 : 0;

        pthread_mutex_lock(&g_lock);
        g_offset_count = 0;
        g_cache_dirty = false;
        g_cache_load_degraded = false;
        g_uncensor_enabled = true;
        pthread_mutex_unlock(&g_lock);

        bool save_ok = false;
        assert(load_offsets_at_ex(cdir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_MISSING);
        for (int d = 0; d < ndyn; d++) {
            char u[40];
            uint64_t r = 0x8200ULL;
            uint64_t c = 0x8210ULL;
            if (d == k_idx) {
                snprintf(u, sizeof(u), "%s", info_k.uuid_str);
            } else {
                snprintf(u, sizeof(u), "C04C-DYN-%04d", d);
                r = 0x9000ULL + (uint64_t)d * 0x20ULL;
                c = r + 0x10ULL;
            }
            assert(sync_and_persist_offsets_ex(cdir, cfile, my_uid, NULL, NULL, true, u, r, c, NULL, NULL));
        }

        /* Simulate startup read failure -> degraded mode + valid new session record N while still unreadable */
        memset(&g_04c, 0, sizeof(g_04c));
        snprintf(g_04c.fix_path, sizeof(g_04c.fix_path), "%s", fix_k);
        g_04c.read_fail_remaining = 1;
        assert(load_offsets_at_ex(cdir, cfile, my_uid, mock_04c_cache_read, &save_ok) == CACHE_LOAD_FAILED);
        assert(g_cache_load_degraded);
        g_04c.read_fail_remaining = 1;
        assert(!sync_and_persist_offsets_ex(cdir, cfile, my_uid, mock_04c_cache_read, NULL,
                                            true, "C04C-NEW-N", 0x9A00ULL, 0x9A10ULL, NULL, NULL));

        /* During run_uncensor_target_with_ops(K):
         *  - Pre-calibration recovery read fails (read_fail_remaining=1 -> drops to 0)
         *  - Commit-time recovery read succeeds! */
        g_04c.read_fail_remaining = 1;
        g_04c.write_calls = 0;
        g_04c.write_should_fail = (sc == 4);
        g_04c.cal_rva = (sc < 3) ? 0x8100ULL : 0x8200ULL;
        g_04c.cal_cptr = 0x8210ULL;
        g_04c.cal_calls = 0;
        g_04c.pin_calls = 0;

        pthread_mutex_lock(&g_lock);
        memset(g_procs, 0, sizeof(g_procs));
        g_proc_count = 1;
        g_procs[0].pid = 9400;
        g_procs[0].start_time_us = 940000ULL;
        g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
        g_log_ring_head = 0;
        g_log_ring_count = 0;
        pthread_mutex_unlock(&g_lock);

        run_uncensor_target_with_ops(9400, 940000ULL, CNWOW_FLAVOR_RETAIL, fix_k, &ops, cdir, cfile, my_uid);

        char st_line[512] = {0};
        uint64_t rva = 0, cptr = 0;
        pthread_mutex_lock(&g_lock);
        build_state_line_locked(st_line, sizeof(st_line));
        bool need_restart = g_procs[0].need_restart;
        bool has_k = lookup_offset_locked(info_k.uuid_str, &rva, &cptr);
        uint64_t n_rva = 0, n_cptr = 0;
        bool has_n = lookup_offset_locked("C04C-NEW-N", &n_rva, &n_cptr);
        int log_cnt = g_log_ring_count;
        pthread_mutex_unlock(&g_lock);

        bool saw_conflict_warn = false, saw_fail_log = false, saw_ok_log = false, saw_wfail_log = false;
        for (int li = 0; li < log_cnt; li++) {
            if (strstr(g_log_ring[li], "拒绝写入冲突的同 UUID 偏移记录")) saw_conflict_warn = true;
            if (strstr(g_log_ring[li], "新版本自动校准失败")) saw_fail_log = true;
            if (strstr(g_log_ring[li], "新版本校准成功")) saw_ok_log = true;
            if (strstr(g_log_ring[li], "缓存写盘失败")) saw_wfail_log = true;
        }

        assert(g_04c.cal_calls == 1);
        assert(has_n && n_rva == 0x9A00ULL);
        if (sc < 3) {
            /* Conflict rejected: MUST report rstate=failed, need_restart==false, 0 writes, NO success/write-fail log */
            assert(g_04c.write_calls == 0);
            assert(!need_restart);
            assert(strstr(st_line, "\trstate=failed\t") != NULL);
            assert(saw_conflict_warn && saw_fail_log && !saw_ok_log && !saw_wfail_log);
            if (sc < 2) {
                assert(has_k && rva == 0x8200ULL);
            } else {
                /* Finding 04c: K was evicted by N, so K is absent in memory while disk still holds 0x8200 */
                assert(!has_k);
                assert(g_cache_dirty);
            }
        } else if (sc == 3) {
            /* Same value, writable disk -> persisted, need_restart */
            assert(g_04c.write_calls == 1);
            assert(need_restart);
            assert(strstr(st_line, "\trstate=need_restart\t") != NULL);
            assert(saw_ok_log && !saw_wfail_log && !saw_fail_log);
            assert(has_k && rva == 0x8200ULL);
            assert(load_offsets_at_ex(cdir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_OK);
            assert(lookup_offset_locked(info_k.uuid_str, &rva, &cptr) && rva == 0x8200ULL);
            assert(lookup_offset_locked("C04C-NEW-N", &n_rva, &n_cptr) && n_rva == 0x9A00ULL);
        } else {
            /* Same value, write callback fails -> accepted in memory, need_restart + write-fail warning;
             * simulated game restart hits in-memory K (0 recalibrations, 1 pin) and flushes dirty cache! */
            assert(g_04c.write_calls == 1);
            assert(need_restart);
            assert(strstr(st_line, "\trstate=need_restart\t") != NULL);
            assert(saw_ok_log && saw_wfail_log && !saw_fail_log);
            assert(has_k && rva == 0x8200ULL && g_cache_dirty);

            /* Simulated game restart with writable disk restored (helper stays running) */
            g_04c.write_should_fail = false;
            g_04c.cal_calls = 0;
            g_04c.pin_calls = 0;
            pthread_mutex_lock(&g_lock);
            memset(g_procs, 0, sizeof(g_procs));
            g_proc_count = 1;
            g_procs[0].pid = 9400;
            g_procs[0].start_time_us = 940000ULL;
            g_procs[0].flavor = CNWOW_FLAVOR_RETAIL;
            pthread_mutex_unlock(&g_lock);

            run_uncensor_target_with_ops(9400, 940000ULL, CNWOW_FLAVOR_RETAIL, fix_k, &ops, cdir, cfile, my_uid);
            assert(g_04c.cal_calls == 0);
            assert(g_04c.pin_calls == 1 && g_04c.last_pin_rva == 0x8200ULL);
            assert(g_04c.write_calls == 2 && !g_cache_dirty);
            assert(load_offsets_at_ex(cdir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_OK);
            assert(lookup_offset_locked(info_k.uuid_str, &rva, &cptr) && rva == 0x8200ULL);
            assert(lookup_offset_locked("C04C-NEW-N", &n_rva, &n_cptr) && n_rva == 0x9A00ULL);
        }

        snprintf(cmd, sizeof(cmd), "rm -rf '%s'", cdir);
        assert(system(cmd) == 0);
    }

    g_proc_count = 0;
    unlink(fix_k);
    printf("  [OK] 04c caller submission matrix: conflict rejection vs in-memory write-error vs persisted (5/5)\n");
}

static ssize_t read_1byte_chunks(int fd, void *buf, size_t len) {
    if (len == 0) return 0;
    return read(fd, buf, 1);
}

static int g_07_eio_calls = 0;
static ssize_t read_then_eio(int fd, void *buf, size_t len) {
    g_07_eio_calls++;
    if (g_07_eio_calls == 1) {
        return read(fd, buf, len > 16 ? 16 : len);
    }
    errno = EIO;
    return -1;
}

static void write_raw_file(const char *path, const void *data, size_t len) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644);
    assert(fd >= 0);
    size_t off = 0;
    while (off < len) {
        ssize_t nw = write(fd, (const char *)data + off, len - off);
        assert(nw > 0);
        off += (size_t)nw;
    }
    close(fd);
}

static void test_07_nul_corrupted_cache_lines(const char *tmpdir) {
    uid_t my_uid = geteuid();
    char cdir[512], cfile[560], cmd[700];
    snprintf(cdir, sizeof(cdir), "%s/cache_07_nul", tmpdir);
    snprintf(cfile, sizeof(cfile), "%s/offsets.tsv", cdir);
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", cdir);
    assert(system(cmd) == 0);
    assert(mkdir(cdir, 0755) == 0);

    const char *keys[2] = { "B", "BBBBBBBB-1111-2222-3333-444444444444" };
    for (int ki = 0; ki < 2; ki++) {
        const char *k = keys[ki];
        char raw[512];
        size_t len = 0;
        uint64_t rva = 0, cptr = 0;
        bool save_ok = false;

        /* 1. Normal 2-column row -> accepted (0x12, 0) */
        len = (size_t)snprintf(raw, sizeof(raw), "%s\t0x12\n", k);
        write_raw_file(cfile, raw, len);
        assert(load_offsets_at_ex(cdir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_OK);
        assert(lookup_offset_locked(k, &rva, &cptr) && rva == 0x12ULL && cptr == 0ULL);

        /* 2. Normal 3-column row -> accepted (0x12, 0x34) */
        len = (size_t)snprintf(raw, sizeof(raw), "%s\t0x12\t0x34\n", k);
        write_raw_file(cfile, raw, len);
        assert(load_offsets_at_ex(cdir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_OK);
        assert(lookup_offset_locked(k, &rva, &cptr) && rva == 0x12ULL && cptr == 0x34ULL);

        /* 3. Trailing text garbage -> rejected */
        len = (size_t)snprintf(raw, sizeof(raw), "%s\t0x12?\n", k);
        write_raw_file(cfile, raw, len);
        assert(load_offsets_at_ex(cdir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_OK);
        assert(!lookup_offset_locked(k, &rva, &cptr));

        /* 4. Embedded NUL in column 2 (B\t0x12[NUL]34\t0x56\n) -> whole physical row rejected */
        len = (size_t)snprintf(raw, sizeof(raw), "%s\t0x12", k);
        raw[len++] = '\0';
        len += (size_t)snprintf(raw + len, sizeof(raw) - len, "34\t0x56\n");
        write_raw_file(cfile, raw, len);
        assert(load_offsets_at_ex(cdir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_OK);
        assert(!lookup_offset_locked(k, &rva, &cptr));

        /* 5. Embedded NUL in column 3 (B\t0x12\t0x34[NUL]56\n) -> whole physical row rejected */
        len = (size_t)snprintf(raw, sizeof(raw), "%s\t0x12\t0x34", k);
        raw[len++] = '\0';
        len += (size_t)snprintf(raw + len, sizeof(raw) - len, "56\n");
        write_raw_file(cfile, raw, len);
        assert(load_offsets_at_ex(cdir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_OK);
        assert(!lookup_offset_locked(k, &rva, &cptr));

        /* 6. Embedded NUL in column 2 at EOF without trailing '\n' -> rejected */
        len = (size_t)snprintf(raw, sizeof(raw), "%s\t0x12", k);
        raw[len++] = '\0';
        len += (size_t)snprintf(raw + len, sizeof(raw) - len, "34");
        write_raw_file(cfile, raw, len);
        assert(load_offsets_at_ex(cdir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_OK);
        assert(!lookup_offset_locked(k, &rva, &cptr));

        /* 7. Corrupted NUL row for B BEFORE valid B\t0x56\t0x78 (+ adjacent valid rows PREV/NEXT)
         *    -> corrupted row MUST NOT enter staged[] or block subsequent valid B; PREV & NEXT preserved! */
        len = (size_t)snprintf(raw, sizeof(raw), "PREV-VALID\t0xAA\t0xBB\n%s\t0x12", k);
        raw[len++] = '\0';
        len += (size_t)snprintf(raw + len, sizeof(raw) - len, "34\t0x56\n");
        raw[len++] = '\0';
        len += (size_t)snprintf(raw + len, sizeof(raw) - len, "%s\t0x99\t0x88\n", k); /* leading NUL */
        len += (size_t)snprintf(raw + len, sizeof(raw) - len, "%s\t0x13\t0x14", k);
        raw[len++] = '\0';
        len += (size_t)snprintf(raw + len, sizeof(raw) - len, "\r\n");               /* NUL before CRLF */
        len += (size_t)snprintf(raw + len, sizeof(raw) - len, "%s\t0x15\t0x16\r", k);
        raw[len++] = '\0';
        len += (size_t)snprintf(raw + len, sizeof(raw) - len, "\n");                 /* NUL between CR and LF */
        len += (size_t)snprintf(raw + len, sizeof(raw) - len, "%s\t0x56\t0x78\nNEXT-VALID\t0xCC\t0xDD\n", k);
        write_raw_file(cfile, raw, len);

        /* Both normal read() and 1-byte chunked read_fn across NUL boundaries MUST yield identical results */
        for (int chunked = 0; chunked <= 1; chunked++) {
            offset_entry_t staged[MAX_OFFSETS];
            int scnt = 0;
            assert(read_offsets_stage_from_dir(cdir, cfile, my_uid,
                                               chunked ? read_1byte_chunks : NULL,
                                               staged, &scnt) == CACHE_LOAD_OK);
            assert(scnt == 3);
            assert(strcmp(staged[0].uuid, "PREV-VALID") == 0 && staged[0].uncensor_rva == 0xAAULL && staged[0].cvar_ptr_rva == 0xBBULL);
            assert(strcmp(staged[1].uuid, k) == 0 && staged[1].uncensor_rva == 0x56ULL && staged[1].cvar_ptr_rva == 0x78ULL);
            assert(strcmp(staged[2].uuid, "NEXT-VALID") == 0 && staged[2].uncensor_rva == 0xCCULL && staged[2].cvar_ptr_rva == 0xDDULL);
        }

        assert(load_offsets_at_ex(cdir, cfile, my_uid, NULL, &save_ok) == CACHE_LOAD_OK);
        assert(lookup_offset_locked("PREV-VALID", &rva, &cptr) && rva == 0xAAULL && cptr == 0xBBULL);
        assert(lookup_offset_locked(k, &rva, &cptr) && rva == 0x56ULL && cptr == 0x78ULL);
        assert(lookup_offset_locked("NEXT-VALID", &rva, &cptr) && rva == 0xCCULL && cptr == 0xDDULL);
    }

    /* 8. Whole-batch EIO rejection remains intact */
    {
        offset_entry_t staged[MAX_OFFSETS];
        int scnt = 7;
        g_07_eio_calls = 0;
        assert(read_offsets_stage_from_dir(cdir, cfile, my_uid, read_then_eio, staged, &scnt) == CACHE_LOAD_FAILED);
        assert(scnt == 0);
    }

    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", cdir);
    assert(system(cmd) == 0);
    printf("  [OK] 07 embedded-NUL cache corruption: 7 core cases x2 key shapes + CRLF/leading-NUL/1B-chunk/EIO\n");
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
    test_07_nul_corrupted_cache_lines(argv[1]);
    test_running_binary_identity_and_pid_reuse(argv[1]);
    test_calibration_e2e_retry_and_cache(argv[1]);
    test_04c_submit_rejection_vs_write_error(argv[1]);
    test_concurrent_calibration_and_recovery_flush(argv[1]);
    test_watcher_boot_snapshot_retry();
    test_watcher_transient_pidpath_and_lifecycle();
    test_instance_lock(argv[1], argv[2]);
    printf("=== HELPER TESTS: ALL PASSED ===\n");
    return 0;
}
