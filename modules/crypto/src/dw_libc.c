// Freestanding wasm32 runtime of the Dreamwork `crypto` worklet: a bump arena ( reset and wiped by `prepare` ) and the few libc functions the C code needs.
#include <stddef.h>
#include <stdint.h>
#include "dw_common.h"

// ---- minimal libc -----------------------------------------------------------
extern unsigned char __heap_base;
static size_t heap_top = 0;

static size_t align_up( size_t value ) { return ( value + 15 ) & ~(size_t)15; }

void *malloc( size_t size ) {
    if ( heap_top == 0 ) heap_top = align_up( (size_t)&__heap_base );
    size_t start = heap_top, end = start + align_up( size );
    if ( end < start ) return 0;
    size_t have = (size_t)__builtin_wasm_memory_size( 0 ) * 65536;
    if ( end > have ) {
        size_t pages = ( end - have + 65535 ) / 65536;
        if ( __builtin_wasm_memory_grow( 0, pages ) == (size_t)-1 ) return 0;
    }
    heap_top = end;
    return (void *)start;
}
void *dw_alloc( size_t size ) { return malloc( size ); }
int dw_stopped( void ) { return 0; } // the worklet closes the whole instance
void free( void *ptr ) { (void)ptr; } // the arena is reset by `prepare`

void *memcpy( void *dest, const void *src, size_t n ) { return __builtin_memcpy( dest, src, n ); }
void *memmove( void *dest, const void *src, size_t n ) { return __builtin_memmove( dest, src, n ); }
void *memset( void *dest, int c, size_t n ) { return __builtin_memset( dest, c, n ); }
int memcmp( const void *a, const void *b, size_t n ) {
    const unsigned char *x = a, *y = b;
    for ( size_t i = 0; i < n; i++ ) if ( x[ i ] != y[ i ] ) return x[ i ] - y[ i ];
    return 0;
}
size_t strlen( const char *s ) { size_t n = 0; while ( s[ n ] ) n++; return n; }

// ---- worklet ABI ----------------------------------------------------------------
static uint8_t *output = 0;
static uint32_t output_size = 0;

// Resets and wipes the arena, returns the input buffer of the next job.
__attribute__(( export_name( "prepare" ) ))
uint8_t *prepare( uint32_t size ) {
    // wipe what the last job left behind before the arena is reused
    if ( heap_top != 0 ) memset( (void *)align_up( (size_t)&__heap_base ), 0, heap_top - align_up( (size_t)&__heap_base ) );
    heap_top = 0;
    output = 0;
    output_size = 0;
    return malloc( size == 0 ? 1 : size );
}

// Allocates the output of the job.
uint8_t *dw_output( uint32_t size ) {
    output = malloc( size == 0 ? 1 : size );
    output_size = output == 0 ? 0 : size;
    return output;
}

void dw_output_shrink( uint32_t size ) {
    if ( size >= output_size ) return;
    for ( uint32_t i = size; i < output_size; i++ ) output[ i ] = 0;
    output_size = size;
}

__attribute__(( export_name( "output_ptr" ) )) uint8_t *output_ptr( void ) { return output; }
__attribute__(( export_name( "output_len" ) )) uint32_t output_len( void ) { return output_size; }
