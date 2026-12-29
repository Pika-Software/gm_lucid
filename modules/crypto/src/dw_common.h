#pragma once
#include <stddef.h>
#include <stdint.h>

void *malloc( size_t size );
void free( void *ptr );

// Allocates the output buffer of the job in the arena, `output_ptr` and `output_len` return it, `0` when the memory is out.
uint8_t *dw_output( uint32_t size );

// Cuts the output of the job to `size` bytes, the rest of the buffer is wiped.
void dw_output_shrink( uint32_t size );
