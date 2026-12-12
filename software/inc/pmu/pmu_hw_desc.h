// APMU Ibex counter instructions (custom opcode 0x07) for the Ibex firmware.
// Include with -I$(SW_HOME)/inc/pmu. Addresses are in pmu_defines.h.
//
//   function           instruction  funct7 funct3  operation
//   cnt_rd(idx)        cnt.rd       0x00   000     return counter[idx]
//   cnt_rds(idx)       cnt.rds      0x01   000     return snapshot[idx]
//   cnt_wr(idx, val)   cnt.wr       -      001     counter[idx] = val
//   cnt_wfp(mask)      wfp          0x00   010     stall until a counter in mask is pending, return those counters
//   cnt_wfo(mask)      wfo          0x01   010     stall until a counter in mask overflows, return those counters
//   cnt_snap(mask)     cnt.snap     0x00   011     snapshot[j] = counter[j] for every bit j in mask, in one cycle
//   cnt_wfx_s(p, o, s) wfx.s        0x02   010     stall until a counter in p is pending or a counter in o overflows;
//                                                  in the wake cycle snapshot the counters in p, o and s and clear
//                                                  the pending bits in p; return the counters of p and o that woke
//                                                  the core. p = o = 0 snapshots s and returns 0 at once
//
// wfx.s rd, rs1, rs2, per counter {rs1 bit, rs2 bit}: 00 ignore, 01 snapshot only, 10 wait for overflow,
// 11 wait for pending. cnt_wfx_s builds the two masks; a counter in both p and o waits for pending.
//
// cnt_rd and cnt_rds return bits 30:0. An index >= NUM_COUNTER reads 0 and writes nothing.
// The snapshot registers are only reachable by the Ibex and are cleared on reset.
//
// clang with -march=..._xapmu uses the __builtin_riscv_apmu_* builtins; other compilers use .insn asm.
// Define PMU_NO_BUILTINS to force the .insn path.
#ifndef PMU_HW_DESC_H
#define PMU_HW_DESC_H
#include <stdint.h>

#if defined(__clang__) && defined(__riscv_xapmu) && !defined(PMU_NO_BUILTINS)
#define PMU_USE_BUILTINS 1
#else
#define PMU_USE_BUILTINS 0
#endif

static inline uint32_t cnt_rd(uint32_t idx) {
#if PMU_USE_BUILTINS
  return __builtin_riscv_apmu_cnt_rd(idx);
#else
  uint32_t v;
  __asm__ volatile(".insn r 0x07, 0, 0, %0, %1, x0" : "=r"(v) : "r"(idx));
  return v;
#endif
}

static inline void cnt_wr(uint32_t idx, uint32_t value) {
#if PMU_USE_BUILTINS
  __builtin_riscv_apmu_cnt_wr(idx, value);
#else
  __asm__ volatile(".insn s 0x07, 1, %1, 0(%0)" : : "r"(idx), "r"(value) : "memory");
#endif
}

static inline uint32_t cnt_rds(uint32_t idx) {
#if PMU_USE_BUILTINS
  return __builtin_riscv_apmu_cnt_rds(idx);
#else
  uint32_t v;
  __asm__ volatile(".insn r 0x07, 0, 1, %0, %1, x0" : "=r"(v) : "r"(idx));
  return v;
#endif
}

static inline void cnt_snap(uint32_t mask) {
#if PMU_USE_BUILTINS
  __builtin_riscv_apmu_cnt_snap(mask);
#else
  __asm__ volatile(".insn r 0x07, 3, 0, x0, %0, x0" : : "r"(mask) : "memory");
#endif
}

static inline uint32_t cnt_wfp(uint32_t mask) {
#if PMU_USE_BUILTINS
  return __builtin_riscv_apmu_wfp(mask);
#else
  uint32_t woke;
  __asm__ volatile(".insn r 0x07, 2, 0, %0, %1, x0" : "=r"(woke) : "r"(mask));
  return woke;
#endif
}

static inline uint32_t cnt_wfo(uint32_t mask) {
#if PMU_USE_BUILTINS
  return __builtin_riscv_apmu_wfo(mask);
#else
  uint32_t woke;
  __asm__ volatile(".insn r 0x07, 2, 1, %0, %1, x0" : "=r"(woke) : "r"(mask));
  return woke;
#endif
}

static inline uint32_t cnt_wfx_s(uint32_t pend_mask, uint32_t ovf_mask, uint32_t snap_mask) {
  uint32_t wait = pend_mask | ovf_mask;
  uint32_t sel  = pend_mask | (snap_mask & ~ovf_mask);
#if PMU_USE_BUILTINS
  return __builtin_riscv_apmu_wfx_s(wait, sel);
#else
  uint32_t woke;
  __asm__ volatile(".insn r 0x07, 2, 2, %0, %1, %2" : "=r"(woke) : "r"(wait), "r"(sel) : "memory");
  return woke;
#endif
}

#endif
