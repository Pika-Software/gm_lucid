// profiles: ps_3_0
// the screen space PBR prototype with NORMALMAP ( dw-tests gmod/gfx/shader_pbr.lua )
#define NORMALMAP 1
sampler Albedo : register( s0 );
sampler NormalMap : register( s1 );
sampler MRAO : register( s2 );
samplerCUBE Env : register( s3 );

float4 cLight : register( c0 );      // xyz direction to the light, w roughness scale
float4 cLightColor : register( c1 ); // rgb, w metalness scale
float4 cAmbient : register( c2 );    // rgb flat ambient, w env intensity
float4 cTint : register( c3 );       // rgb albedo tint, w env mip count

static const float PI = 3.14159265;

float pow5( float x ) { float x2 = x * x; return x2 * x2 * x; }

float4 main( float2 uv : TEXCOORD0 ) : COLOR
{
    float2 p = float2( uv.x * 2 - 1, 1 - uv.y * 2 );
    float r2 = dot( p, p );
    float3 N = float3( p, sqrt( max( 1 - r2, 0 ) ) );

#ifdef NORMALMAP
    float3 T = normalize( float3( N.z, 0, -N.x ) );
    float3 B = cross( N, T );
    float3 tn = tex2D( NormalMap, uv ).xyz * 2 - 1;
    N = normalize( T * tn.x + B * tn.y + N * tn.z );
#endif

    float3 V = float3( 0, 0, 1 );
    float3 L = normalize( cLight.xyz );
    float3 H = normalize( L + V );

    float3 mrao = tex2D( MRAO, uv ).rgb;
    float rough = clamp( mrao.g * cLight.w, 0.04, 1 );
    float metal = saturate( mrao.b * cLightColor.w );
    float3 albedo = tex2D( Albedo, uv ).rgb * cTint.rgb;

    float NdL = saturate( dot( N, L ) );
    float NdV = max( dot( N, V ), 0.0001 );
    float NdH = saturate( dot( N, H ) );
    float VdH = saturate( dot( V, H ) );

    float a = rough * rough;
    float a2 = a * a;
    float d = NdH * NdH * ( a2 - 1 ) + 1;
    float D = a2 / ( PI * d * d );
    float k = ( rough + 1 ) * ( rough + 1 ) / 8;
    float G = NdV / ( NdV * ( 1 - k ) + k ) * NdL / ( NdL * ( 1 - k ) + k );
    float3 F0 = lerp( float3( 0.04, 0.04, 0.04 ), albedo, metal );
    float3 F = F0 + ( 1 - F0 ) * pow5( 1 - VdH );
    float3 spec = D * G * F / max( 4 * NdV * NdL, 0.0001 );
    float3 kd = ( 1 - F ) * ( 1 - metal );
    float3 direct = ( kd * albedo / PI + spec ) * cLightColor.rgb * NdL;

    float3 R = reflect( -V, N );
    float3 env = texCUBElod( Env, float4( R, rough * cTint.w ) ).rgb * cAmbient.w;
    float3 Fr = F0 + ( max( 1 - rough, F0 ) - F0 ) * pow5( 1 - NdV );
    float3 ambient = ( 1 - Fr ) * ( 1 - metal ) * albedo * cAmbient.rgb + Fr * env;

    float3 color = direct + ambient * mrao.r;
    return float4( saturate( color ) * ( r2 <= 1 ), 1 );
}
