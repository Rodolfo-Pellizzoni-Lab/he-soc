/*
Ibex firmware for the APMU wfx.s test (pmu_wfxs.c).
wfx.s waits for pending or overflowed counters and, in the wake cycle, snapshots the counters it names (waited on
or snapshot only). Every value read is written to the DSPM; Core 0 checks them.
  1) Nothing to wait on: returns 0 at once, snapshots the named counters only.
  2) Overflow wake on an idle counter; a counter not named keeps its snapshot; overflow is level-sensitive.
  3) MemGuard reload: pending and overflow wake together; a snapshot-only counter is taken too; only the counters
     waited on for pending are cleared.
  4) Live counter (Core 0's LLC read requests): the snapshot of an overflow wake is exactly 0x4000_0000, and every
     pending wake has a larger snapshot than the one before.
  5) Dense counter (Core 0's I-cache accesses, about one a cycle): wfo + cnt.snap overshoots 0x4000_0000, wfx.s
     does not; cnt.rd after the wake is already ahead of the snapshot.
  6) Host stall: Core 0 stalls the Ibex inside a wfx.s that never wakes and releases it. The Ibex restarts from
     its boot address: the cancelled wfx.s took no snapshot and wfx.s still works.

The firmware depends on pmu_defines.h and pmu_hw_desc.h in the inc/pmu directory.
*/

#include <stdint.h>
#include "pmu_defines.h"
#include "pmu_hw_desc.h"

#define read_32b(addr)       (*(volatile uint32_t *)(uintptr_t)(addr))
#define write_32b(addr, val) (*(volatile uint32_t *)(uintptr_t)(addr) = (val))

// DSPM mailbox (must match pmu_wfxs.c)
#define IBEX_STAGE_FLAG   (DSPM_BASE_ADDR + 0x10UL)   // 1 = wants a MemGuard period, 2 = wants live events,
                                                      // 4 = inside the wfx.s to stall, 5 = done
#define CORE0_GO_FLAG     (DSPM_BASE_ADDR + 0x14UL)   // 1 = period off, live events running
#define RESTART_FLAG      (DSPM_BASE_ADDR + 0x18UL)   // 1 = Core 0 stalled the Ibex: this boot is the restart
#define RESULT_ADDR(r)    (DSPM_BASE_ADDR + 0x100UL + 4 * (r))

// Test values (must match pmu_wfxs.c)
#define CNT0_VAL       0x01234567
#define CNT5_VAL       0x05555555
#define CNT31_VAL      0x3ABCDEF1
#define CNT3_OVF_VAL   0x40000123
#define CNT0_VAL_NEW   0x00C0FFEE
#define CNT_LIVE       12
#define LIVE_TO_OVF    64
#define LIVE_WAKES     8
#define CNT_DENSE      13
#define DENSE_TO_OVF   256
#define DENSE_TRIALS   16
#define CNT_IDLE       20
#define CNT_IDLE2      22
#define CNT_STALL      21
#define CNT21_VAL_SNAP 0x02111111
#define CNT21_VAL_NEW  0x02222222

#define BIT(n) (1u << (n))

int main(void){
    // 6) Second boot, after the host stall
    if(read_32b(RESTART_FLAG) == 1){
        write_32b(RESULT_ADDR(26), cnt_rds(CNT_STALL));
        write_32b(RESULT_ADDR(27), cnt_rd(CNT_STALL));
        write_32b(RESULT_ADDR(28), cnt_wfx_s(0, 0, BIT(CNT_STALL)));
        write_32b(RESULT_ADDR(29), cnt_rds(CNT_STALL));
        write_32b(IBEX_STAGE_FLAG, 5);
        while (1);
    }

    // 1) Nothing to wait on: snapshot {0,5}, not 31
    cnt_wr(0, CNT0_VAL);
    cnt_wr(5, CNT5_VAL);
    cnt_wr(31, CNT31_VAL);
    write_32b(RESULT_ADDR(0), cnt_wfx_s(0, 0, BIT(0) | BIT(5)));
    write_32b(RESULT_ADDR(1), cnt_rds(0));
    write_32b(RESULT_ADDR(2), cnt_rds(5));
    write_32b(RESULT_ADDR(3), cnt_rds(31));

    // 2) Overflow wake; counter 0 is not named
    cnt_wr(3, CNT3_OVF_VAL);
    cnt_wr(0, CNT0_VAL_NEW);
    write_32b(RESULT_ADDR(4), cnt_wfx_s(0, BIT(3) | BIT(5), 0));
    write_32b(RESULT_ADDR(5), cnt_rds(3));
    write_32b(RESULT_ADDR(6), cnt_rds(0));
    write_32b(RESULT_ADDR(7), cnt_wfx_s(0, BIT(3), 0));

    // 3) MemGuard reload: counter 7 turns pending, counter 10 reloads with the overflow bit
    write_32b(IBEX_STAGE_FLAG, 1);
    // Counter 9 is snapshot only, counter 3 is not named
    write_32b(RESULT_ADDR(8), cnt_wfx_s(BIT(7), BIT(10), BIT(9)));
    write_32b(RESULT_ADDR(9), cnt_rds(7));
    write_32b(RESULT_ADDR(10), cnt_rds(9));
    write_32b(RESULT_ADDR(11), cnt_rds(10));
    write_32b(RESULT_ADDR(12), cnt_rds(3));
    // Counter 9 was not waited on: still pending
    write_32b(RESULT_ADDR(13), cnt_wfx_s(BIT(9), 0, 0));
    // Counter 7 was: no longer pending
    cnt_wr(4, OVERFLOW_MASK);
    write_32b(RESULT_ADDR(14), cnt_wfx_s(BIT(7), BIT(4), 0));

    // 4) Live counter
    write_32b(IBEX_STAGE_FLAG, 2);
    while(read_32b(CORE0_GO_FLAG) != 1);

    cnt_wr(CNT_LIVE, OVERFLOW_MASK - LIVE_TO_OVF);
    write_32b(RESULT_ADDR(15), cnt_wfx_s(0, BIT(CNT_LIVE), 0));
    write_32b(RESULT_ADDR(16), cnt_rds(CNT_LIVE));
    write_32b(RESULT_ADDR(17), cnt_rd(CNT_LIVE));

    cnt_wr(CNT_LIVE, 0);
    cnt_wfx_s(BIT(CNT_LIVE), 0, 0);
    uint32_t prev = cnt_rds(CNT_LIVE);
    uint32_t good = 0;
    for(int i = 0; i < LIVE_WAKES; i++){
        uint32_t woke = cnt_wfx_s(BIT(CNT_LIVE), 0, 0);
        uint32_t snap = cnt_rds(CNT_LIVE);
        if(woke == BIT(CNT_LIVE) && snap > prev)
            good++;
        prev = snap;
    }
    write_32b(RESULT_ADDR(18), good);
    write_32b(RESULT_ADDR(19), prev);

    // 5) Dense counter: wfo + cnt.snap
    uint32_t over_min = 0xFFFFFFFF, over_max = 0;
    for(int i = 0; i < DENSE_TRIALS; i++){
        cnt_wr(CNT_DENSE, OVERFLOW_MASK - DENSE_TO_OVF);
        cnt_wfo(BIT(CNT_DENSE));
        cnt_snap(BIT(CNT_DENSE));
        uint32_t over = cnt_rds(CNT_DENSE) - OVERFLOW_MASK;
        if(over < over_min) over_min = over;
        if(over > over_max) over_max = over;
    }
    write_32b(RESULT_ADDR(20), over_min);
    write_32b(RESULT_ADDR(21), over_max);

    // wfx.s
    uint32_t exact = 0, gap_min = 0xFFFFFFFF;
    for(int i = 0; i < DENSE_TRIALS; i++){
        cnt_wr(CNT_DENSE, OVERFLOW_MASK - DENSE_TO_OVF);
        uint32_t woke = cnt_wfx_s(0, BIT(CNT_DENSE), 0);
        uint32_t now  = cnt_rd(CNT_DENSE);
        uint32_t snap = cnt_rds(CNT_DENSE);
        if(woke == BIT(CNT_DENSE) && snap == OVERFLOW_MASK)
            exact++;
        if(now - snap < gap_min) gap_min = now - snap;
    }
    write_32b(RESULT_ADDR(22), exact);
    write_32b(RESULT_ADDR(23), gap_min);

    // Pending wakes
    cnt_wr(CNT_DENSE, 0);
    cnt_wfx_s(BIT(CNT_DENSE), 0, 0);
    prev = cnt_rds(CNT_DENSE);
    good = 0;
    for(int i = 0; i < DENSE_TRIALS; i++){
        uint32_t woke = cnt_wfx_s(BIT(CNT_DENSE), 0, 0);
        uint32_t snap = cnt_rds(CNT_DENSE);
        if(woke == BIT(CNT_DENSE) && snap > prev)
            good++;
        prev = snap;
    }
    write_32b(RESULT_ADDR(24), good);

    // 6) Host stall: snapshot[21] holds the old value, the wfx.s below never wakes
    cnt_wr(CNT_STALL, CNT21_VAL_SNAP);
    cnt_snap(BIT(CNT_STALL));
    cnt_wr(CNT_STALL, CNT21_VAL_NEW);
    // The reload of step 3 left counter 20 pending: clear it
    cnt_wr(CNT_IDLE, 0);
    cnt_wr(CNT_IDLE2, 0);
    cnt_wfx_s(BIT(CNT_IDLE), 0, 0);
    write_32b(IBEX_STAGE_FLAG, 4);
    // Waits for counter 20 pending or counter 22 overflowed; would snapshot counter 21
    cnt_wfx_s(BIT(CNT_IDLE), BIT(CNT_IDLE2), BIT(CNT_STALL));
    // Not reached
    write_32b(RESULT_ADDR(25), 1);
    while (1);
    return 0;
}
