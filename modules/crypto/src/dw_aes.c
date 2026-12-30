// AES-GCM and AES-CBC ( PKCS#7 ) for the Dreamwork `crypto` worklet, from BearSSL, in constant time.
// Every job reads its input from the buffer `prepare` returned and leaves the result in the output buffer, the status is 0 on success.
#include <stddef.h>
#include <stdint.h>
#include "bearssl.h"
#include "dw_common.h"

#define DW_BAD_KEY -2
#define DW_BAD_INPUT -3
#define DW_AUTH_FAILED -1
#define DW_OUT_OF_MEMORY -22

static void wipe( void *pointer, size_t size ) {
    volatile uint8_t *bytes = pointer;
    for ( size_t i = 0; i < size; i++ ) bytes[ i ] = 0;
}

// The instructions of the processor where it has them, else constant time code. WebAssembly has none.
#ifdef DW_NATIVE
static const br_block_ctr_class *ctr_class( void ) {
    const br_block_ctr_class *fast = br_aes_x86ni_ctr_get_vtable();
    return fast != 0 ? fast : &br_aes_ct64_ctr_vtable;
}
static const br_block_cbcenc_class *cbcenc_class( void ) {
    const br_block_cbcenc_class *fast = br_aes_x86ni_cbcenc_get_vtable();
    return fast != 0 ? fast : &br_aes_ct64_cbcenc_vtable;
}
static const br_block_cbcdec_class *cbcdec_class( void ) {
    const br_block_cbcdec_class *fast = br_aes_x86ni_cbcdec_get_vtable();
    return fast != 0 ? fast : &br_aes_ct64_cbcdec_vtable;
}
static br_ghash ghash( void ) {
    br_ghash fast = br_ghash_pclmul_get();
    return fast != 0 ? fast : br_ghash_ctmul64;
}
#else
static const br_block_ctr_class *ctr_class( void ) { return &br_aes_ct64_ctr_vtable; }
static const br_block_cbcenc_class *cbcenc_class( void ) { return &br_aes_ct64_cbcenc_vtable; }
static const br_block_cbcdec_class *cbcdec_class( void ) { return &br_aes_ct64_cbcdec_vtable; }
static br_ghash ghash( void ) { return br_ghash_ctmul64; }
#endif

static int valid_key_length( uint32_t key_len ) { return key_len == 16 || key_len == 24 || key_len == 32; }

// key ( key_len ) | iv ( iv_len ) | aad ( aad_len ) | plaintext ( data_len ) -> ciphertext ( data_len ) | tag ( 16 )
DW_EXPORT( "aes_gcm_encrypt" )
int aes_gcm_encrypt( const uint8_t *input, uint32_t key_len, uint32_t iv_len, uint32_t aad_len, uint32_t data_len ) {
    if ( !valid_key_length( key_len ) ) return DW_BAD_KEY;
    if ( iv_len == 0 ) return DW_BAD_INPUT;
    if ( data_len > 0xffffffffu - 16 ) return DW_BAD_INPUT;

    const uint8_t *key = input, *iv = key + key_len, *aad = iv + iv_len, *data = aad + aad_len;
    uint8_t *out = dw_output( data_len + 16 );
    if ( out == 0 ) return DW_OUT_OF_MEMORY;
    for ( uint32_t i = 0; i < data_len; i++ ) out[ i ] = data[ i ];

    br_aes_gen_ctr_keys ctr;
    br_gcm_context gcm;
    ctr_class()->init( &ctr.vtable, key, key_len );
    br_gcm_init( &gcm, &ctr.vtable, ghash() );
    br_gcm_reset( &gcm, iv, iv_len );
    br_gcm_aad_inject( &gcm, aad, aad_len );
    br_gcm_flip( &gcm );
    br_gcm_run( &gcm, 1, out, data_len );
    br_gcm_get_tag( &gcm, out + data_len );
    wipe( &ctr, sizeof ctr );
    wipe( &gcm, sizeof gcm );
    return 0;
}

// key ( key_len ) | iv ( iv_len ) | aad ( aad_len ) | ciphertext ( data_len ) | tag ( 16 ) -> plaintext ( data_len ), status -1 when the tag does not match
DW_EXPORT( "aes_gcm_decrypt" )
int aes_gcm_decrypt( const uint8_t *input, uint32_t key_len, uint32_t iv_len, uint32_t aad_len, uint32_t data_len ) {
    if ( !valid_key_length( key_len ) ) return DW_BAD_KEY;
    if ( iv_len == 0 ) return DW_BAD_INPUT;

    const uint8_t *key = input, *iv = key + key_len, *aad = iv + iv_len, *data = aad + aad_len, *tag = data + data_len;
    uint8_t *out = dw_output( data_len );
    if ( out == 0 ) return DW_OUT_OF_MEMORY;
    for ( uint32_t i = 0; i < data_len; i++ ) out[ i ] = data[ i ];

    br_aes_gen_ctr_keys ctr;
    br_gcm_context gcm;
    ctr_class()->init( &ctr.vtable, key, key_len );
    br_gcm_init( &gcm, &ctr.vtable, ghash() );
    br_gcm_reset( &gcm, iv, iv_len );
    br_gcm_aad_inject( &gcm, aad, aad_len );
    br_gcm_flip( &gcm );
    br_gcm_run( &gcm, 0, out, data_len );
    uint32_t ok = br_gcm_check_tag( &gcm, tag );
    wipe( &ctr, sizeof ctr );
    wipe( &gcm, sizeof gcm );

    if ( !ok ) {
        wipe( out, data_len ); // an unauthenticated plaintext is never returned
        return DW_AUTH_FAILED;
    }

    return 0;
}

// key ( key_len ) | iv ( 16 ) | plaintext ( data_len ) -> ciphertext, PKCS#7 padded ( 16 * ( data_len / 16 + 1 ) bytes )
DW_EXPORT( "aes_cbc_encrypt" )
int aes_cbc_encrypt( const uint8_t *input, uint32_t key_len, uint32_t data_len ) {
    if ( !valid_key_length( key_len ) ) return DW_BAD_KEY;
    if ( data_len > 0xffffffffu - 32 ) return DW_BAD_INPUT;

    const uint8_t *key = input, *data = key + key_len + 16;
    uint8_t iv[ 16 ];
    for ( int i = 0; i < 16; i++ ) iv[ i ] = input[ key_len + i ];

    uint32_t padded = ( data_len / 16 + 1 ) * 16;
    uint8_t *out = dw_output( padded );
    if ( out == 0 ) return DW_OUT_OF_MEMORY;
    for ( uint32_t i = 0; i < data_len; i++ ) out[ i ] = data[ i ];
    for ( uint32_t i = data_len; i < padded; i++ ) out[ i ] = (uint8_t)( padded - data_len );

    br_aes_gen_cbcenc_keys cbc;
    cbcenc_class()->init( &cbc.vtable, key, key_len );
    cbc.vtable->run( &cbc.vtable, iv, out, padded );
    wipe( &cbc, sizeof cbc );
    return 0;
}

// key ( key_len ) | iv ( 16 ) | ciphertext ( data_len, a multiple of 16 ) -> plaintext without the padding, status -1 for a bad padding
DW_EXPORT( "aes_cbc_decrypt" )
int aes_cbc_decrypt( const uint8_t *input, uint32_t key_len, uint32_t data_len ) {
    if ( !valid_key_length( key_len ) ) return DW_BAD_KEY;
    if ( data_len == 0 || data_len % 16 != 0 ) return DW_BAD_INPUT;

    const uint8_t *key = input, *data = key + key_len + 16;
    uint8_t iv[ 16 ];
    for ( int i = 0; i < 16; i++ ) iv[ i ] = input[ key_len + i ];

    uint8_t *out = dw_output( data_len );
    if ( out == 0 ) return DW_OUT_OF_MEMORY;
    for ( uint32_t i = 0; i < data_len; i++ ) out[ i ] = data[ i ];

    br_aes_gen_cbcdec_keys cbc;
    cbcdec_class()->init( &cbc.vtable, key, key_len );
    cbc.vtable->run( &cbc.vtable, iv, out, data_len );
    wipe( &cbc, sizeof cbc );

    // constant time check of the padding: 1 <= pad <= 16 and the last pad bytes are all equal to pad
    uint32_t pad = out[ data_len - 1 ];
    uint32_t bad = ( ( pad - 1 ) >> 31 ) | ( ( 16 - pad ) >> 31 ); // the sign bit of the difference is set when pad is 0 or above 16
    for ( uint32_t i = 1; i <= 16; i++ ) {
        uint32_t inside = ( i <= pad );
        uint32_t different = ( out[ data_len - i ] ^ pad ) != 0;
        bad |= inside & different;
    }
    uint32_t valid = !bad;

    if ( !valid ) {
        wipe( out, data_len );
        return DW_AUTH_FAILED;
    }

    // the output is the plaintext only
    dw_output_shrink( data_len - pad );
    return 0;
}
