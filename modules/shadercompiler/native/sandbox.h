#ifndef SANDBOX_H
#define SANDBOX_H

/* Included by the C code of wasm2c in place of its own FUNC_PROLOGUE. */

#include <stdint.h>

extern _Thread_local uintptr_t sandbox_stack_floor;
extern _Thread_local uint32_t sandbox_ticks;
void sandbox_check(void);

/* 100 nested ifs are many minutes of work for ps_2_0. Loops without a call are short. */
static inline __attribute__((always_inline)) void sandbox_enter(void) {
  if (__builtin_expect((uintptr_t)__builtin_frame_address(0) < sandbox_stack_floor || !(++sandbox_ticks % 65536), 0))
    sandbox_check();
}

#endif
