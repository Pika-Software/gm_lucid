#pragma once
#include <stddef.h>
#include <stdint.h>

// The jobs are used twice: in `crypto.wasm` with the runtime of dw_libc.c, and in lucid ( DW_NATIVE ) with src/core/crypto.cpp.
// A job trusts its lengths. The sandbox makes that harmless in WebAssembly, lucid checks them before the call.
#ifdef DW_NATIVE
#define DW_EXPORT( name )
#else
#define DW_EXPORT( name ) __attribute__(( export_name( name ) ))
#endif

// The status of a job that `dw_stopped` ended, no error code of Argon2.
#define DW_STOPPED -100

// Memory of the job, wiped and given back after it, `0` when the memory is out.
void *dw_alloc( size_t size );

// Whether the job has to end: long jobs ask between their steps.
int dw_stopped( void );

// Allocates the output buffer of the job, `0` when the memory is out.
uint8_t *dw_output( uint32_t size );

// Cuts the output of the job to `size` bytes, the rest of the buffer is wiped.
void dw_output_shrink( uint32_t size );
