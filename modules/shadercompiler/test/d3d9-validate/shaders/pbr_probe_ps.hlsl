// profiles: ps_3_0
// the engine constant probes, pixel shader ( dw-tests gmod/gfx/shader_pbr.lua )
float4 cMode : register( c0 );
float4 main( float2 uv : TEXCOORD0, float3 normal : TEXCOORD1, float4 probe : TEXCOORD2 ) : COLOR
{
    return cMode.x > 0.5 ? float4( probe.rgb, 1 ) : float4( normalize( normal ) * 0.5 + 0.5, 1 );
}
