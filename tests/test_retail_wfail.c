#include "../core/mach_patcher.c"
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
                              &raw, &parsed, &wf, &pwf);
    assert(parsed == 1 && p == 0 && wf == 1 && pwf == 1);

    /* When cur == want (target=6), no write needed -> pwf == 0 */
    raw = parsed = wf = pwf = 0;
    p = scan_retail_chunk(MACH_PORT_NULL, buf, sizeof(buf), 0x10000, 6, 0, sizeof(buf),
                          &raw, &parsed, &wf, &pwf);
    assert(parsed == 1 && p == 0 && wf == 0 && pwf == 0);

    printf("[OK] retail scan_retail_chunk separates write_failed (pwf=1) from already-target (pwf=0)\n");
    return 0;
}
