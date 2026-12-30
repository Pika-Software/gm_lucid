// scrypt ( RFC 7914 ) for the Dreamwork `crypto` worklet: PBKDF2-HMAC-SHA256 from BearSSL around the Salsa20/8 BlockMix and ROMix.
// Input: password ( pwd_len ) | salt ( salt_len ) -> the derived key ( out_len bytes ), the status is 0 on success.
#include <stddef.h>
#include <stdint.h>
#include "bearssl.h"
#include "dw_common.h"

#define DW_BAD_INPUT -3
#define DW_OUT_OF_MEMORY -22

static void wipe( void *pointer, size_t size ) {
    volatile uint8_t *bytes = pointer;
    for ( size_t i = 0; i < size; i++ ) bytes[ i ] = 0;
}

static uint32_t rotl( uint32_t value, int bits ) { return ( value << bits ) | ( value >> ( 32 - bits ) ); }

// Salsa20/8 core, RFC 7914 section 3: B = B + salsa8( B ), 16 words in little endian ( like every platform of ours )
static void salsa20_8( uint32_t b[ 16 ] ) {
    uint32_t x[ 16 ];
    for ( int i = 0; i < 16; i++ ) x[ i ] = b[ i ];

    for ( int i = 0; i < 8; i += 2 ) {
        x[  4 ] ^= rotl( x[  0 ] + x[ 12 ],  7 );  x[  8 ] ^= rotl( x[  4 ] + x[  0 ],  9 );
        x[ 12 ] ^= rotl( x[  8 ] + x[  4 ], 13 );  x[  0 ] ^= rotl( x[ 12 ] + x[  8 ], 18 );
        x[  9 ] ^= rotl( x[  5 ] + x[  1 ],  7 );  x[ 13 ] ^= rotl( x[  9 ] + x[  5 ],  9 );
        x[  1 ] ^= rotl( x[ 13 ] + x[  9 ], 13 );  x[  5 ] ^= rotl( x[  1 ] + x[ 13 ], 18 );
        x[ 14 ] ^= rotl( x[ 10 ] + x[  6 ],  7 );  x[  2 ] ^= rotl( x[ 14 ] + x[ 10 ],  9 );
        x[  6 ] ^= rotl( x[  2 ] + x[ 14 ], 13 );  x[ 10 ] ^= rotl( x[  6 ] + x[  2 ], 18 );
        x[  3 ] ^= rotl( x[ 15 ] + x[ 11 ],  7 );  x[  7 ] ^= rotl( x[  3 ] + x[ 15 ],  9 );
        x[ 11 ] ^= rotl( x[  7 ] + x[  3 ], 13 );  x[ 15 ] ^= rotl( x[ 11 ] + x[  7 ], 18 );

        x[  1 ] ^= rotl( x[  0 ] + x[  3 ],  7 );  x[  2 ] ^= rotl( x[  1 ] + x[  0 ],  9 );
        x[  3 ] ^= rotl( x[  2 ] + x[  1 ], 13 );  x[  0 ] ^= rotl( x[  3 ] + x[  2 ], 18 );
        x[  6 ] ^= rotl( x[  5 ] + x[  4 ],  7 );  x[  7 ] ^= rotl( x[  6 ] + x[  5 ],  9 );
        x[  4 ] ^= rotl( x[  7 ] + x[  6 ], 13 );  x[  5 ] ^= rotl( x[  4 ] + x[  7 ], 18 );
        x[ 11 ] ^= rotl( x[ 10 ] + x[  9 ],  7 );  x[  8 ] ^= rotl( x[ 11 ] + x[ 10 ],  9 );
        x[  9 ] ^= rotl( x[  8 ] + x[ 11 ], 13 );  x[ 10 ] ^= rotl( x[  9 ] + x[  8 ], 18 );
        x[ 12 ] ^= rotl( x[ 15 ] + x[ 14 ],  7 );  x[ 13 ] ^= rotl( x[ 12 ] + x[ 15 ],  9 );
        x[ 14 ] ^= rotl( x[ 13 ] + x[ 12 ], 13 );  x[ 15 ] ^= rotl( x[ 14 ] + x[ 13 ], 18 );
    }

    for ( int i = 0; i < 16; i++ ) b[ i ] += x[ i ];
}

// BlockMix, RFC 7914 section 4: b has 2r blocks of 16 words, y is a scratch of the same size
static void block_mix( uint32_t *b, uint32_t *y, uint32_t r ) {
    uint32_t x[ 16 ];
    for ( int i = 0; i < 16; i++ ) x[ i ] = b[ ( 2 * r - 1 ) * 16 + i ];

    for ( uint32_t i = 0; i < 2 * r; i++ ) {
        for ( int k = 0; k < 16; k++ ) x[ k ] ^= b[ i * 16 + k ];
        salsa20_8( x );
        uint32_t target = ( i & 1 ) ? ( r + i / 2 ) : ( i / 2 );
        for ( int k = 0; k < 16; k++ ) y[ target * 16 + k ] = x[ k ];
    }

    for ( uint32_t i = 0; i < 32 * r; i++ ) b[ i ] = y[ i ];
    wipe( x, sizeof x );
}

// ROMix, RFC 7914 section 5: b is 32r words, v is n * 32r words, y is a scratch of 32r words
// `0` if the job was stopped
static int ro_mix( uint32_t *b, uint32_t *v, uint32_t *y, uint32_t r, uint32_t n ) {
    uint32_t words = 32 * r;

    for ( uint32_t i = 0; i < n; i++ ) {
        if ( ( ( i & 255 ) == 0 || r >= 1024 ) && dw_stopped() ) return 0;
        for ( uint32_t k = 0; k < words; k++ ) v[ (size_t)i * words + k ] = b[ k ];
        block_mix( b, y, r );
    }

    for ( uint32_t i = 0; i < n; i++ ) {
        if ( ( ( i & 255 ) == 0 || r >= 1024 ) && dw_stopped() ) return 0;
        uint32_t j = b[ ( 2 * r - 1 ) * 16 ] & ( n - 1 ); // Integerify, n is a power of two
        const uint32_t *vj = v + (size_t)j * words;
        for ( uint32_t k = 0; k < words; k++ ) b[ k ] ^= vj[ k ];
        block_mix( b, y, r );
    }

    return 1;
}

// PBKDF2-HMAC-SHA256 with one iteration, the only form scrypt uses. `0` if the job was stopped
static int pbkdf2_sha256( const uint8_t *password, size_t password_len, const uint8_t *salt, size_t salt_len, uint8_t *out, size_t out_len ) {
    br_hmac_key_context key;
    br_hmac_key_init( &key, &br_sha256_vtable, password, password_len );

    uint32_t block = 1;
    for ( size_t done = 0; done < out_len; block++ ) {
        if ( ( ( block & 4095 ) == 1 || salt_len >= 65536 ) && dw_stopped() ) {
            wipe( &key, sizeof key );
            return 0;
        }

        br_hmac_context hmac;
        br_hmac_init( &hmac, &key, 0 );
        br_hmac_update( &hmac, salt, salt_len );
        uint8_t counter[ 4 ] = { (uint8_t)( block >> 24 ), (uint8_t)( block >> 16 ), (uint8_t)( block >> 8 ), (uint8_t)block };
        br_hmac_update( &hmac, counter, 4 );
        uint8_t mac[ 32 ];
        br_hmac_out( &hmac, mac );

        size_t take = out_len - done < 32 ? out_len - done : 32;
        for ( size_t i = 0; i < take; i++ ) out[ done + i ] = mac[ i ];
        done += take;
        wipe( mac, 32 );
        wipe( &hmac, sizeof hmac );
    }

    wipe( &key, sizeof key );
    return 1;
}

// password ( pwd_len ) | salt ( salt_len ) -> key ( out_len ), n is a power of two above 1, 128 * r * n bytes of memory, at most 1 GiB
DW_EXPORT( "scrypt" )
int scrypt_job( const uint8_t *input, uint32_t pwd_len, uint32_t salt_len, uint32_t n, uint32_t r, uint32_t p, uint32_t out_len ) {
    if ( n < 2 || ( n & ( n - 1 ) ) != 0 || r == 0 || p == 0 || out_len == 0 ) return DW_BAD_INPUT;
    if ( (uint64_t)r * p >= ( 1u << 30 ) ) return DW_BAD_INPUT;
    uint64_t block_bytes = 128ull * r;
    if ( block_bytes * n > ( 1ull << 30 ) || block_bytes * p > ( 1ull << 30 ) ) return DW_BAD_INPUT;

    uint8_t *out = dw_output( out_len );
    uint32_t *b = dw_alloc( (size_t)( block_bytes * p ) );
    uint32_t *v = dw_alloc( (size_t)( block_bytes * n ) );
    uint32_t *y = dw_alloc( (size_t)block_bytes );
    if ( out == 0 || b == 0 || v == 0 || y == 0 ) return DW_OUT_OF_MEMORY;

    if ( !pbkdf2_sha256( input, pwd_len, input + pwd_len, salt_len, (uint8_t *)b, (size_t)( block_bytes * p ) ) ) return DW_STOPPED;
    for ( uint32_t i = 0; i < p; i++ ) {
        if ( !ro_mix( b + (size_t)i * 32 * r, v, y, r, n ) ) return DW_STOPPED;
    }

    return pbkdf2_sha256( input, pwd_len, (const uint8_t *)b, (size_t)( block_bytes * p ), out, out_len ) ? 0 : DW_STOPPED;
}
