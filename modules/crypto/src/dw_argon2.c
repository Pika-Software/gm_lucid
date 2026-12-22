// Argon2 ( phc-winner-argon2 reference ) for the Dreamwork `crypto` worklet.
#include <stddef.h>
#include <stdint.h>
#include "argon2.h"
#include "dw_common.h"

// the string API of the reference code ( encoded hashes ) is not exported by this build
int decode_string( argon2_context *ctx, const char *str, argon2_type type ) { (void)ctx; (void)str; (void)type; return ARGON2_DECODING_FAIL; }
int encode_string( char *dst, size_t dst_len, argon2_context *ctx, argon2_type type ) { (void)dst; (void)dst_len; (void)ctx; (void)type; return ARGON2_ENCODING_FAIL; }


// Input buffer: password | salt | secret | associated data.
// type: 0 argon2d, 1 argon2i, 2 argon2id. `m_kib` is the memory in KiB. Returns an argon2 error code ( 0 = ok ).
__attribute__(( export_name( "argon2" ) ))
int argon2_job( uint8_t *input, uint32_t type, uint32_t t_cost, uint32_t m_kib, uint32_t lanes, uint32_t out_len,
                uint32_t pwd_len, uint32_t salt_len, uint32_t secret_len, uint32_t ad_len ) {
    uint8_t *out = dw_output( out_len );
    if ( out == 0 ) return ARGON2_MEMORY_ALLOCATION_ERROR;

    argon2_context ctx;
    ctx.out = out;
    ctx.outlen = out_len;
    ctx.pwd = input;
    ctx.pwdlen = pwd_len;
    ctx.salt = input + pwd_len;
    ctx.saltlen = salt_len;
    ctx.secret = secret_len == 0 ? 0 : input + pwd_len + salt_len;
    ctx.secretlen = secret_len;
    ctx.ad = ad_len == 0 ? 0 : input + pwd_len + salt_len + secret_len;
    ctx.adlen = ad_len;
    ctx.t_cost = t_cost;
    ctx.m_cost = m_kib;
    ctx.lanes = lanes;
    ctx.threads = 1;
    ctx.version = ARGON2_VERSION_NUMBER;
    ctx.allocate_cbk = 0;
    ctx.free_cbk = 0;
    ctx.flags = ARGON2_FLAG_CLEAR_PASSWORD | ARGON2_FLAG_CLEAR_SECRET;

    return argon2_ctx( &ctx, (argon2_type)type );
}

