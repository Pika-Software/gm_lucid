// Argon2 ( phc-winner-argon2 reference ) for the Dreamwork `crypto` worklet.
#include <stddef.h>
#include <stdint.h>
#include "argon2.h"
#include "core.h"
#include "dw_common.h"

// the string API of the reference code ( encoded hashes ) is not exported by this build
int decode_string( argon2_context *ctx, const char *str, argon2_type type ) { (void)ctx; (void)str; (void)type; return ARGON2_DECODING_FAIL; }
int encode_string( char *dst, size_t dst_len, argon2_context *ctx, argon2_type type ) { (void)dst; (void)dst_len; (void)ctx; (void)type; return ARGON2_ENCODING_FAIL; }

#ifdef DW_NATIVE
// the code of the library for AVX2, see cmake/crypto.cmake
void dw_fill_segment_avx2( const argon2_instance_t *instance, argon2_position_t position );

static int has_avx2( void ) {
#if defined( __GNUC__ )
    return __builtin_cpu_supports( "avx2" );
#else
    return 0;
#endif
}
#endif

// `argon2_ctx` of the reference code with one thread, it can be stopped between two segments.
static int run( argon2_context *ctx, argon2_type type ) {
    int status = validate_inputs( ctx );
    if ( status != ARGON2_OK ) return status;
    if ( type != Argon2_d && type != Argon2_i && type != Argon2_id ) return ARGON2_INCORRECT_TYPE;

    uint32_t blocks = ctx->m_cost;
    if ( blocks < 2 * ARGON2_SYNC_POINTS * ctx->lanes ) blocks = 2 * ARGON2_SYNC_POINTS * ctx->lanes;

    argon2_instance_t instance;
    instance.version = ctx->version;
    instance.memory = 0;
    instance.passes = ctx->t_cost;
    instance.segment_length = blocks / ( ctx->lanes * ARGON2_SYNC_POINTS );
    instance.memory_blocks = instance.segment_length * ( ctx->lanes * ARGON2_SYNC_POINTS );
    instance.lane_length = instance.segment_length * ARGON2_SYNC_POINTS;
    instance.lanes = ctx->lanes;
    instance.threads = 1;
    instance.type = type;
    instance.print_internals = 0;

    status = initialize( &instance, ctx );
    if ( status != ARGON2_OK ) return status;

    void ( *fill )( const argon2_instance_t *, argon2_position_t ) = fill_segment;
#ifdef DW_NATIVE
    if ( has_avx2() ) fill = dw_fill_segment_avx2;
#endif

    for ( uint32_t pass = 0; pass < instance.passes; pass++ ) {
        for ( uint32_t slice = 0; slice < ARGON2_SYNC_POINTS; slice++ ) {
            for ( uint32_t lane = 0; lane < instance.lanes; lane++ ) {
                if ( dw_stopped() ) {
                    free_memory( ctx, (uint8_t *)instance.memory, instance.memory_blocks, sizeof( block ) );
                    return DW_STOPPED;
                }
                argon2_position_t position = { pass, lane, (uint8_t)slice, 0 };
                fill( &instance, position );
            }
        }
    }

    finalize( ctx, &instance );
    return ARGON2_OK;
}

// Input buffer: password | salt | secret | associated data.
// type: 0 argon2d, 1 argon2i, 2 argon2id. `m_kib` is the memory in KiB. Returns an argon2 error code ( 0 = ok ).
DW_EXPORT( "argon2" )
int argon2_job( const uint8_t *input, uint32_t type, uint32_t t_cost, uint32_t m_kib, uint32_t lanes, uint32_t out_len,
                uint32_t pwd_len, uint32_t salt_len, uint32_t secret_len, uint32_t ad_len ) {
    uint8_t *out = dw_output( out_len );
    if ( out == 0 ) return ARGON2_MEMORY_ALLOCATION_ERROR;

    argon2_context ctx;
    ctx.out = out;
    ctx.outlen = out_len;
    ctx.pwd = (uint8_t *)input;
    ctx.pwdlen = pwd_len;
    ctx.salt = (uint8_t *)input + pwd_len;
    ctx.saltlen = salt_len;
    ctx.secret = secret_len == 0 ? 0 : (uint8_t *)input + pwd_len + salt_len;
    ctx.secretlen = secret_len;
    ctx.ad = ad_len == 0 ? 0 : (uint8_t *)input + pwd_len + salt_len + secret_len;
    ctx.adlen = ad_len;
    ctx.t_cost = t_cost;
    ctx.m_cost = m_kib;
    ctx.lanes = lanes;
    ctx.threads = 1;
    ctx.version = ARGON2_VERSION_NUMBER;
    ctx.allocate_cbk = 0;
    ctx.free_cbk = 0;
#ifdef DW_NATIVE
    ctx.flags = ARGON2_DEFAULT_FLAGS; // the input can belong to Lua, the owner of a copy wipes it
#else
    ctx.flags = ARGON2_FLAG_CLEAR_PASSWORD | ARGON2_FLAG_CLEAR_SECRET;
#endif

    return run( &ctx, (argon2_type)type );
}

