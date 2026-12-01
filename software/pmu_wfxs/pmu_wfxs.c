/*
APMU wfx.s test: wfx.s rd, rs1, rs2 on the Ibex waits for pending or overflowed counters, snapshots the counters
it names in the wake cycle and returns the counters that woke it. Per counter {rs1 bit, rs2 bit}: 00 ignore,
01 snapshot only, 10 wait for overflow, 11 wait for pending (cnt_wfx_s(pend, ovf, snap) in pmu_hw_desc.h).
  1) No wait     - nothing to wait on: returns 0 at once, snapshots the named counters only.
  2) Overflow    - wake on an idle counter with the overflow bit; a counter not named keeps its snapshot;
                   overflow is level-sensitive.
  3) Reload      - a MemGuard reload wakes on pending and overflow together; the snapshots are the reloaded
                   values, also of a snapshot-only counter; only the counters waited on for pending are cleared.
  4) Live        - Core 0 makes LLC read requests. The snapshot of an overflow wake is exactly 0x4000_0000; every
                   pending wake has a larger snapshot than the one before.
  5) Dense       - Core 0's I-cache accesses, about one a cycle. wfo + cnt.snap overshoots 0x4000_0000; wfx.s is
                   exact every time, while cnt.rd after the wake is already ahead of the snapshot.
  6) Host stall  - Core 0 stalls the Ibex inside a wfx.s that never wakes, then releases it. The Ibex restarts:
                   the cancelled wfx.s took no snapshot and wfx.s still works.
Core 0 loads and starts the Ibex firmware (pmu_firmware/), then checks the values it writes to the DSPM.

The test depends on pmu_defines.h and pmu_hw_desc.h, which can be found in the inc/pmu directory.
*/

#include <stdio.h>
#include <stdint.h>
#include "pmu_defines.h"
#include "encoding.h"

#define read_32b(addr)       (*(volatile uint32_t *)(uintptr_t)(addr))
#define write_32b(addr, val) (*(volatile uint32_t *)(uintptr_t)(addr) = (val))

// DSPM mailbox (must match pmu_firmware/main.c)
#define IBEX_STAGE_FLAG   (DSPM_BASE_ADDR + 0x10UL)   // 1 = wants a MemGuard period, 2 = wants live events,
                                                      // 4 = inside the wfx.s to stall, 5 = done
#define CORE0_GO_FLAG     (DSPM_BASE_ADDR + 0x14UL)   // 1 = period off, live events running
#define RESTART_FLAG      (DSPM_BASE_ADDR + 0x18UL)   // 1 = Core 0 stalled the Ibex: this boot is the restart
#define RESULT_ADDR(r)    (DSPM_BASE_ADDR + 0x100UL + 4 * (r))
#define FW_DATA_ADDR      (DSPM_BASE_ADDR + 0x200UL)  // pmu_firmware/linker.ld

// Test values (must match pmu_firmware/main.c)
#define CNT0_VAL       0x01234567
#define CNT5_VAL       0x05555555
#define CNT31_VAL      0x3ABCDEF1
#define CNT3_OVF_VAL   0x40000123
#define CNT0_VAL_NEW   0x00C0FFEE
#define CNT_LIVE       12
#define LIVE_WAKES     8
#define CNT_DENSE      13
#define DENSE_TRIALS   16
#define CNT_STALL      21
#define CNT21_VAL_SNAP 0x02111111
#define CNT21_VAL_NEW  0x02222222

// Reload values
#define CNT7_BUDGET    0x00000777
#define CNT9_BUDGET    0x00000999
#define CNT10_BUDGET   0x40000010

#define BIT(n) (1u << (n))

// Long enough for the Ibex to finish step 3 before the next reload
#define PERIOD      0x4000
#define TIMEOUT     200000

// Twice the L1 D$: a walk over it misses on every line
#define WALK_BYTES  (32 * 1024)
#define LINE_BYTES  16
static volatile uint8_t walk_buf[WALK_BYTES];

extern unsigned char _binary_text_section_bin_start[];
extern unsigned char _binary_text_section_bin_end[];
extern unsigned char _binary_data_rodata_bss_bin_start[];
extern unsigned char _binary_data_rodata_bss_bin_end[];

static uint32_t err = 0;

static void check(const char *label, uint32_t slot, uint32_t expected){
    uint32_t got = read_32b(RESULT_ADDR(slot));
    printf("[CORE0] %s. Got: 0x%08x, Expected: 0x%08x\n", label, got, expected);
    if(got != expected)
        err++;
}

static int wait_stage(uint32_t stage){
    uint32_t timeout = TIMEOUT;
    while(read_32b(IBEX_STAGE_FLAG) != stage && --timeout);
    if(!timeout){
        printf("[CORE0] Ibex stuck (stage flag %u, waiting for %u)\n", read_32b(IBEX_STAGE_FLAG), stage);
        err++;
    }
    return timeout != 0;
}

void thread_entry(int cid, int nc){
}

int main(void){
    uint32_t mhartid = read_csr(mhartid);

    if(mhartid != 0) {
        /* Other cores: park */
        while (1)
            asm volatile("wfi");
    }

    // Hold the Ibex and load its firmware (word stores: the SPMs lose byte stores)
    printf("[CORE0] Loading Ibex firmware...\n");
    uint32_t text_size = _binary_text_section_bin_end - _binary_text_section_bin_start;
    uint32_t data_size = _binary_data_rodata_bss_bin_end - _binary_data_rodata_bss_bin_start;

    write_32b(PMC_STATUS_ADDR, 1);
    asm volatile("fence iorw, iorw" ::: "memory");

    for(uint32_t i = 0; i < 0x200; i += 4)
        write_32b(DSPM_BASE_ADDR + i, 0);
    for(uint32_t i = 0; i < (text_size + 3) / 4; i++)
        write_32b(ISPM_BASE_ADDR + 4 * i, ((uint32_t *)_binary_text_section_bin_start)[i]);
    for(uint32_t i = 0; i < (data_size + 3) / 4; i++)
        write_32b(FW_DATA_ADDR + 4 * i, ((uint32_t *)_binary_data_rodata_bss_bin_start)[i]);

    // Configure the APMU counters
    printf("[CORE0] Configuring APMU counters...\n");
    // No MemGuard period yet: the counters are not reloaded.
    write_32b(PERIOD_ADDR_LO, 0);
    write_32b(PERIOD_ADDR_HI, 0);
    // All counters off and cleared.
    for(int n = 0; n < NUM_COUNTER; n++){
        write_32b(EVENT_SEL_ADDR(n), 0);
        write_32b(EVENT_INFO_ADDR(n), 0);
        write_32b(INIT_BUDGET_ADDR(n), 0);
        write_32b(COUNTER_ADDR(n), 0);
    }
    write_32b(INIT_BUDGET_ADDR(7), CNT7_BUDGET);
    write_32b(INIT_BUDGET_ADDR(9), CNT9_BUDGET);
    write_32b(INIT_BUDGET_ADDR(10), CNT10_BUDGET);
    // Live counter: Core 0's LLC read requests
    write_32b(EVENT_SEL_ADDR(CNT_LIVE), LLC_RD_REQ_CORE(0));
    // Dense counter: Core 0's I-cache accesses, EVU slot 0
    write_32b(EVU_EVENT_ID(0, 3), EVU_DISABLED);
    write_32b(EVU_EVENT_ID(0, 2), EVU_DISABLED);
    write_32b(EVU_EVENT_ID(0, 1), EVU_DISABLED);
    write_32b(EVU_EVENT_ID(0, 0), EVU_EVENT_L1_ICACHE_ACCESS);
    write_32b(EVENT_SEL_ADDR(CNT_DENSE), EVU_SLOT_SEL(0, 0));
    asm volatile("fence iorw, iorw" ::: "memory");

    // Start the Ibex
    printf("[CORE0] Starting Ibex (text=%u, data=%u bytes)...\n", text_size, data_size);
    write_32b(PMC_BOOT_ADDR, ISPM_BASE_ADDR);
    write_32b(PMC_STATUS_ADDR, 0);
    asm volatile("fence iorw, iorw" ::: "memory");

    // Steps 1 and 2 done, the Ibex waits in wfx.s: start the MemGuard period
    int ok = wait_stage(1);
    if(ok){
        write_32b(PERIOD_ADDR_LO, PERIOD);
        ok = wait_stage(2);
    }
    // Step 3 done: period off, then live events until the Ibex finishes
    write_32b(PERIOD_ADDR_LO, 0);
    asm volatile("fence iorw, iorw" ::: "memory");
    if(ok){
        write_32b(CORE0_GO_FLAG, 1);
        uint32_t timeout = TIMEOUT;
        uint32_t sum = 0;
        uint32_t i = 0;
        while(read_32b(IBEX_STAGE_FLAG) != 4 && --timeout){
            for(int k = 0; k < 16; k++){
                sum += walk_buf[i];
                i = (i + LINE_BYTES) % WALK_BYTES;
            }
        }
        if(!timeout){
            printf("[CORE0] Ibex stuck (stage flag %u, waiting for 4)\n", read_32b(IBEX_STAGE_FLAG));
            err++;
            ok = 0;
        }
        (void)sum;
    }

    // Steps 4 and 5 done, the Ibex is inside a wfx.s that never wakes: stall it, then let it restart
    uint32_t stalled_stage = 0;
    if(ok){
        for(volatile int d = 0; d < 200; d++);
        write_32b(RESTART_FLAG, 1);
        write_32b(PMC_STATUS_ADDR, 1);
        asm volatile("fence iorw, iorw" ::: "memory");
        for(volatile int d = 0; d < 200; d++);
        stalled_stage = read_32b(IBEX_STAGE_FLAG);
        write_32b(PMC_STATUS_ADDR, 0);
        asm volatile("fence iorw, iorw" ::: "memory");
        ok = wait_stage(5);
    }

    // Halt the Ibex
    write_32b(PMC_STATUS_ADDR, 1);

    if(ok){
        check("1) no wait, snap {0,5}: returns", 0, 0);
        check("1) no wait, snap {0,5}: rds 0", 1, CNT0_VAL);
        check("1) no wait, snap {0,5}: rds 5", 2, CNT5_VAL);
        check("1) no wait, snap {0,5}: rds 31, not named", 3, 0);
        check("2) overflow {3,5}: returns", 4, BIT(3));
        check("2) overflow {3,5}: rds 3", 5, CNT3_OVF_VAL);
        check("2) overflow {3,5}: rds 0, not named", 6, CNT0_VAL);
        check("2) overflow {3} again: returns", 7, BIT(3));
        check("3) reload, pending {7} overflow {10} snap {9}: returns", 8, BIT(7) | BIT(10));
        check("3) reload: rds 7", 9, CNT7_BUDGET);
        check("3) reload: rds 9", 10, CNT9_BUDGET);
        check("3) reload: rds 10", 11, CNT10_BUDGET);
        check("3) reload: rds 3, not named", 12, CNT3_OVF_VAL);
        check("3) pending {9}, not cleared by the snapshot: returns", 13, BIT(9));
        check("3) pending {7} overflow {4}, 7 cleared: returns", 14, BIT(4));
        check("4) live overflow: returns", 15, BIT(CNT_LIVE));
        check("4) live overflow: rds, exact", 16, OVERFLOW_MASK);
        printf("[CORE0] 4) live overflow: cnt.rd after the wake. Got: 0x%08x\n", read_32b(RESULT_ADDR(17)));
        check("4) live pending: wakes with a larger snapshot", 18, LIVE_WAKES);
        printf("[CORE0] 4) live pending: last snapshot. Got: 0x%08x\n", read_32b(RESULT_ADDR(19)));
        uint32_t over_max = read_32b(RESULT_ADDR(21));
        printf("[CORE0] 5) dense, wfo + cnt.snap: events past the overflow. Min: %u, Max: %u, Expected: Max > 0\n",
               read_32b(RESULT_ADDR(20)), over_max);
        if(over_max == 0)
            err++;
        check("5) dense, wfx.s: exact snapshots", 22, DENSE_TRIALS);
        uint32_t gap_min = read_32b(RESULT_ADDR(23));
        printf("[CORE0] 5) dense, wfx.s: cnt.rd after the wake minus the snapshot. Min: %u, Expected: > 0\n", gap_min);
        if(gap_min == 0)
            err++;
        check("5) dense pending: wakes with a larger snapshot", 24, DENSE_TRIALS);
        printf("[CORE0] 6) stall: stage flag while stalled. Got: %u, Expected: 4\n", stalled_stage);
        if(stalled_stage != 4)
            err++;
        check("6) stall: the wfx.s did not return", 25, 0);
        check("6) restart: rds 21, no snapshot by the cancelled wfx.s", 26, CNT21_VAL_SNAP);
        check("6) restart: cnt.rd 21", 27, CNT21_VAL_NEW);
        check("6) restart: wfx.s snap {21} returns", 28, 0);
        check("6) restart: rds 21, new snapshot", 29, CNT21_VAL_NEW);
    }

    if(err)
        printf("[CORE0] FAIL\n");
    else
        printf("[CORE0] PASS\n");
    return err;
}
