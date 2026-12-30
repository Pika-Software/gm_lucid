// RSA for the Dreamwork `crypto` worklet, from BearSSL ( constant time ): PKCS#1 v1.5 and PSS signatures, OAEP, key generation.
// Keys are the big-endian integers of a JWK. A private key needs `p`, `q`, `dp`, `dq` and `qi`, `n_bitlen` is the exact bit length of `n`.
// The digest of a message is computed by the caller. Randomness comes from the bytes the caller gives, they seed an HMAC-DRBG.
// Every job reads its input from the buffer `prepare` returned and leaves the result in the output buffer, the status is 0 on success.
#include <stddef.h>
#include <stdint.h>
#include "bearssl.h"
#include "dw_common.h"

#define DW_FAILED -1
#define DW_BAD_INPUT -3
#define DW_OUT_OF_MEMORY -22

// The 62-bit engine is faster, but only 64-bit processors have the multiplication for it.
#ifdef DW_NATIVE
#define DW_RSA( name ) ( br_rsa_i62_##name##_get() != 0 ? br_rsa_i62_##name##_get() : br_rsa_i31_##name )
#else
#define DW_RSA( name ) br_rsa_i31_##name
#endif

static const br_hash_class *hash_class( uint32_t id ) {
    return id == 0 ? &br_sha256_vtable : id == 1 ? &br_sha384_vtable : id == 2 ? &br_sha512_vtable : 0;
}

static const unsigned char *hash_oid( uint32_t id ) {
    return id == 0 ? BR_HASH_OID_SHA256 : id == 1 ? BR_HASH_OID_SHA384 : id == 2 ? BR_HASH_OID_SHA512 : 0;
}

static size_t hash_size( uint32_t id ) { return id == 0 ? 32 : id == 1 ? 48 : id == 2 ? 64 : 0; }

static void wipe( void *pointer, size_t size ) {
    volatile uint8_t *bytes = pointer;
    for ( size_t i = 0; i < size; i++ ) bytes[ i ] = 0;
}

// a private key from the input: p | q | dp | dq | iq
static const uint8_t *read_private( const uint8_t *input, br_rsa_private_key *sk, uint32_t n_bitlen, uint32_t plen, uint32_t qlen, uint32_t dplen, uint32_t dqlen, uint32_t iqlen ) {
    sk->n_bitlen = n_bitlen;
    sk->p = (uint8_t *)input;  input += plen;  sk->plen = plen;
    sk->q = (uint8_t *)input;  input += qlen;  sk->qlen = qlen;
    sk->dp = (uint8_t *)input; input += dplen; sk->dplen = dplen;
    sk->dq = (uint8_t *)input; input += dqlen; sk->dqlen = dqlen;
    sk->iq = (uint8_t *)input; input += iqlen; sk->iqlen = iqlen;
    return input;
}

// PKCS#1 v1.5 signature. input: p | q | dp | dq | iq | digest -> signature ( ( n_bitlen + 7 ) / 8 bytes )
DW_EXPORT( "rsa_pkcs1_sign" )
int rsa_pkcs1_sign( const uint8_t *input, uint32_t n_bitlen, uint32_t plen, uint32_t qlen, uint32_t dplen, uint32_t dqlen, uint32_t iqlen, uint32_t hash_id ) {
    if ( hash_class( hash_id ) == 0 || n_bitlen < 512 ) return DW_BAD_INPUT;
    br_rsa_private_key sk;
    const uint8_t *digest = read_private( input, &sk, n_bitlen, plen, qlen, dplen, dqlen, iqlen );
    uint8_t *out = dw_output( ( n_bitlen + 7 ) / 8 );
    if ( out == 0 ) return DW_OUT_OF_MEMORY;
    return DW_RSA( pkcs1_sign )( hash_oid( hash_id ), digest, hash_size( hash_id ), &sk, out ) ? 0 : DW_FAILED;
}

// PKCS#1 v1.5 verification. input: n | e | signature | digest -> status 0 for a valid signature
DW_EXPORT( "rsa_pkcs1_verify" )
int rsa_pkcs1_verify( const uint8_t *input, uint32_t nlen, uint32_t elen, uint32_t sig_len, uint32_t hash_id ) {
    if ( hash_class( hash_id ) == 0 ) return DW_BAD_INPUT;
    br_rsa_public_key pk = { (uint8_t *)input, nlen, (uint8_t *)input + nlen, elen };
    const uint8_t *sig = input + nlen + elen, *digest = sig + sig_len;
    uint8_t copy[ 512 ], recovered[ 64 ];
    if ( sig_len > sizeof copy ) return DW_BAD_INPUT;
    for ( uint32_t i = 0; i < sig_len; i++ ) copy[ i ] = sig[ i ];
    if ( !DW_RSA( pkcs1_vrfy )( copy, sig_len, hash_oid( hash_id ), hash_size( hash_id ), &pk, recovered ) ) return DW_FAILED;
    uint8_t diff = 0;
    for ( size_t i = 0; i < hash_size( hash_id ); i++ ) diff |= recovered[ i ] ^ digest[ i ];
    return diff == 0 ? 0 : DW_FAILED;
}

// PSS signature, MGF1 with the same hash. input: p | q | dp | dq | iq | digest | seed ( seed_len ) -> signature
DW_EXPORT( "rsa_pss_sign" )
int rsa_pss_sign( const uint8_t *input, uint32_t n_bitlen, uint32_t plen, uint32_t qlen, uint32_t dplen, uint32_t dqlen, uint32_t iqlen, uint32_t hash_id, uint32_t salt_len, uint32_t seed_len ) {
    const br_hash_class *hf = hash_class( hash_id );
    if ( hf == 0 || n_bitlen < 512 ) return DW_BAD_INPUT;
    br_rsa_private_key sk;
    const uint8_t *digest = read_private( input, &sk, n_bitlen, plen, qlen, dplen, dqlen, iqlen );
    const uint8_t *seed = digest + hash_size( hash_id );
    uint8_t *out = dw_output( ( n_bitlen + 7 ) / 8 );
    if ( out == 0 ) return DW_OUT_OF_MEMORY;
    br_hmac_drbg_context rng;
    br_hmac_drbg_init( &rng, &br_sha256_vtable, seed, seed_len );
    int ok = DW_RSA( pss_sign )( &rng.vtable, hf, hf, digest, salt_len, &sk, out );
    wipe( &rng, sizeof rng );
    return ok ? 0 : DW_FAILED;
}

// PSS verification. input: n | e | signature | digest -> status 0 for a valid signature
DW_EXPORT( "rsa_pss_verify" )
int rsa_pss_verify( const uint8_t *input, uint32_t nlen, uint32_t elen, uint32_t sig_len, uint32_t hash_id, uint32_t salt_len ) {
    const br_hash_class *hf = hash_class( hash_id );
    if ( hf == 0 ) return DW_BAD_INPUT;
    br_rsa_public_key pk = { (uint8_t *)input, nlen, (uint8_t *)input + nlen, elen };
    const uint8_t *sig = input + nlen + elen, *digest = sig + sig_len;
    return DW_RSA( pss_vrfy )( sig, sig_len, hf, hf, digest, salt_len, &pk ) ? 0 : DW_FAILED;
}

// OAEP encryption. input: n | e | label | message | seed ( seed_len ) -> ciphertext ( nlen bytes )
DW_EXPORT( "rsa_oaep_encrypt" )
int rsa_oaep_encrypt( const uint8_t *input, uint32_t nlen, uint32_t elen, uint32_t label_len, uint32_t message_len, uint32_t hash_id, uint32_t seed_len ) {
    const br_hash_class *hf = hash_class( hash_id );
    if ( hf == 0 ) return DW_BAD_INPUT;
    br_rsa_public_key pk = { (uint8_t *)input, nlen, (uint8_t *)input + nlen, elen };
    const uint8_t *label = input + nlen + elen, *message = label + label_len, *seed = message + message_len;
    uint8_t *out = dw_output( nlen );
    if ( out == 0 ) return DW_OUT_OF_MEMORY;
    br_hmac_drbg_context rng;
    br_hmac_drbg_init( &rng, &br_sha256_vtable, seed, seed_len );
    size_t length = DW_RSA( oaep_encrypt )( &rng.vtable, hf, label, label_len, &pk, out, nlen, message, message_len );
    wipe( &rng, sizeof rng );
    return length == nlen ? 0 : DW_FAILED;
}

// OAEP decryption. input: p | q | dp | dq | iq | label | ciphertext ( ciphertext_len ) -> message
DW_EXPORT( "rsa_oaep_decrypt" )
int rsa_oaep_decrypt( const uint8_t *input, uint32_t n_bitlen, uint32_t plen, uint32_t qlen, uint32_t dplen, uint32_t dqlen, uint32_t iqlen, uint32_t hash_id, uint32_t label_len, uint32_t ciphertext_len ) {
    const br_hash_class *hf = hash_class( hash_id );
    if ( hf == 0 || n_bitlen < 512 || ciphertext_len != ( n_bitlen + 7 ) / 8 ) return DW_BAD_INPUT;
    br_rsa_private_key sk;
    const uint8_t *label = read_private( input, &sk, n_bitlen, plen, qlen, dplen, dqlen, iqlen );
    const uint8_t *ciphertext = label + label_len;
    uint8_t *out = dw_output( ciphertext_len );
    if ( out == 0 ) return DW_OUT_OF_MEMORY;
    for ( uint32_t i = 0; i < ciphertext_len; i++ ) out[ i ] = ciphertext[ i ];
    size_t length = ciphertext_len;
    if ( !DW_RSA( oaep_decrypt )( hf, label, label_len, &sk, out, &length ) ) {
        wipe( out, ciphertext_len );
        return DW_FAILED;
    }
    dw_output_shrink( (uint32_t)length );
    return 0;
}

static void put32( uint8_t *to, uint32_t value ) {
    to[ 0 ] = value >> 24; to[ 1 ] = value >> 16; to[ 2 ] = value >> 8; to[ 3 ] = value;
}

// Key generation. input: entropy ( seed_len ) -> 7 lengths ( plen qlen dplen dqlen iqlen nlen elen, 4 bytes big-endian each ) followed by p q dp dq iq n e
DW_EXPORT( "rsa_keygen" )
int rsa_keygen( const uint8_t *input, uint32_t seed_len, uint32_t bits, uint32_t pubexp ) {
    if ( bits < 512 || bits > 4096 || seed_len < 32 ) return DW_BAD_INPUT;

    uint8_t *priv_buffer = dw_alloc( BR_RSA_KBUF_PRIV_SIZE( bits ) );
    uint8_t *pub_buffer = dw_alloc( BR_RSA_KBUF_PUB_SIZE( bits ) );
    if ( priv_buffer == 0 || pub_buffer == 0 ) return DW_OUT_OF_MEMORY;

    br_hmac_drbg_context rng;
    br_hmac_drbg_init( &rng, &br_sha256_vtable, input, seed_len );
    br_rsa_private_key sk;
    br_rsa_public_key pk;
    int ok = DW_RSA( keygen )( &rng.vtable, &sk, priv_buffer, &pk, pub_buffer, bits, pubexp );
    wipe( &rng, sizeof rng );
    if ( !ok ) return DW_FAILED;

    size_t total = 28 + sk.plen + sk.qlen + sk.dplen + sk.dqlen + sk.iqlen + pk.nlen + pk.elen;
    uint8_t *out = dw_output( (uint32_t)total );
    if ( out == 0 ) return DW_OUT_OF_MEMORY;
    put32( out, sk.plen ); put32( out + 4, sk.qlen ); put32( out + 8, sk.dplen ); put32( out + 12, sk.dqlen );
    put32( out + 16, sk.iqlen ); put32( out + 20, pk.nlen ); put32( out + 24, pk.elen );
    uint8_t *to = out + 28;
    const uint8_t *parts[ 7 ] = { sk.p, sk.q, sk.dp, sk.dq, sk.iq, pk.n, pk.e };
    size_t sizes[ 7 ] = { sk.plen, sk.qlen, sk.dplen, sk.dqlen, sk.iqlen, pk.nlen, pk.elen };
    for ( int k = 0; k < 7; k++ ) {
        for ( size_t i = 0; i < sizes[ k ]; i++ ) *to++ = parts[ k ][ i ];
    }
    return 0;
}
