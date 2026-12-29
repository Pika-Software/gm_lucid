// X25519 ( RFC 7748 ) and Ed25519 ( RFC 8032 ) for the Dreamwork `crypto` worklet, from Monocypher.
// Every job reads its input from the buffer `prepare` returned and leaves the result in the output buffer, the status is 0 on success.
#include <stddef.h>
#include <stdint.h>
#include "monocypher.h"
#include "monocypher-ed25519.h"
#include "dw_common.h"

// secret ( 32 bytes ) -> public key ( 32 bytes )
__attribute__(( export_name( "x25519_public" ) ))
int x25519_public( const uint8_t *input ) {
    uint8_t *out = dw_output( 32 );
    if ( out == 0 ) return -22;
    uint8_t secret[ 32 ];
    for ( int i = 0; i < 32; i++ ) secret[ i ] = input[ i ];
    crypto_x25519_public_key( out, secret );
    crypto_wipe( secret, 32 );
    return 0;
}

// secret ( 32 ) | public key ( 32 ) -> shared secret ( 32 ), status -1 when the result is all zero ( a point of a small order, RFC 7748 6.1 )
__attribute__(( export_name( "x25519_shared" ) ))
int x25519_shared( const uint8_t *input ) {
    uint8_t *out = dw_output( 32 );
    if ( out == 0 ) return -22;
    uint8_t secret[ 32 ];
    for ( int i = 0; i < 32; i++ ) secret[ i ] = input[ i ];
    crypto_x25519( out, secret, input + 32 );
    crypto_wipe( secret, 32 );
    uint8_t any = 0;
    for ( int i = 0; i < 32; i++ ) any |= out[ i ];
    if ( any == 0 ) return -1;
    return 0;
}

// seed ( 32 bytes ) -> public key ( 32 bytes )
__attribute__(( export_name( "ed25519_public" ) ))
int ed25519_public( const uint8_t *input ) {
    uint8_t *out = dw_output( 32 );
    if ( out == 0 ) return -22;
    uint8_t seed[ 32 ], secret[ 64 ];
    for ( int i = 0; i < 32; i++ ) seed[ i ] = input[ i ];
    crypto_ed25519_key_pair( secret, out, seed ); // wipes the seed
    crypto_wipe( secret, 64 );
    return 0;
}

// seed ( 32 ) | message ( message_len ) -> signature ( 64 bytes )
__attribute__(( export_name( "ed25519_sign" ) ))
int ed25519_sign( const uint8_t *input, uint32_t message_len ) {
    uint8_t *out = dw_output( 64 );
    if ( out == 0 ) return -22;
    uint8_t seed[ 32 ], secret[ 64 ], public_key[ 32 ];
    for ( int i = 0; i < 32; i++ ) seed[ i ] = input[ i ];
    crypto_ed25519_key_pair( secret, public_key, seed );
    crypto_ed25519_sign( out, secret, input + 32, message_len );
    crypto_wipe( secret, 64 );
    return 0;
}

// The 8 points of a small order ( the identity, the point of order 2, two of order 4 and four of order 8 ) in the canonical encoding.
static const uint8_t small_order[ 8 ][ 32 ] = {
    { 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80 },
    { 0x01 },
    { 0x26, 0xe8, 0x95, 0x8f, 0xc2, 0xb2, 0x27, 0xb0, 0x45, 0xc3, 0xf4, 0x89, 0xf2, 0xef, 0x98, 0xf0,
      0xd5, 0xdf, 0xac, 0x05, 0xd3, 0xc6, 0x33, 0x39, 0xb1, 0x38, 0x02, 0x88, 0x6d, 0x53, 0xfc, 0x05 },
    { 0x26, 0xe8, 0x95, 0x8f, 0xc2, 0xb2, 0x27, 0xb0, 0x45, 0xc3, 0xf4, 0x89, 0xf2, 0xef, 0x98, 0xf0,
      0xd5, 0xdf, 0xac, 0x05, 0xd3, 0xc6, 0x33, 0x39, 0xb1, 0x38, 0x02, 0x88, 0x6d, 0x53, 0xfc, 0x85 },
    { 0xc7, 0x17, 0x6a, 0x70, 0x3d, 0x4d, 0xd8, 0x4f, 0xba, 0x3c, 0x0b, 0x76, 0x0d, 0x10, 0x67, 0x0f,
      0x2a, 0x20, 0x53, 0xfa, 0x2c, 0x39, 0xcc, 0xc6, 0x4e, 0xc7, 0xfd, 0x77, 0x92, 0xac, 0x03, 0x7a },
    { 0xc7, 0x17, 0x6a, 0x70, 0x3d, 0x4d, 0xd8, 0x4f, 0xba, 0x3c, 0x0b, 0x76, 0x0d, 0x10, 0x67, 0x0f,
      0x2a, 0x20, 0x53, 0xfa, 0x2c, 0x39, 0xcc, 0xc6, 0x4e, 0xc7, 0xfd, 0x77, 0x92, 0xac, 0x03, 0xfa },
    { 0xec, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
      0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x7f }
};

// Whether the encoding is not accepted for a public key or the `R` of a signature: a small order point, `y` not below 2^255 - 19,
// or the sign of `x` set for `x = 0` ( RFC 8032 5.1.3 ). Monocypher allows these, a verifier that is strict about them is the safer one.
static int bad_point( const uint8_t *point ) {
    for ( int k = 0; k < 8; k++ ) {
        uint8_t diff = 0;
        for ( int i = 0; i < 32; i++ ) diff |= point[ i ] ^ small_order[ k ][ i ];
        if ( diff == 0 ) return 1;
    }

    // y = point with the sign bit cleared
    uint8_t high = point[ 31 ] & 0x7f;
    int sign = point[ 31 ] >> 7;

    // y >= p: ( y[31] == 0x7f ) and ( y[1..30] == 0xff ) and ( y[0] >= 0xed )
    int all_ff = high == 0x7f;
    for ( int i = 1; i < 31; i++ ) if ( point[ i ] != 0xff ) all_ff = 0;
    if ( all_ff && point[ 0 ] >= 0xed ) return 1;

    // x = 0 for y = 1 and y = p - 1, with the sign bit set it is not canonical
    if ( sign ) {
        int one = point[ 0 ] == 1 && high == 0;
        for ( int i = 1; i < 31; i++ ) if ( point[ i ] != 0 ) one = 0;
        int minus_one = point[ 0 ] == 0xec && all_ff;
        if ( one || minus_one ) return 1;
    }

    return 0;
}

// public key ( 32 ) | signature ( 64 ) | message ( message_len ) -> status 0 for a valid signature, -1 for an invalid one
__attribute__(( export_name( "ed25519_verify" ) ))
int ed25519_verify( const uint8_t *input, uint32_t message_len ) {
    if ( bad_point( input ) || bad_point( input + 32 ) ) return -1;
    return crypto_ed25519_check( input + 32, input, input + 96, message_len ) == 0 ? 0 : -1;
}
