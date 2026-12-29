// profiles: vs_3_0
// the engine constant probes, vertex shader ( dw-tests gmod/gfx/shader_pbr.lua )
#define PROBE 2
float4 cEyePos : register( c2 );
float4x4 cModelViewProj : register( c4 );
float3 cAmbientCube[ 6 ] : register( c21 );
float4 cLightInfo[ 5 ] : register( c27 );

struct VS_IN { float4 pos : POSITION; float3 normal : NORMAL; float2 uv : TEXCOORD0; };
struct VS_OUT { float4 pos : POSITION; float2 uv : TEXCOORD0; float3 normal : TEXCOORD1; float4 probe : TEXCOORD2; };

VS_OUT main( VS_IN v )
{
    VS_OUT o;
    o.pos = mul( v.pos, cModelViewProj );
    o.uv = v.uv;
    o.normal = v.normal;
#if PROBE == 0
    o.probe = float4( cEyePos.xyz / 256 + 0.5, 1 );
#elif PROBE == 1
    o.probe = float4( cAmbientCube[ 0 ], 1 );
#elif PROBE == 2
    o.probe = float4( cAmbientCube[ 3 ], 1 );
#elif PROBE == 3
    o.probe = float4( cLightInfo[ 0 ].xyz, 1 );
#else
    o.probe = float4( cLightInfo[ 2 ].xyz / 64 + 0.5, 1 );
#endif
    return o;
}
