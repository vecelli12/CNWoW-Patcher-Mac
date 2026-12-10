#include "../core/retail_locale.c"
#include <stdio.h>
#include <assert.h>

int main(void) {
    uint8_t buf[1024];
    memset(buf, 0, sizeof(buf));
    uint8_t rec[12] = { 0x06,0,0,0, 0x06,0,0,0, 0xFE,0xFF,0xFF,0xFF };
    memcpy(buf + 0x100, PAIR_65, 8);
    memcpy(buf + 0x140, rec, 12);
    memcpy(buf + 0x180, PAIR_84, 8);

    int raw = 0, parsed = 0, wf = 0, pwf = 0;
    /* MACH_PORT_NULL forces mach_vm_write failure when cur(6) != want(11) */
    int p = scan_retail_chunk(MACH_PORT_NULL, buf, sizeof(buf), 0x10000, 11, 0, sizeof(buf),
                              &raw, &parsed, &wf, &pwf, NULL, NULL, NULL, NULL);
    assert(parsed == 1 && p == 0 && wf == 1 && pwf == 1);

    /* When cur == want (target=6), no write needed -> pwf == 0 */
    raw = parsed = wf = pwf = 0;
    p = scan_retail_chunk(MACH_PORT_NULL, buf, sizeof(buf), 0x10000, 6, 0, sizeof(buf),
                          &raw, &parsed, &wf, &pwf, NULL, NULL, NULL, NULL);
    assert(parsed == 1 && p == 0 && wf == 0 && pwf == 0);

    /* Raw copy is a READ-ONLY beacon: records exact value address without ever writing (even with target=11 & MACH_PORT_NULL) */
    uint64_t raddrs[CNWOW_RETAIL_MAX_RAW_ADDRS] = {0};
    int raddr_n = 0;
    memcpy(buf + 0x280, RAW_CDE, sizeof(RAW_CDE));
    raw = parsed = wf = pwf = 0;
    p = scan_retail_chunk(MACH_PORT_NULL, buf, sizeof(buf), 0x10000, 11, 0, sizeof(buf),
                          &raw, &parsed, &wf, &pwf, raddrs, &raddr_n, NULL, NULL);
    /* Only the parsed entry attempts write (wf==1, pwf==1); raw beacon never writes and still records its address */
    assert(raw == 1 && parsed == 1 && wf == 1 && pwf == 1 && raddr_n == 1 && raddrs[0] == 0x10000 + 0x280 + 4);
    memset(buf + 0x280, 0, sizeof(RAW_CDE));

    /* Out-of-range cur (>11) must be skipped completely: neither matched nor written */
    uint8_t bad_rec[12] = { 0x06,0,0,0, 0x0C,0,0,0, 0xFE,0xFF,0xFF,0xFF };
    memcpy(buf + 0x140, bad_rec, 12);
    raw = parsed = wf = pwf = 0;
    p = scan_retail_chunk(MACH_PORT_NULL, buf, sizeof(buf), 0x10000, 11, 0, sizeof(buf),
                          &raw, &parsed, &wf, &pwf, NULL, NULL, NULL, NULL);
    assert(raw == 0 && parsed == 0 && p == 0 && wf == 0 && pwf == 0);

    /* Legacy <=12.1.5 5-byte pattern must be ignored completely */
    uint8_t legacy[5] = { 0x64, 0x62, 0x96, 0x4C, 0x01 };
    memcpy(buf + 0x200, legacy, 5);
    raw = parsed = wf = pwf = 0;
    p = scan_retail_chunk(MACH_PORT_NULL, buf, sizeof(buf), 0x10000, 11, 0, sizeof(buf),
                          &raw, &parsed, &wf, &pwf, NULL, NULL, NULL, NULL);
    assert(raw == 0 && parsed == 0 && p == 0 && wf == 0 && pwf == 0);

    /* B3 table's own PAIR_65=(6,5) followed by SENTINEL must NEVER self-match in Tier 1 */
    memset(buf, 0, sizeof(buf));
    memcpy(buf + 0x300, PAIR_84, 8);
    memcpy(buf + 0x318, PAIR_65, 8);
    memcpy(buf + 0x320, SENTINEL, 4);
    raw = parsed = wf = pwf = 0;
    p = scan_retail_chunk(MACH_PORT_NULL, buf, sizeof(buf), 0x10000, 11, 0, sizeof(buf),
                          &raw, &parsed, &wf, &pwf, NULL, NULL, NULL, NULL);
    assert(raw == 0 && parsed == 0 && p == 0 && wf == 0 && pwf == 0);

    printf("[OK] retail scan_retail_chunk separates write_failed, rejects >11 enums, blocks PAIR_65 self-match & ignores legacy 12.1.5\n");
    return 0;
}
