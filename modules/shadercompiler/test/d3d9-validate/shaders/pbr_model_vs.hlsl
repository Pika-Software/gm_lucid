// profiles: vs_3_0
// the PBR demos vertex shader ( dw-tests gmod/gfx/pbr_common.lua )
float4 cEyePos : register( c2 );
float4x4 cModelViewProj : register( c4 );
float3 cAmbientCube[ 6 ] : register( c21 );
float4 cLightInfo[ 5 ] : register( c27 ); // color ( w: 1 directional ), dir ( w: 1 spot ), pos, spot params, attenuation
float4x3 cModel0 : register( c58 );

struct VS_IN { float4 pos : POSITION; float3 normal : NORMAL; float2 uv : TEXCOORD0; };
struct VS_OUT
{
    float4 pos : POSITION;
    float2 uv : TEXCOORD0;
    float3 normal : TEXCOORD1;
    float3 view : TEXCOORD2;
    float3 ambient : TEXCOORD3;
    float3 lightDir : TEXCOORD4;
    float3 lightColor : TEXCOORD5;
    float3 world : TEXCOORD6;
};

VS_OUT main( VS_IN v )
{
    VS_OUT o;
    o.pos = mul( v.pos, cModelViewProj );
    o.uv = v.uv;
#ifdef MODEL_SPACE
    float3 world = mul( v.pos, cModel0 );
    float3 n = normalize( mul( v.normal, ( float3x3 )cModel0 ) );
#else
    // $softwareskin: the vertices are skinned into world space already
    float3 world = v.pos.xyz;
    float3 n = normalize( v.normal );
#endif
    o.normal = n;
    o.view = cEyePos.xyz - world;
    o.world = world;
    float3 n2 = n * n;
    o.ambient = n2.x * ( n.x >= 0 ? cAmbientCube[ 0 ] : cAmbientCube[ 1 ] )
              + n2.y * ( n.y >= 0 ? cAmbientCube[ 2 ] : cAmbientCube[ 3 ] )
              + n2.z * ( n.z >= 0 ? cAmbientCube[ 4 ] : cAmbientCube[ 5 ] );

    // light 0 like Valve's GetAttenForLight: point / spot with distance attenuation, directional without
    float3 toLight = cLightInfo[ 2 ].xyz - world;
    float dist2 = dot( toLight, toLight );
    float dist = sqrt( dist2 );
    float atten = 1 / max( dot( cLightInfo[ 4 ].xyz, float3( 1, dist, dist2 ) ), 0.0001 );
    float spot = saturate( pow( max( ( dot( cLightInfo[ 1 ].xyz, -toLight / dist ) - cLightInfo[ 3 ].z ) * cLightInfo[ 3 ].w, 0.0001 ), cLightInfo[ 3 ].x ) );
    atten = lerp( atten, atten * spot, cLightInfo[ 1 ].w );
    atten = lerp( atten, 1, cLightInfo[ 0 ].w );
    o.lightDir = cLightInfo[ 0 ].w > 0.5 ? -cLightInfo[ 1 ].xyz : toLight;
    o.lightColor = cLightInfo[ 0 ].xyz * atten;
    return o;
}
