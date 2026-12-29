// profiles: ps_3_0
// the PBR demos pixel shader: GGX, derivative TBN, 8 tap env cone, projected flashlight ( dw-tests gmod/gfx/pbr_common.lua )
sampler AlbedoRough : register( s0 );  // rgb albedo ( sRGB ), a roughness
sampler NormalAO : register( s1 );     // rgb tangent space normal, a ambient occlusion
sampler Cookie : register( s2 );       // the projected texture, e.g. effects/flashlight001
samplerCUBE Env : register( s3 );

float4 cParams : register( c0 );     // x roughness scale, y metalness, z uv scale, w average env luminance ( <= 0: baked map cubemap, no normalisation )
float4 cProjPos : register( c1 );    // xyz projected light position, w 1 / tan( fov / 2 )
float4 cProjDir : register( c2 );    // xyz projected light forward, w far distance
float4 cProjColor : register( c3 );  // rgb projected light color ( 0 = off ), w exposure

static const float PI = 3.14159265;
float pow5( float x ) { float x2 = x * x; return x2 * x2 * x; }

// tangent frame from screen space derivatives ( Schüler ), studio models give screenspace_general no tangents
float3 perturb( float3 N, float3 P, float2 uv, float3 tn )
{
    float3 dp1 = ddx( P );
    float3 dp2 = ddy( P );
    float2 duv1 = ddx( uv );
    float2 duv2 = ddy( uv );
    float3 dp2perp = cross( dp2, N );
    float3 dp1perp = cross( N, dp1 );
    float3 T = dp2perp * duv1.x + dp1perp * duv2.x;
    float3 B = dp2perp * duv1.y + dp1perp * duv2.y;
    float scale = rsqrt( max( max( dot( T, T ), dot( B, B ) ), 1e-20 ) );
    return normalize( T * ( scale * tn.x ) + B * ( scale * tn.y ) + N * tn.z );
}

// GGX + Smith-Schlick + Fresnel-Schlick, the radiance of one light times N.L
float3 brdf( float3 N, float3 V, float3 L, float3 albedo, float3 F0, float rough, float metal )
{
    float3 H = normalize( L + V );
    float NdL = saturate( dot( N, L ) );
    float NdV = max( dot( N, V ), 0.0001 );
    float NdH = saturate( dot( N, H ) );
    float VdH = saturate( dot( V, H ) );
    float a2 = rough * rough * rough * rough;
    float d = NdH * NdH * ( a2 - 1 ) + 1;
    float D = a2 / ( PI * d * d );
    float k = ( rough + 1 ) * ( rough + 1 ) / 8;
    float G = NdV / ( NdV * ( 1 - k ) + k ) * NdL / ( NdL * ( 1 - k ) + k );
    float3 F = F0 + ( 1 - F0 ) * pow5( 1 - VdH );
    float3 spec = D * G * F / max( 4 * NdV * NdL, 0.0001 );
    return ( ( 1 - F ) * ( 1 - metal ) * albedo / PI + spec ) * NdL;
}

// rough reflections without mipmaps ( the samplers of screenspace_general ignore the LOD ): 8 taps on a golden angle spiral
// in a cone around the reflection, wider with the roughness
float3 envBlur( float3 R, float rough )
{
    float3 up = abs( R.z ) < 0.999 ? float3( 0, 0, 1 ) : float3( 1, 0, 0 );
    float3 T = normalize( cross( up, R ) );
    float3 B = cross( R, T );
    float spread = rough * rough * 1.2;
    float3 env = 0;
    env += texCUBE( Env, normalize( R + T * 0.2500 * spread + B * 0.0000 * spread ) ).rgb;
    env += texCUBE( Env, normalize( R + T * -0.3193 * spread + B * 0.2925 * spread ) ).rgb;
    env += texCUBE( Env, normalize( R + T * 0.0489 * spread + B * -0.5569 * spread ) ).rgb;
    env += texCUBE( Env, normalize( R + T * 0.4024 * spread + B * 0.5249 * spread ) ).rgb;
    env += texCUBE( Env, normalize( R + T * -0.7385 * spread + B * -0.1306 * spread ) ).rgb;
    env += texCUBE( Env, normalize( R + T * 0.6996 * spread + B * -0.4450 * spread ) ).rgb;
    env += texCUBE( Env, normalize( R + T * -0.2340 * spread + B * 0.8705 * spread ) ).rgb;
    env += texCUBE( Env, normalize( R + T * -0.4463 * spread + B * -0.8593 * spread ) ).rgb;
    return env / 8;
}

// a projected texture light like Source's flashlight: cookie by the perspective projection, 1 / distance falloff
// ( r_flashlightlinear 100 ), faded out from 60 % of the far distance, no shadows
float3 projected( float3 world, float3 N, float3 V, float3 albedo, float3 F0, float rough, float metal )
{
    float3 delta = world - cProjPos.xyz;
    float3 forward = cProjDir.xyz;
    float3 right = normalize( cross( forward, float3( 0, 0, 1 ) ) );
    float3 up = cross( right, forward );
    float z = dot( delta, forward );
    float2 p = float2( dot( delta, right ), dot( delta, up ) ) * ( cProjPos.w / max( z, 0.0001 ) );
    float inside = ( z > 0 ) * ( abs( p.x ) < 1 ) * ( abs( p.y ) < 1 );
    float3 cookie = tex2D( Cookie, float2( p.x * 0.5 + 0.5, 0.5 - p.y * 0.5 ) ).rgb;
    float dist = length( delta );
    float atten = saturate( 100 / dist ) * saturate( ( cProjDir.w - dist ) / ( 0.4 * cProjDir.w ) );
    return brdf( N, V, -delta / dist, albedo, F0, rough, metal ) * cookie * cProjColor.rgb * ( atten * inside );
}

float4 main( float2 uv : TEXCOORD0, float3 normal : TEXCOORD1, float3 view : TEXCOORD2, float3 ambientLight : TEXCOORD3,
             float3 lightDir : TEXCOORD4, float3 lightColor : TEXCOORD5, float3 world : TEXCOORD6 ) : COLOR
{
    uv *= cParams.z;
    float4 albedoRough = tex2D( AlbedoRough, uv );
    float4 normalAO = tex2D( NormalAO, uv );
    float3 N = perturb( normalize( normal ), world, uv, normalize( normalAO.xyz * 2 - 1 ) );
    float3 V = normalize( view );

    float rough = clamp( albedoRough.a * cParams.x, 0.04, 1 );
    float metal = saturate( cParams.y );
    float3 albedo = albedoRough.rgb;
    float3 F0 = lerp( float3( 0.04, 0.04, 0.04 ), albedo, metal );
    float NdV = max( dot( N, V ), 0.0001 );

    float3 direct = brdf( N, V, normalize( lightDir ), albedo, F0, rough, metal ) * lightColor;
    direct += projected( world, N, V, albedo, F0, rough, metal );

    // probe normalisation: an own sky cubemap is scaled to the brightness of the map lighting at the surface
    float level = cParams.w > 0 ? dot( ambientLight, float3( 0.2126, 0.7152, 0.0722 ) ) / cParams.w : 1;
    float3 env = envBlur( reflect( -V, N ), rough ) * level;
    float3 Fr = F0 + ( max( 1 - rough, F0 ) - F0 ) * pow5( 1 - NdV );
    float3 ambient = ( 1 - Fr ) * ( 1 - metal ) * albedo * ambientLight + Fr * env;

    float3 color = ( direct + ambient * normalAO.a ) * cProjColor.w;
    color = color / ( 1 + color );
    return float4( pow( color, 1 / 2.2 ), 1 );
}
