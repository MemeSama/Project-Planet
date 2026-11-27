#include "solar/solar_renderer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

#if defined(_WIN32)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
    #include <d3d11.h>
    #include <d3dcompiler.h>
#endif

namespace pp {

#if defined(_WIN32)

namespace {

struct PlanetVertex {
    float pos[3];
    float normal[3];
    float uv[2];
};

struct LineVertex {
    float pos[3];
    float color[4];
    float across; // [-1..+1] across anti-aliased orbit ribbon width
};

struct alignas(16) PlanetCB {
    float world[16];
    float view_proj[16];
    float sun_dir_and_emissive[4]; // xyz=dir to sun, w=emissive(0/1)
    float cam_pos_and_time[4];     // xyz=cam world pos, w=time
    float atmo_color_and_str[4];   // rgb=atmo color, w=atmo strength
    float tint_and_flags[4];       // rgb=tint, w=is_earth_clouds(0/1)
    float extra_params[4];         // x=pin_far_plane(0/1), y=reserved, z=reserved, w=reserved
};

struct alignas(16) SkyCB {
    float inv_rot_vp[16];
    float sun_dir_and_time[4];
    float params[4]; // x=aspect, y=fov_tan, z=milky_way_boost, w=reserved
};

const char* kSkyShaderHlsl = R"(
// PL_NO_GLOBE_HOOK
cbuffer SkyCB : register(b0) {
    float4x4 InvRotVP;
    float4   SunDirTime;
    float4   Params;
};

struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

VSOut vs_main(uint vid : SV_VertexID) {
    VSOut o;
    float2 uv = float2((vid << 1) & 2, vid & 2);
    o.uv = uv;
    // Safe near-1.0 far depth (0.999998) so GPU hardware NEVER far-plane-clips our deep-space skybox
    // while depth-tested Earth SKY_BACKDROP strictly fills ONLY outer-space pixels behind curved 3D Earth!
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.999998, 1.0);
    return o;
}

float3 hash33(float3 p) {
    p = frac(p * float3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return frac((p.xxy + p.yxx) * p.zyx);
}

float noise3d(float3 p) {
    float3 i = floor(p);
    float3 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash33(i + float3(0,0,0)).x;
    float b = hash33(i + float3(1,0,0)).x;
    float c = hash33(i + float3(0,1,0)).x;
    float d = hash33(i + float3(1,1,0)).x;
    float e = hash33(i + float3(0,0,1)).x;
    float f1 = hash33(i + float3(1,0,1)).x;
    float g = hash33(i + float3(0,1,1)).x;
    float h = hash33(i + float3(1,1,1)).x;
    return lerp(lerp(lerp(a,b,f.x), lerp(c,d,f.x), f.y),
                lerp(lerp(e,f1,f.x), lerp(g,h,f.x), f.y), f.z);
}

float star_layer(float3 dir, float scale, float thresh) {
    float3 cell = floor(dir * scale);
    float3 rnd = hash33(cell);
    if (rnd.x < thresh) return 0.0;
    float3 center = (cell + 0.25 + 0.5 * rnd) / scale;
    float d = length(dir - normalize(center)) * scale;
    // Crisp Stellaris pinpoint star core (no fuzzy bokeh blobs!)
    float core = exp(-d * d * 95.0);
    return core * (0.40 + 0.60 * rnd.y * rnd.y);
}

float4 ps_main(VSOut inp) : SV_TARGET {
    float2 ndc = float2(inp.uv.x * 2.0 - 1.0, 1.0 - inp.uv.y * 2.0);
    float4 wp = mul(float4(ndc, 1.0, 1.0), InvRotVP);
    float3 rawDir = wp.xyz / max(abs(wp.w), 1e-4);
    float dirLen = length(rawDir);
    float3 dir = (dirLen > 1e-4) ? (rawDir / dirLen) : float3(0.0, -1.0, 0.0);

    // Stellaris-style deep cosmic backdrop with rich multi-layer galactic nebula & ionized dust clouds
    float3 col = float3(0.006, 0.010, 0.022);

    float3 galPole = normalize(float3(-0.30, 0.85, 0.43));
    float3 galCore = normalize(float3(0.76, 0.08, -0.64));
    float galLat = dot(dir, galPole);
    float band = exp(-galLat * galLat * 9.5);
    float coreGlow = pow(saturate(dot(dir, galCore)), 5.0) * band;

    float n1 = noise3d(dir * 3.2 + float3(1.2, 0.4, 2.1));
    float n2 = noise3d(dir * 7.5 + float3(3.4, 1.9, 0.7));
    float n3 = noise3d(dir * 16.0 + float3(5.1, 2.7, 4.3));
    float fbmNeb = n1 * 0.52 + n2 * 0.32 + n3 * 0.16;
    float dustLane = smoothstep(0.40, 0.66, noise3d(dir * 5.8 + float3(0.8, 3.1, 1.5)));
    float nebMask = saturate(fbmNeb - 0.22) * 1.85;

    // Rich Stellaris sapphire/teal + violet/magenta nebula clouds + warm galactic core
    float3 nebBlue   = float3(0.065, 0.145, 0.285);
    float3 nebViolet = float3(0.225, 0.115, 0.285);
    float3 nebGold   = float3(0.360, 0.235, 0.130);
    float3 mwCol = lerp(nebBlue, nebViolet, smoothstep(0.30, 0.70, n2));
    mwCol = lerp(mwCol, nebGold, coreGlow * 0.78);
    float darkRift = 1.0 - 0.66 * exp(-galLat * galLat * 78.0) * dustLane;
    col += mwCol * band * nebMask * darkRift * (0.72 + 0.52 * Params.z);

    // Off-plane volumetric Stellaris cosmic clouds so every camera angle has rich depth!
    float offNeb1 = saturate(noise3d(dir * 2.4 + float3(4.2, 1.1, 3.7)) - 0.44) * 2.0;
    float offNeb2 = saturate(noise3d(dir * 4.6 + float3(1.7, 6.3, 2.2)) - 0.50) * 1.8;
    col += (float3(0.045, 0.088, 0.165) * offNeb1 + float3(0.110, 0.065, 0.145) * offNeb2) * (0.55 + 0.35 * Params.z);

    // Multi-tier crisp Stellaris pinpoint stars
    float s1 = star_layer(dir, 175.0, 0.958);
    float s2 = star_layer(dir, 310.0, 0.972) * 0.85;
    float s3 = star_layer(dir, 105.0, 0.985) * 1.45;
    float s4 = star_layer(dir, 58.0,  0.993) * 1.95;
    float3 starRnd = hash33(floor(dir * 175.0));
    float3 tint = lerp(float3(0.72, 0.88, 1.0), float3(1.0, 0.85, 0.62), starRnd.z);
    float twinkle = 0.90 + 0.10 * sin(SunDirTime.w * (1.8 + starRnd.x * 3.2) + starRnd.y * 12.0);
    col += tint * (s1 + s2 + s3 * twinkle) + float3(0.95, 0.98, 1.0) * s4 * twinkle;

    // Subtle solar directional scatter glare (NaN-safe!)
    float slen = length(SunDirTime.xyz);
    float3 sdir = (slen > 1e-4) ? (SunDirTime.xyz / slen) : float3(0.0, 1.0, 0.0);
    float sunDot = saturate(dot(dir, sdir));
    col += float3(1.0, 0.84, 0.52) * pow(sunDot, 150.0) * 0.90;
    col += float3(0.55, 0.38, 0.18) * pow(sunDot, 16.0) * 0.14;

    // Boost cosmic star/nebula intensity slightly in HOI4's linear HDR MainScene pass so stars shine crisply!
    if (Params.w > 0.5) {
        col *= 1.38;
    }
    // Clamp to finite HDR-safe range; write alpha=0 in HOI4 MainScene HDR pass (Params.w>0.5) so sky never over-blooms!
    col = clamp(col, 0.0, 2.2);
    return float4(col, (Params.w > 0.5) ? 0.0 : 1.0);
}
)";

const char* kPlanetShaderHlsl = R"(
cbuffer PlanetCB : register(b0) {
    float4x4 World;
    float4x4 ViewProj;
    float4   SunDirEmissive;
    float4   CamPosTime;
    float4   AtmoColorStr;
    float4   TintFlags;
    float4   ExtraParams;
};

Texture2D    AlbedoTex : register(t0);
SamplerState LinearWrap : register(s0);

struct VSIn {
    float3 pos    : POSITION;
    float3 normal : NORMAL;
    float2 uv     : TEXCOORD0;
};

struct VSOut {
    float4 pos    : SV_POSITION;
    float3 wpos   : TEXCOORD0;
    float3 wnrm   : TEXCOORD1;
    float2 uv     : TEXCOORD2;
};

VSOut vs_main(VSIn v) {
    VSOut o;
    float4 wp = mul(float4(v.pos, 1.0), World);
    o.wpos = wp.xyz;
    o.wnrm = normalize(mul(float4(v.normal, 0.0), World).xyz);
    o.uv = v.uv;
    o.pos = mul(wp, ViewProj);
    if (ExtraParams.x > 0.5) {
        // Pin cross-planet sky bodies strictly inside the far plane (0.999992 * w)
        // so Earth terrain (depth < 0.999) ALWAYS occludes them cleanly and hardware NEVER far-clips them!
        o.pos.z = o.pos.w * 0.999992;
    }
    return o;
}

float3 p_hash33(float3 p) {
    p = frac(p * float3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return frac((p.xxy + p.yxx) * p.zyx);
}

float p_noise3d(float3 p) {
    float3 i = floor(p);
    float3 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = p_hash33(i + float3(0,0,0)).x;
    float b = p_hash33(i + float3(1,0,0)).x;
    float c = p_hash33(i + float3(0,1,0)).x;
    float d = p_hash33(i + float3(1,1,0)).x;
    float e = p_hash33(i + float3(0,0,1)).x;
    float f1 = p_hash33(i + float3(1,0,1)).x;
    float g = p_hash33(i + float3(0,1,1)).x;
    float h = p_hash33(i + float3(1,1,1)).x;
    return lerp(lerp(lerp(a,b,f.x), lerp(c,d,f.x), f.y),
                lerp(lerp(e,f1,f.x), lerp(g,h,f.x), f.y), f.z);
}

float4 ps_main(VSOut i) : SV_TARGET {
    float4 tex = AlbedoTex.Sample(LinearWrap, i.uv);
    float3 n = normalize(i.wnrm);
    float3 v = normalize(CamPosTime.xyz - i.wpos);

    if (SunDirEmissive.w > 0.5) {
        // Fine 4-octave high-frequency Stellaris solar photosphere granulation + blazing white-gold core + fiery limb!
        float t = CamPosTime.w * 0.06;
        float g1 = p_noise3d(n * 7.0  + float3(t, -t * 0.6, t * 0.5));
        float g2 = p_noise3d(n * 18.0 + float3(-t * 1.1, t * 0.9, -t * 0.7));
        float g3 = p_noise3d(n * 40.0 + float3(t * 1.6, t * 1.2, t * 0.8));
        float g4 = p_noise3d(n * 82.0 + float3(-t * 2.0, -t * 1.5, t * 1.3));
        float gran = g1 * 0.38 + g2 * 0.30 + g3 * 0.20 + g4 * 0.12;
        float flareVein = pow(saturate((gran - 0.44) * 2.6), 1.6);

        float ndv = saturate(dot(n, v));
        // Realistic solar limb darkening at center -> fiery orange-gold chromosphere rim blending into corona!
        float3 deepConv = float3(0.92, 0.34, 0.04);
        float3 midPhot  = float3(1.00, 0.72, 0.22);
        float3 hotCore  = float3(1.00, 0.97, 0.84);
        float3 sunCol = lerp(deepConv, midPhot, smoothstep(0.28, 0.66, gran));
        sunCol = lerp(sunCol, hotCore, saturate(flareVein * 0.85 + pow(ndv, 1.6) * 0.55));
        // Luminous white-amber chromosphere rim softening the geometric edge into our volumetric corona shell!
        float rim = smoothstep(0.50, 1.0, 1.0 - ndv);
        sunCol = lerp(sunCol, float3(1.0, 0.82, 0.36), rim * 0.65);
        sunCol += float3(1.0, 0.68, 0.24) * rim * 0.55;
        return float4(saturate(sunCol * 1.18), 1.0);
    }

    float3 rawL = (ExtraParams.y > 0.5) ? (float3(0.0, 0.0, 0.0) - i.wpos) : SunDirEmissive.xyz;
    float3 l = (length(rawL) > 1e-4) ? normalize(rawL) : float3(0.0, 1.0, 0.0);
    float ndl = dot(n, l);
    // Per-planet ambient floor (ExtraParams.z): dramatic deep Stellaris terminators on gas giants, crisp rocky visibility on Mercury/Moon!
    float baseAmb = (ExtraParams.z > 0.01) ? ExtraParams.z : 0.22;
    float ambScale = baseAmb / 0.22;
    float lit = (baseAmb < 0.10)
        ? (smoothstep(-0.04, 0.34, ndl) * saturate(ndl * 1.18))
        : (smoothstep(-0.16, 0.28, ndl) * saturate(ndl * 1.16 + 0.06));
    float ambient = baseAmb + (0.04 * saturate(n.y * 0.5 + 0.5) + 0.05 * saturate(dot(n, v))) * ambScale;

    float3 baseCol = tex.rgb * TintFlags.rgb;

    // Natural Earth swirling cloud deck + ocean specular glint + Stellaris dark-side city lights
    if (TintFlags.w > 0.5) {
        float2 cuv = float2(frac(i.uv.x + CamPosTime.w * 0.0022), i.uv.y);
        float cloud = AlbedoTex.Sample(LinearWrap, cuv).a;
        baseCol = lerp(baseCol, float3(0.96, 0.98, 1.0), cloud * 0.70);
        float isOcean = saturate((tex.b - tex.r) * 3.0) * (1.0 - cloud);
        float3 h = normalize(l + v);
        float spec = pow(saturate(dot(n, h)), 46.0) * isOcean * saturate(ndl);
        baseCol += float3(0.80, 0.90, 1.0) * spec * 0.50;
    }

    float rimTerm = pow(1.0 - saturate(dot(n, v)), 2.2);
    float sunRim = saturate(ndl * 0.65 + 0.45);
    float3 col = baseCol * (ambient + lit * 1.20) + float3(0.09, 0.11, 0.15) * rimTerm * (0.35 + 0.65 * sunRim);

    // Stellaris `IS_PLANET` dark-side city lights (pdxmesh.shader:689-726)
    if (TintFlags.w > 0.5 && ndl < 0.05) {
        float nightMask = saturate((dot(n, -l) - 0.04) * 4.5);
        float isLand = saturate((tex.g - tex.b * 0.85) * 4.0) * (1.0 - tex.a);
        float cluster = saturate(p_noise3d(n * 24.0) * 1.5 - 0.45);
        col += float3(1.0, 0.78, 0.36) * nightMask * isLand * (0.25 + 0.75 * cluster) * 0.22;
    }

    // Authentic Stellaris `IS_PLANET` inner atmospheric scattering (pdxmesh.shader:746-750)
    if (AtmoColorStr.w > 0.01) {
        float vToCam = pow(1.0 - saturate(dot(n, v)), 2.6);
        float vToSun = dot(n, l) * 0.5 + 0.5;
        float vAtmo = lerp(vToCam, vToCam * vToSun, 0.55);
        col = lerp(col, AtmoColorStr.rgb * 1.25, saturate(vAtmo * AtmoColorStr.w * 1.15));
    }

    return float4(saturate(col), (ExtraParams.x > 0.5) ? 0.0 : 1.0);
}
)";

// Authentic Stellaris `PixelPdxMeshAtmosphere` & `PixelPdxMeshAtmosphereStar` outer volumetric halo shell!
// Rendered with CullMode = FRONT + Additive Blending + DepthReadOnly on a scaled outer sphere
// so the glow extends smoothly into deep space BEYOND the planet/Sun silhouette with ZERO hard edges!
const char* kAtmoShellHlsl = R"(
cbuffer PlanetCB : register(b0) {
    float4x4 World;
    float4x4 ViewProj;
    float4   SunDirEmissive; // xyz=toSun, w=is_star_corona(0/1)
    float4   CamPosTime;     // xyz=cam_eye, w=time
    float4   AtmoColorStr;   // rgb=atmo/corona color, w=intensity
    float4   TintFlags;      // x=falloff_power, y=outer_boost
    float4   ExtraParams;
};

struct VSIn {
    float3 pos    : POSITION;
    float3 normal : NORMAL;
    float2 uv     : TEXCOORD0;
};

struct VSOut {
    float4 pos  : SV_POSITION;
    float3 wpos : TEXCOORD0;
    float3 wnrm : TEXCOORD1;
};

VSOut vs_main(VSIn v) {
    VSOut o;
    float4 wp = mul(float4(v.pos, 1.0), World);
    o.wpos = wp.xyz;
    o.wnrm = normalize(mul(float4(v.normal, 0.0), World).xyz);
    o.pos  = mul(wp, ViewProj);
    return o;
}

float4 ps_main(VSOut i) : SV_TARGET {
    float3 n = normalize(i.wnrm);
    float3 toCam = normalize(CamPosTime.xyz - i.wpos);
    // Exact Stellaris backface-shell formula (pdxmesh.shader:963 & 992): dot(n, -toCam)
    float ndc = saturate(dot(n, -toCam));

    if (SunDirEmissive.w > 0.5) {
        // Multi-layer Volumetric Stellaris Star Corona (`PixelPdxMeshAtmosphereStar`) + prominent anisotropic streamers!
        float3 viewRight = normalize(cross(float3(0.0, 1.0, 0.0), toCam));
        float3 viewUp    = cross(toCam, viewRight);
        float px = dot(n, viewRight);
        float py = dot(n, viewUp);
        float phi = atan2(py, px);
        float t = CamPosTime.w;
        float s1 = 0.5 + 0.5 * sin(phi * 6.0 + t * 0.32);
        float s2 = 0.5 + 0.5 * sin(phi * 13.0 - t * 0.48 + 1.3);
        float s3 = 0.5 + 0.5 * cos(phi * 19.0 + t * 0.72 - 0.7);
        float streamers = 0.24 + 0.82 * pow(s1, 3.2) + 0.64 * pow(s2, 4.0) + 0.24 * pow(saturate(s3), 2.4);
        float pwr = max(1.8, TintFlags.x);
        float core  = pow(ndc, pwr) * lerp(1.0, streamers, smoothstep(0.04, 0.72, 1.0 - ndc));
        float inner = pow(ndc, pwr + 2.0);
        float3 col = lerp(float3(1.0, 0.36, 0.04), AtmoColorStr.rgb, saturate(inner * 1.8));
        col += float3(1.0, 0.96, 0.82) * pow(ndc, pwr + 4.0) * 0.65;
        return float4(col * AtmoColorStr.w * core, saturate(core));
    }

    // Volumetric Stellaris Planetary Atmosphere Halo (`PixelPdxMeshAtmosphere`, pdxmesh.shader:961-966)
    float3 toSun = normalize(SunDirEmissive.xyz);
    float daySide = saturate(dot(n, toSun) * 0.65 + 0.45);
    float rim = pow(ndc * 1.12, max(2.0, TintFlags.x));
    float3 col = AtmoColorStr.rgb * (0.18 + daySide * 1.35) * AtmoColorStr.w * rim;
    return float4(col, saturate(rim * AtmoColorStr.w));
}
)";

const char* kRingShaderHlsl = R"(
// PL_NO_GLOBE_HOOK
cbuffer PlanetCB : register(b0) {
    float4x4 World;
    float4x4 ViewProj;
    float4   SunDirEmissive;
    float4   CamPosTime;
    float4   AtmoColorStr;
    float4   TintFlags;
};

struct VSIn {
    float3 pos    : POSITION;
    float3 normal : NORMAL;
    float2 uv     : TEXCOORD0;
};

struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

VSOut vs_main(VSIn v) {
    VSOut o;
    float4 wp = mul(float4(v.pos, 1.0), World);
    o.pos = mul(wp, ViewProj);
    o.uv = v.uv;
    return o;
}

float4 ps_main(VSOut i) : SV_TARGET {
    float r = i.uv.x;
    if (AtmoColorStr.x > 0.5) {
        // Crisp narrow icy-blue Uranus ring system
        float bands = 0.58 + 0.24 * sin(r * 52.0) + 0.14 * cos(r * 115.0);
        float narrow = smoothstep(0.04, 0.18, r) * (1.0 - smoothstep(0.58, 0.72, r));
        float alpha = saturate(narrow * bands * 0.88);
        float3 col = lerp(TintFlags.rgb * 0.92, TintFlags.rgb * 1.35, bands);
        return float4(saturate(col), alpha);
    }
    // Iconic Stellaris/Cassini Saturn C, B, Cassini Division, and A ring bands
    float cRing = smoothstep(0.00, 0.14, r) * (1.0 - smoothstep(0.16, 0.22, r)) * 0.45;
    float bRing = smoothstep(0.16, 0.23, r) * (1.0 - smoothstep(0.56, 0.61, r)) * 1.00;
    float aRing = smoothstep(0.66, 0.71, r) * (1.0 - smoothstep(0.93, 1.00, r)) * 0.78;
    float encke = 1.0 - 0.55 * exp(-pow((r - 0.85) * 46.0, 2.0));
    float fineBands = 0.80 + 0.13 * sin(r * 62.0) + 0.07 * cos(r * 145.0);
    float density = saturate((cRing + bRing + aRing * encke) * fineBands);
    float alpha = saturate(density * 0.94);
    float3 innerWarm = TintFlags.rgb * float3(1.18, 1.12, 0.98);
    float3 outerCool = TintFlags.rgb * float3(0.94, 0.92, 0.86);
    float3 col = lerp(outerCool, innerWarm, saturate(bRing + cRing * 0.5)) * (0.88 + 0.18 * fineBands);
    return float4(saturate(col), alpha);
}
)";

const char* kLineShaderHlsl = R"(
cbuffer LineCB : register(b0) {
    float4x4 ViewProj;
};

struct VSIn {
    float3 pos    : POSITION;
    float4 color  : COLOR0;
    float  across : TEXCOORD0;
};

struct VSOut {
    float4 pos    : SV_POSITION;
    float4 color  : COLOR0;
    float  across : TEXCOORD0;
};

VSOut vs_main(VSIn v) {
    VSOut o;
    o.pos = mul(float4(v.pos, 1.0), ViewProj);
    o.color = v.color;
    o.across = v.across;
    return o;
}

float4 ps_main(VSOut i) : SV_TARGET {
    // Silky Gaussian anti-aliased Stellaris orbit ribbon (ZERO 1px dotted aliasing!)
    float glow = exp(-i.across * i.across * 5.8);
    float core = exp(-i.across * i.across * 24.0) * 0.45;
    return float4(i.color.rgb * (1.0 + core), saturate(i.color.a * glow));
}
)";

bool compile_shader_str(const char* src, const char* entry, const char* target, ID3DBlob** out_blob, std::string& err) {
    ID3DBlob* err_blob = nullptr;
    HRESULT hr = D3DCompile(src, std::strlen(src), "pp_solar.hlsl", nullptr, nullptr,
                            entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL2, 0, out_blob, &err_blob);
    if (FAILED(hr) || !out_blob || !*out_blob) {
        if (err_blob && err_blob->GetBufferPointer()) {
            err.assign(static_cast<const char*>(err_blob->GetBufferPointer()), err_blob->GetBufferSize());
        } else {
            err = std::string("D3DCompile failed for ") + entry;
        }
        if (err_blob) err_blob->Release();
        return false;
    }
    if (err_blob) err_blob->Release();
    return true;
}

void build_uv_sphere(int stacks, int slices, std::vector<PlanetVertex>& verts, std::vector<uint32_t>& idx) {
    verts.clear();
    idx.clear();
    for (int y = 0; y <= stacks; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(stacks);
        const float phi = v * kPi;
        const float sin_p = std::sin(phi);
        const float cos_p = std::cos(phi);
        for (int x = 0; x <= slices; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(slices);
            const float theta = u * kTwoPi;
            const float nx = sin_p * std::cos(theta);
            const float ny = cos_p;
            const float nz = sin_p * std::sin(theta);
            verts.push_back({{nx, ny, nz}, {nx, ny, nz}, {u, v}});
        }
    }
    const int stride = slices + 1;
    for (int y = 0; y < stacks; ++y) {
        for (int x = 0; x < slices; ++x) {
            const uint32_t a = static_cast<uint32_t>(y * stride + x);
            const uint32_t b = a + 1;
            const uint32_t c = static_cast<uint32_t>((y + 1) * stride + x);
            const uint32_t d = c + 1;
            idx.push_back(a); idx.push_back(b); idx.push_back(c);
            idx.push_back(b); idx.push_back(d); idx.push_back(c);
        }
    }
}

void build_ring_mesh(int slices, std::vector<PlanetVertex>& verts, std::vector<uint32_t>& idx) {
    verts.clear();
    idx.clear();
    for (int i = 0; i <= slices; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(slices);
        const float a = t * kTwoPi;
        const float ca = std::cos(a), sa = std::sin(a);
        verts.push_back({{ca * 1.0f, 0.0f, sa * 1.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, t}});
        verts.push_back({{ca * 1.88f, 0.0f, sa * 1.88f}, {0.0f, 1.0f, 0.0f}, {1.0f, t}});
    }
    for (int i = 0; i < slices; ++i) {
        const uint32_t base = static_cast<uint32_t>(i * 2);
        idx.push_back(base);     idx.push_back(base + 1); idx.push_back(base + 2);
        idx.push_back(base + 1); idx.push_back(base + 3); idx.push_back(base + 2);
    }
}

inline float saturate_f(float x) { return clampf(x, 0.0f, 1.0f); }

ID3D11ShaderResourceView* create_procedural_planet_tex(ID3D11Device* dev, BodyId id) {
    const int W = (id == BodyId::Earth || id == BodyId::Moon) ? 512 : 256;
    const int H = W / 2;
    std::vector<uint8_t> rgba(static_cast<size_t>(W) * static_cast<size_t>(H) * 4u);

    for (int y = 0; y < H; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(H);
        const float phi = v * kPi;
        const float lat = 0.5f * kPi - phi; // +pi/2 north, -pi/2 south
        const float sin_p = std::sin(phi), cos_p = std::cos(phi);
        for (int x = 0; x < W; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(W);
            const float theta = u * kTwoPi;
            const Vec3 n = {sin_p * std::cos(theta), cos_p, sin_p * std::sin(theta)};

            float r = 0.5f, g = 0.5f, b = 0.5f, a = 1.0f;
            if (id == BodyId::Sun) {
                float gran = fbm3(n * 8.0f, 4);
                r = 1.0f; g = 0.65f + 0.35f * gran; b = 0.25f + 0.45f * gran;
            } else if (id == BodyId::Earth) {
                // Natural clean Earth (zero political colors!): continents + oceans + polar ice + cloud mask in A
                float cont = fbm3(n * 2.8f + Vec3{1.7f, -0.9f, 2.3f}, 5);
                float detail = fbm3(n * 9.0f + Vec3{4.1f, 2.2f, -1.5f}, 4);
                float abs_lat = std::fabs(lat) / (0.5f * kPi);
                float ice = smoothstep(0.76f, 0.89f, abs_lat + (detail - 0.5f) * 0.14f);
                if (cont > 0.51f) {
                    float elev = saturate_f((cont - 0.51f) * 4.5f);
                    float arid = smoothstep(0.10f, 0.36f, abs_lat) * (1.0f - smoothstep(0.38f, 0.62f, abs_lat));
                    float dry = arid * smoothstep(0.42f, 0.68f, detail);
                    Vec3 lush = {0.13f, 0.33f, 0.14f};
                    Vec3 desert = {0.62f, 0.53f, 0.35f};
                    Vec3 mountain = {0.42f, 0.39f, 0.35f};
                    Vec3 land = lerp3(lush, desert, dry);
                    land = lerp3(land, mountain, smoothstep(0.55f, 0.92f, elev));
                    r = land.x; g = land.y; b = land.z;
                } else {
                    float depth = clampf((0.51f - cont) * 3.8f, 0.0f, 1.0f);
                    r = lerpf(0.05f, 0.012f, depth);
                    g = lerpf(0.22f, 0.055f, depth);
                    b = lerpf(0.42f, 0.17f,  depth);
                }
                r = lerpf(r, 0.92f, ice);
                g = lerpf(g, 0.95f, ice);
                b = lerpf(b, 0.98f, ice);
                float cloud_raw = fbm3(Vec3{n.x * 4.2f, n.y * 5.8f, n.z * 4.2f} + Vec3{8.2f, 1.1f, -3.7f}, 4);
                a = smoothstep(0.50f, 0.78f, cloud_raw);
            } else if (id == BodyId::Moon) {
                float mare = fbm3(n * 2.4f + Vec3{-1.2f, 0.5f, 1.8f}, 5);
                float cr = fbm3(n * 11.0f, 4);
                float dark_mare = smoothstep(0.48f, 0.62f, mare) * smoothstep(-0.2f, 0.6f, n.z);
                float lum = lerpf(0.56f, 0.28f, dark_mare) + (cr - 0.5f) * 0.22f;
                lum = clampf(lum, 0.14f, 0.85f);
                r = lum * 0.98f; g = lum * 0.99f; b = lum * 1.02f;
            } else if (id == BodyId::Mercury) {
                float c = fbm3(n * 7.5f, 4);
                float cr = fbm3(n * 18.0f + Vec3{2.1f, -1.4f, 0.9f}, 3);
                float l = 0.46f + c * 0.34f + (cr - 0.5f) * 0.14f;
                r = l * 1.05f; g = l * 0.99f; b = l * 0.92f;
            } else if (id == BodyId::Venus) {
                float swirl = fbm3(Vec3{n.x * 3.0f, n.y * 8.0f, n.z * 3.0f}, 4);
                r = 0.82f + 0.14f * swirl; g = 0.68f + 0.16f * swirl; b = 0.42f + 0.12f * swirl;
            } else if (id == BodyId::Mars) {
                float m = fbm3(n * 4.2f, 5);
                float cap = smoothstep(0.84f, 0.94f, std::fabs(lat) / (0.5f * kPi));
                r = lerpf(0.48f + 0.34f * m, 0.92f, cap);
                g = lerpf(0.20f + 0.20f * m, 0.90f, cap);
                b = lerpf(0.12f + 0.12f * m, 0.88f, cap);
            } else if (id == BodyId::Jupiter) {
                float turb = fbm3(Vec3{n.x * 4.0f, n.y * 12.0f, n.z * 4.0f}, 4);
                float band = 0.5f + 0.5f * std::sin(lat * 18.0f + turb * 3.2f);
                Vec3 c1 = {0.78f, 0.62f, 0.44f};
                Vec3 c2 = {0.90f, 0.84f, 0.72f};
                Vec3 c3 = {0.58f, 0.36f, 0.24f};
                Vec3 j = lerp3(c1, c2, band);
                j = lerp3(j, c3, smoothstep(0.60f, 0.88f, turb) * 0.45f);
                // Great Red Spot
                float spot_d = std::hypot((u - 0.35f) * 3.5f, (lat + 0.36f) * 3.2f);
                float spot = smoothstep(0.32f, 0.08f, spot_d);
                j = lerp3(j, {0.82f, 0.34f, 0.22f}, spot * 0.8f);
                r = j.x; g = j.y; b = j.z;
            } else if (id == BodyId::Saturn) {
                float turb = fbm3(Vec3{n.x * 2.5f, n.y * 9.0f, n.z * 2.5f}, 4);
                float band = 0.5f + 0.5f * std::sin(lat * 14.0f + turb * 1.4f);
                r = lerpf(0.76f, 0.90f, band);
                g = lerpf(0.68f, 0.84f, band);
                b = lerpf(0.48f, 0.65f, band);
            } else if (id == BodyId::Uranus) {
                float s = fbm3(Vec3{n.x * 2.0f, n.y * 5.0f, n.z * 2.0f}, 3);
                r = 0.48f + 0.10f * s; g = 0.78f + 0.10f * s; b = 0.84f + 0.08f * s;
            } else {
                float s = fbm3(Vec3{n.x * 3.0f, n.y * 8.0f, n.z * 3.0f}, 4);
                r = 0.16f + 0.12f * s; g = 0.32f + 0.16f * s; b = 0.74f + 0.20f * s;
            }

            const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(W) + static_cast<size_t>(x)) * 4u;
            rgba[idx + 0] = static_cast<uint8_t>(clampf(r, 0.0f, 1.0f) * 255.0f);
            rgba[idx + 1] = static_cast<uint8_t>(clampf(g, 0.0f, 1.0f) * 255.0f);
            rgba[idx + 2] = static_cast<uint8_t>(clampf(b, 0.0f, 1.0f) * 255.0f);
            rgba[idx + 3] = static_cast<uint8_t>(clampf(a, 0.0f, 1.0f) * 255.0f);
        }
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(W);
    td.Height = static_cast<UINT>(H);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = rgba.data();
    init.SysMemPitch = static_cast<UINT>(W * 4);

    ID3D11Texture2D* tex = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, &init, &tex)) || !tex) return nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    dev->CreateShaderResourceView(tex, nullptr, &srv);
    tex->Release();
    return srv;
}

} // namespace

struct SolarRenderer::GpuState {
    ID3D11VertexShader* sky_vs = nullptr;
    ID3D11PixelShader*  sky_ps = nullptr;
    ID3D11Buffer*       sky_cb = nullptr;

    ID3D11VertexShader* planet_vs = nullptr;
    ID3D11PixelShader*  planet_ps = nullptr;
    ID3D11InputLayout*  planet_il = nullptr;
    ID3D11Buffer*       planet_cb = nullptr;
    ID3D11Buffer*       sphere_vb = nullptr;
    ID3D11Buffer*       sphere_ib = nullptr;
    UINT                sphere_index_count = 0;

    ID3D11VertexShader* ring_vs = nullptr;
    ID3D11PixelShader*  ring_ps = nullptr;
    ID3D11VertexShader* atmo_vs = nullptr;
    ID3D11PixelShader*  atmo_ps = nullptr;
    ID3D11Buffer*       ring_vb = nullptr;
    ID3D11Buffer*       ring_ib = nullptr;
    UINT                ring_index_count = 0;

    ID3D11VertexShader* line_vs = nullptr;
    ID3D11PixelShader*  line_ps = nullptr;
    ID3D11InputLayout*  line_il = nullptr;
    ID3D11Buffer*       line_cb = nullptr;
    ID3D11Buffer*       line_vb = nullptr;
    UINT                line_vb_cap = 2048;

    ID3D11SamplerState*      linear_wrap = nullptr;
    ID3D11RasterizerState*   rs_cull_back = nullptr;
    ID3D11RasterizerState*   rs_cull_front = nullptr;
    ID3D11RasterizerState*   rs_cull_none = nullptr;
    ID3D11DepthStencilState* dss_depth_rw = nullptr;
    ID3D11DepthStencilState* dss_depth_off = nullptr;
    ID3D11DepthStencilState* dss_depth_ro = nullptr;
    ID3D11BlendState*        bs_opaque = nullptr;
    ID3D11BlendState*        bs_alpha = nullptr;
    ID3D11BlendState*        bs_additive = nullptr;

    std::array<ID3D11ShaderResourceView*, SolarEphemeris::kBodyCount> body_srvs{};

    void release() {
        auto rel = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
        rel(sky_vs); rel(sky_ps); rel(sky_cb);
        rel(planet_vs); rel(planet_ps); rel(planet_il); rel(planet_cb);
        rel(sphere_vb); rel(sphere_ib);
        rel(ring_vs); rel(ring_ps); rel(atmo_vs); rel(atmo_ps); rel(ring_vb); rel(ring_ib);
        rel(line_vs); rel(line_ps); rel(line_il); rel(line_cb); rel(line_vb);
        rel(linear_wrap); rel(rs_cull_back); rel(rs_cull_front); rel(rs_cull_none);
        rel(dss_depth_rw); rel(dss_depth_off); rel(dss_depth_ro);
        rel(bs_opaque); rel(bs_alpha); rel(bs_additive);
        for (auto*& s : body_srvs) rel(s);
    }
};

SolarRenderer::~SolarRenderer() {
    shutdown_dx11();
}

bool SolarRenderer::init_dx11(ID3D11Device* device, const std::string& /*assets_root*/, std::string& err) {
    if (ready_) return true;
    if (!device) { err = "Null D3D11 device"; return false; }

    auto* g = new GpuState();
    auto fail = [&](const std::string& msg) -> bool {
        err = msg;
        g->release();
        delete g;
        return false;
    };

    ID3DBlob* vsb = nullptr;
    ID3DBlob* psb = nullptr;

    // 1. Sky shader
    if (!compile_shader_str(kSkyShaderHlsl, "vs_main", "vs_5_0", &vsb, err)) return fail(err);
    if (FAILED(device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g->sky_vs))) {
        vsb->Release(); return fail("CreateVertexShader(sky) failed");
    }
    vsb->Release(); vsb = nullptr;
    if (!compile_shader_str(kSkyShaderHlsl, "ps_main", "ps_5_0", &psb, err)) return fail(err);
    if (FAILED(device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g->sky_ps))) {
        psb->Release(); return fail("CreatePixelShader(sky) failed");
    }
    psb->Release(); psb = nullptr;

    // 2. Planet shader + InputLayout
    if (!compile_shader_str(kPlanetShaderHlsl, "vs_main", "vs_5_0", &vsb, err)) return fail(err);
    if (FAILED(device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g->planet_vs))) {
        vsb->Release(); return fail("CreateVertexShader(planet) failed");
    }
    D3D11_INPUT_ELEMENT_DESC p_elems[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (FAILED(device->CreateInputLayout(p_elems, 3, vsb->GetBufferPointer(), vsb->GetBufferSize(), &g->planet_il))) {
        vsb->Release(); return fail("CreateInputLayout(planet) failed");
    }
    vsb->Release(); vsb = nullptr;
    if (!compile_shader_str(kPlanetShaderHlsl, "ps_main", "ps_5_0", &psb, err)) return fail(err);
    if (FAILED(device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g->planet_ps))) {
        psb->Release(); return fail("CreatePixelShader(planet) failed");
    }
    psb->Release(); psb = nullptr;

    // 3. Saturn/Uranus ring shader + Stellaris volumetric atmosphere/star-corona outer shell shader
    if (!compile_shader_str(kRingShaderHlsl, "vs_main", "vs_5_0", &vsb, err)) return fail(err);
    device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g->ring_vs);
    vsb->Release(); vsb = nullptr;
    if (!compile_shader_str(kRingShaderHlsl, "ps_main", "ps_5_0", &psb, err)) return fail(err);
    device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g->ring_ps);
    psb->Release(); psb = nullptr;

    if (!compile_shader_str(kAtmoShellHlsl, "vs_main", "vs_5_0", &vsb, err)) return fail(err);
    device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g->atmo_vs);
    vsb->Release(); vsb = nullptr;
    if (!compile_shader_str(kAtmoShellHlsl, "ps_main", "ps_5_0", &psb, err)) return fail(err);
    device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g->atmo_ps);
    psb->Release(); psb = nullptr;

    // 4. Orbit lines shader
    if (!compile_shader_str(kLineShaderHlsl, "vs_main", "vs_5_0", &vsb, err)) return fail(err);
    device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g->line_vs);
    D3D11_INPUT_ELEMENT_DESC l_elems[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32_FLOAT,          0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    device->CreateInputLayout(l_elems, 3, vsb->GetBufferPointer(), vsb->GetBufferSize(), &g->line_il);
    vsb->Release(); vsb = nullptr;
    if (!compile_shader_str(kLineShaderHlsl, "ps_main", "ps_5_0", &psb, err)) return fail(err);
    device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g->line_ps);
    psb->Release(); psb = nullptr;

    // 5. Constant buffers
    auto make_cb = [&](UINT bytes, ID3D11Buffer** out) {
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = (bytes + 15u) & ~15u;
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        return SUCCEEDED(device->CreateBuffer(&bd, nullptr, out));
    };
    if (!make_cb(sizeof(SkyCB), &g->sky_cb) ||
        !make_cb(sizeof(PlanetCB), &g->planet_cb) ||
        !make_cb(sizeof(float) * 16, &g->line_cb)) {
        return fail("Failed creating SolarRenderer constant buffers");
    }

    // 6. Sphere & ring meshes
    std::vector<PlanetVertex> sv;
    std::vector<uint32_t> si;
    build_uv_sphere(36, 48, sv, si);
    g->sphere_index_count = static_cast<UINT>(si.size());
    {
        D3D11_BUFFER_DESC vbd{};
        vbd.ByteWidth = static_cast<UINT>(sv.size() * sizeof(PlanetVertex));
        vbd.Usage = D3D11_USAGE_IMMUTABLE;
        vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA init{sv.data(), 0, 0};
        device->CreateBuffer(&vbd, &init, &g->sphere_vb);

        D3D11_BUFFER_DESC ibd{};
        ibd.ByteWidth = static_cast<UINT>(si.size() * sizeof(uint32_t));
        ibd.Usage = D3D11_USAGE_IMMUTABLE;
        ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
        D3D11_SUBRESOURCE_DATA iinit{si.data(), 0, 0};
        device->CreateBuffer(&ibd, &iinit, &g->sphere_ib);
    }

    std::vector<PlanetVertex> rv;
    std::vector<uint32_t> ri;
    build_ring_mesh(96, rv, ri);
    g->ring_index_count = static_cast<UINT>(ri.size());
    {
        D3D11_BUFFER_DESC vbd{};
        vbd.ByteWidth = static_cast<UINT>(rv.size() * sizeof(PlanetVertex));
        vbd.Usage = D3D11_USAGE_IMMUTABLE;
        vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA init{rv.data(), 0, 0};
        device->CreateBuffer(&vbd, &init, &g->ring_vb);

        D3D11_BUFFER_DESC ibd{};
        ibd.ByteWidth = static_cast<UINT>(ri.size() * sizeof(uint32_t));
        ibd.Usage = D3D11_USAGE_IMMUTABLE;
        ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
        D3D11_SUBRESOURCE_DATA iinit{ri.data(), 0, 0};
        device->CreateBuffer(&ibd, &iinit, &g->ring_ib);
    }

    {
        D3D11_BUFFER_DESC lbd{};
        lbd.ByteWidth = g->line_vb_cap * sizeof(LineVertex);
        lbd.Usage = D3D11_USAGE_DYNAMIC;
        lbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        lbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        device->CreateBuffer(&lbd, nullptr, &g->line_vb);
    }

    // 7. States
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    device->CreateSamplerState(&sd, &g->linear_wrap);

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_BACK;
    rd.FrontCounterClockwise = FALSE;
    rd.DepthClipEnable = TRUE;
    device->CreateRasterizerState(&rd, &g->rs_cull_back);
    rd.CullMode = D3D11_CULL_FRONT;
    device->CreateRasterizerState(&rd, &g->rs_cull_front);
    rd.CullMode = D3D11_CULL_NONE;
    device->CreateRasterizerState(&rd, &g->rs_cull_none);

    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable = TRUE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dsd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    device->CreateDepthStencilState(&dsd, &g->dss_depth_rw);
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    device->CreateDepthStencilState(&dsd, &g->dss_depth_ro);
    dsd.DepthEnable = FALSE;
    device->CreateDepthStencilState(&dsd, &g->dss_depth_off);

    D3D11_BLEND_DESC bsd{};
    bsd.RenderTarget[0].BlendEnable = FALSE;
    bsd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    device->CreateBlendState(&bsd, &g->bs_opaque);
    bsd.RenderTarget[0].BlendEnable = TRUE;
    bsd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bsd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bsd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bsd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bsd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bsd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    device->CreateBlendState(&bsd, &g->bs_alpha);
    bsd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bsd.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
    bsd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    device->CreateBlendState(&bsd, &g->bs_additive);

    // 8. Procedural PBR planet textures
    for (size_t i = 0; i < SolarEphemeris::kBodyCount; ++i) {
        g->body_srvs[i] = create_procedural_planet_tex(device, static_cast<BodyId>(i));
    }

    gpu_ = g;
    ready_ = true;
    return true;
}

void SolarRenderer::shutdown_dx11() {
    if (gpu_) {
        gpu_->release();
        delete gpu_;
        gpu_ = nullptr;
    }
    ready_ = false;
}

void SolarRenderer::render_planet_sky(ID3D11DeviceContext* ctx,
                                      uint32_t vp_w,
                                      uint32_t vp_h,
                                      const SolarEphemeris& eph,
                                      BodyId observer_body,
                                      const Vec3& cam_eye,
                                      const Mat4& view_proj_lh,
                                      float time_sec,
                                      bool depth_test_existing_world) {
    if (!ready_ || !gpu_ || !ctx || vp_w == 0 || vp_h == 0) return;

    // Strip camera world translation EXACTLY so skybox rays & far-plane celestial bodies
    // are strictly centered at camera origin (0,0,0), even when HOI4 cam_eye is (2961, 806, 1407)!
    const Mat4 rot_vp = Mat4::translation(cam_eye) * view_proj_lh;
    const Vec3 obs_pos = eph.state(observer_body).position;
    const Vec3 sun_dir = normalize(eph.state(BodyId::Sun).position - obs_pos);

    {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(gpu_->sky_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) && mapped.pData) {
            SkyCB cb{};
            const float* a = rot_vp.m;
            float inv[16]{};
            inv[0]  =  a[5]*a[10]*a[15] - a[5]*a[11]*a[14] - a[9]*a[6]*a[15] + a[9]*a[7]*a[14] + a[13]*a[6]*a[11] - a[13]*a[7]*a[10];
            inv[4]  = -a[4]*a[10]*a[15] + a[4]*a[11]*a[14] + a[8]*a[6]*a[15] - a[8]*a[7]*a[14] - a[12]*a[6]*a[11] + a[12]*a[7]*a[10];
            inv[8]  =  a[4]*a[9]*a[15]  - a[4]*a[11]*a[13] - a[8]*a[5]*a[15] + a[8]*a[7]*a[13] + a[12]*a[5]*a[11] - a[12]*a[7]*a[9];
            inv[12] = -a[4]*a[9]*a[14]  + a[4]*a[10]*a[13] + a[8]*a[5]*a[14] - a[8]*a[6]*a[13] - a[12]*a[5]*a[10] + a[12]*a[6]*a[9];
            inv[1]  = -a[1]*a[10]*a[15] + a[1]*a[11]*a[14] + a[9]*a[2]*a[15] - a[9]*a[3]*a[14] - a[13]*a[2]*a[11] + a[13]*a[3]*a[10];
            inv[5]  =  a[0]*a[10]*a[15] - a[0]*a[11]*a[14] - a[8]*a[2]*a[15] + a[8]*a[3]*a[14] + a[12]*a[2]*a[11] - a[12]*a[3]*a[10];
            inv[9]  = -a[0]*a[9]*a[15]  + a[0]*a[11]*a[13] + a[8]*a[1]*a[15] - a[8]*a[3]*a[13] - a[12]*a[1]*a[11] + a[12]*a[3]*a[9];
            inv[13] =  a[0]*a[9]*a[14]  - a[0]*a[10]*a[13] - a[8]*a[1]*a[14] + a[8]*a[2]*a[13] + a[12]*a[1]*a[10] - a[12]*a[2]*a[9];
            inv[2]  =  a[1]*a[6]*a[15]  - a[1]*a[7]*a[14]  - a[5]*a[2]*a[15] + a[5]*a[3]*a[14] + a[13]*a[2]*a[7]  - a[13]*a[3]*a[6];
            inv[6]  = -a[0]*a[6]*a[15]  + a[0]*a[7]*a[14]  + a[4]*a[2]*a[15] - a[4]*a[3]*a[14] - a[12]*a[2]*a[7]  + a[12]*a[3]*a[6];
            inv[10] =  a[0]*a[5]*a[15]  - a[0]*a[7]*a[13]  - a[4]*a[1]*a[15] + a[4]*a[3]*a[13] + a[12]*a[1]*a[7]  - a[12]*a[3]*a[5];
            inv[14] = -a[0]*a[5]*a[14]  + a[0]*a[6]*a[13]  + a[4]*a[1]*a[14] - a[4]*a[2]*a[13] - a[12]*a[1]*a[6]  + a[12]*a[2]*a[5];
            inv[3]  = -a[1]*a[6]*a[11]  + a[1]*a[7]*a[10]  + a[5]*a[2]*a[11] - a[5]*a[3]*a[10] - a[9]*a[2]*a[7]   + a[9]*a[3]*a[6];
            inv[7]  =  a[0]*a[6]*a[11]  - a[0]*a[7]*a[10]  - a[4]*a[2]*a[11] + a[4]*a[3]*a[10] + a[8]*a[2]*a[7]   - a[8]*a[3]*a[6];
            inv[11] = -a[0]*a[5]*a[11]  + a[0]*a[7]*a[9]   + a[4]*a[1]*a[11] - a[4]*a[3]*a[9]  - a[8]*a[1]*a[7]   + a[8]*a[3]*a[5];
            inv[15] =  a[0]*a[5]*a[10]  - a[0]*a[6]*a[9]   - a[4]*a[1]*a[10] + a[4]*a[2]*a[9]  + a[8]*a[1]*a[6]   - a[8]*a[2]*a[5];
            float det = a[0]*inv[0] + a[1]*inv[4] + a[2]*inv[8] + a[3]*inv[12];
            if (!std::isfinite(det) || std::fabs(det) <= 1e-10f) {
                ctx->Unmap(gpu_->sky_cb, 0);
                return; // Abort cleanly rather than uploading singular InvRotVP (prevents NaN in HDR MainScene!)
            }
            {
                const float inv_det = 1.0f / det;
                Mat4 inv_m{};
                for (int i = 0; i < 16; ++i) {
                    const float v = inv[i] * inv_det;
                    inv_m.m[i] = std::isfinite(v) ? v : 0.0f;
                }
                const Mat4 t_inv = Mat4::transpose(inv_m);
                std::memcpy(cb.inv_rot_vp, t_inv.m, sizeof(cb.inv_rot_vp));
            }
            cb.sun_dir_and_time[0] = sun_dir.x;
            cb.sun_dir_and_time[1] = sun_dir.y;
            cb.sun_dir_and_time[2] = sun_dir.z;
            cb.sun_dir_and_time[3] = time_sec;
            cb.params[0] = static_cast<float>(vp_w) / std::max(1.0f, static_cast<float>(vp_h));
            cb.params[1] = 1.0f;
            cb.params[2] = (observer_body == BodyId::Moon) ? 1.0f : 0.85f;
            cb.params[3] = depth_test_existing_world ? 1.0f : 0.0f; // HDR MainScene zero-bloom alpha!
            std::memcpy(mapped.pData, &cb, sizeof(cb));
            ctx->Unmap(gpu_->sky_cb, 0);
        }
    }

    // For Earth SKY_BACKDROP (depth_test_existing_world=true), HOI4's instrumented sky.shader ALREADY
    // painted our exact Stellaris starfield & galactic nebula on every outer-space pixel of MainScene!
    // Only draw the fullscreen sky quad in standalone Moon / Solar views; in Earth view skip straight to
    // drawing 3D cross-planet celestial bodies (Moon, Sun, planets) behind Earth's curved horizon!
    if (!depth_test_existing_world) {
        ctx->OMSetDepthStencilState(gpu_->dss_depth_off, 0);
        ctx->OMSetBlendState(gpu_->bs_opaque, nullptr, 0xFFFFFFFFu);
        ctx->RSSetState(gpu_->rs_cull_none);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(gpu_->sky_vs, nullptr, 0);
        ctx->PSSetShader(gpu_->sky_ps, nullptr, 0);
        ctx->VSSetConstantBuffers(0, 1, &gpu_->sky_cb);
        ctx->PSSetConstantBuffers(0, 1, &gpu_->sky_cb);
        ctx->Draw(3, 0);
    } else {
        ctx->OMSetDepthStencilState(gpu_->dss_depth_ro, 0);
        ctx->OMSetBlendState(gpu_->bs_opaque, nullptr, 0xFFFFFFFFu);
    }

    // 2. Render visible other celestial bodies in the sky (Earth from Moon, Moon/Sun/planets from Earth!)
    // Use camera-relative coordinates (origin=0) with rot_vp and pin to far plane when depth-testing Earth!
    const auto sky_bodies = eph.compute_sky_bodies_from(observer_body);
    const float sky_dist = 180.0f;

    UINT stride = sizeof(PlanetVertex);
    UINT offset = 0;
    ctx->IASetInputLayout(gpu_->planet_il);
    ctx->IASetVertexBuffers(0, 1, &gpu_->sphere_vb, &stride, &offset);
    ctx->IASetIndexBuffer(gpu_->sphere_ib, DXGI_FORMAT_R32_UINT, 0);
    ctx->VSSetShader(gpu_->planet_vs, nullptr, 0);
    ctx->PSSetShader(gpu_->planet_ps, nullptr, 0);
    ctx->PSSetSamplers(0, 1, &gpu_->linear_wrap);
    ctx->RSSetState(gpu_->rs_cull_back);

    const Mat4 rot_vp_t = Mat4::transpose(rot_vp);
    for (const auto& sb : sky_bodies) {
        const auto& def = eph.def(sb.id);
        const float r = std::tan(sb.apparent_radius) * sky_dist;
        const Vec3 pos = sb.direction * sky_dist;
        const Mat4 world = Mat4::scaling(r, r, r) *
                           Mat4::rotation_y(sb.spin_angle) *
                           Mat4::rotation_z(def.axial_tilt) *
                           Mat4::translation(pos);
        const Mat4 world_t = Mat4::transpose(world);

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(gpu_->planet_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) && mapped.pData) {
            PlanetCB cb{};
            std::memcpy(cb.world, world_t.m, sizeof(cb.world));
            std::memcpy(cb.view_proj, rot_vp_t.m, sizeof(cb.view_proj));
            cb.sun_dir_and_emissive[0] = sb.sun_dir.x;
            cb.sun_dir_and_emissive[1] = sb.sun_dir.y;
            cb.sun_dir_and_emissive[2] = sb.sun_dir.z;
            cb.sun_dir_and_emissive[3] = sb.is_sun ? 1.0f : 0.0f;
            cb.cam_pos_and_time[0] = 0.0f;
            cb.cam_pos_and_time[1] = 0.0f;
            cb.cam_pos_and_time[2] = 0.0f;
            cb.cam_pos_and_time[3] = time_sec;
            cb.atmo_color_and_str[0] = def.atmosphere_rgb[0];
            cb.atmo_color_and_str[1] = def.atmosphere_rgb[1];
            cb.atmo_color_and_str[2] = def.atmosphere_rgb[2];
            cb.atmo_color_and_str[3] = def.atmosphere_strength;
            cb.tint_and_flags[0] = 1.0f;
            cb.tint_and_flags[1] = 1.0f;
            cb.tint_and_flags[2] = 1.0f;
            cb.tint_and_flags[3] = (sb.id == BodyId::Earth) ? 1.0f : 0.0f;
            cb.extra_params[0] = depth_test_existing_world ? 1.0f : 0.0f;
            std::memcpy(mapped.pData, &cb, sizeof(cb));
            ctx->Unmap(gpu_->planet_cb, 0);
        }
        ID3D11ShaderResourceView* srv = gpu_->body_srvs[static_cast<size_t>(sb.id)];
        ctx->VSSetConstantBuffers(0, 1, &gpu_->planet_cb);
        ctx->PSSetConstantBuffers(0, 1, &gpu_->planet_cb);
        ctx->PSSetShaderResources(0, 1, &srv);
        ctx->DrawIndexed(gpu_->sphere_index_count, 0, 0);
    }
}

void SolarRenderer::render_solar_system(ID3D11DeviceContext* ctx,
                                        ID3D11RenderTargetView* rtv,
                                        ID3D11DepthStencilView* dsv,
                                        uint32_t vp_w,
                                        uint32_t vp_h,
                                        const SolarEphemeris& eph,
                                        const SolarCamera& cam,
                                        BodyId hovered_body,
                                        BodyId selected_body,
                                        float time_sec) {
    if (!ready_ || !gpu_ || !ctx || !rtv || !dsv || vp_w == 0 || vp_h == 0) return;

    const float clear_col[4] = {0.005f, 0.008f, 0.017f, 1.0f};
    ctx->ClearRenderTargetView(rtv, clear_col);
    ctx->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);

    const float aspect = static_cast<float>(vp_w) / std::max(1.0f, static_cast<float>(vp_h));
    const Vec3 eye = cam.eye_position();
    const Mat4 view = Mat4::look_at_lh(eye, cam.target, {0.0f, 1.0f, 0.0f});
    const Mat4 proj = Mat4::perspective_fov_lh(cam.fov_y, aspect, 0.25f, 1200.0f);
    const Mat4 vp = view * proj;
    const Mat4 vp_t = Mat4::transpose(vp);

    // 1. Deep-space starfield & Milky Way backdrop (no duplicate planets since real 3D bodies are drawn right after!)
    {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(gpu_->sky_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) && mapped.pData) {
            SkyCB cb{};
            // Build rotation-only viewProj inverse for infinite starfield
            const Mat4 view_rot = Mat4::look_at_lh({0.0f, 0.0f, 0.0f}, normalize(cam.target - eye), {0.0f, 1.0f, 0.0f});
            const Mat4 rot_vp = view_rot * proj;
            // Direct invert of rot_vp
            const float* a = rot_vp.m;
            float inv[16]{};
            inv[0]  =  a[5]*a[10]*a[15] - a[5]*a[11]*a[14] - a[9]*a[6]*a[15] + a[9]*a[7]*a[14] + a[13]*a[6]*a[11] - a[13]*a[7]*a[10];
            inv[4]  = -a[4]*a[10]*a[15] + a[4]*a[11]*a[14] + a[8]*a[6]*a[15] - a[8]*a[7]*a[14] - a[12]*a[6]*a[11] + a[12]*a[7]*a[10];
            inv[8]  =  a[4]*a[9]*a[15]  - a[4]*a[11]*a[13] - a[8]*a[5]*a[15] + a[8]*a[7]*a[13] + a[12]*a[5]*a[11] - a[12]*a[7]*a[9];
            inv[12] = -a[4]*a[9]*a[14]  + a[4]*a[10]*a[13] + a[8]*a[5]*a[14] - a[8]*a[6]*a[13] - a[12]*a[5]*a[10] + a[12]*a[6]*a[9];
            inv[1]  = -a[1]*a[10]*a[15] + a[1]*a[11]*a[14] + a[9]*a[2]*a[15] - a[9]*a[3]*a[14] - a[13]*a[2]*a[11] + a[13]*a[3]*a[10];
            inv[5]  =  a[0]*a[10]*a[15] - a[0]*a[11]*a[14] - a[8]*a[2]*a[15] + a[8]*a[3]*a[14] + a[12]*a[2]*a[11] - a[12]*a[3]*a[10];
            inv[9]  = -a[0]*a[9]*a[15]  + a[0]*a[11]*a[13] + a[8]*a[1]*a[15] - a[8]*a[3]*a[13] - a[12]*a[1]*a[11] + a[12]*a[3]*a[9];
            inv[13] =  a[0]*a[9]*a[14]  - a[0]*a[10]*a[13] - a[8]*a[1]*a[14] + a[8]*a[2]*a[13] + a[12]*a[1]*a[10] - a[12]*a[2]*a[9];
            inv[2]  =  a[1]*a[6]*a[15]  - a[1]*a[7]*a[14]  - a[5]*a[2]*a[15] + a[5]*a[3]*a[14] + a[13]*a[2]*a[7]  - a[13]*a[3]*a[6];
            inv[6]  = -a[0]*a[6]*a[15]  + a[0]*a[7]*a[14]  + a[4]*a[2]*a[15] - a[4]*a[3]*a[14] - a[12]*a[2]*a[7]  + a[12]*a[3]*a[6];
            inv[10] =  a[0]*a[5]*a[15]  - a[0]*a[7]*a[13]  - a[4]*a[1]*a[15] + a[4]*a[3]*a[13] + a[12]*a[1]*a[7]  - a[12]*a[3]*a[5];
            inv[14] = -a[0]*a[5]*a[14]  + a[0]*a[6]*a[13]  + a[4]*a[1]*a[14] - a[4]*a[2]*a[13] - a[12]*a[1]*a[6]  + a[12]*a[2]*a[5];
            inv[3]  = -a[1]*a[6]*a[11]  + a[1]*a[7]*a[10]  + a[5]*a[2]*a[11] - a[5]*a[3]*a[10] - a[9]*a[2]*a[7]   + a[9]*a[3]*a[6];
            inv[7]  =  a[0]*a[6]*a[11]  - a[0]*a[7]*a[10]  - a[4]*a[2]*a[11] + a[4]*a[3]*a[10] + a[8]*a[2]*a[7]   - a[8]*a[3]*a[6];
            inv[11] = -a[0]*a[5]*a[11]  + a[0]*a[7]*a[9]   + a[4]*a[1]*a[11] - a[4]*a[3]*a[9]  - a[8]*a[1]*a[7]   + a[8]*a[3]*a[5];
            inv[15] =  a[0]*a[5]*a[10]  - a[0]*a[6]*a[9]   - a[4]*a[1]*a[10] + a[4]*a[2]*a[9]  + a[8]*a[1]*a[6]   - a[8]*a[2]*a[5];
            float det = a[0]*inv[0] + a[1]*inv[4] + a[2]*inv[8] + a[3]*inv[12];
            if (std::fabs(det) > 1e-8f) {
                Mat4 im{};
                for (int i = 0; i < 16; ++i) im.m[i] = inv[i] / det;
                const Mat4 it = Mat4::transpose(im);
                std::memcpy(cb.inv_rot_vp, it.m, sizeof(cb.inv_rot_vp));
            }
            const Vec3 to_sun = normalize(Vec3{0.0f, 0.0f, 0.0f} - eye);
            cb.sun_dir_and_time[0] = to_sun.x;
            cb.sun_dir_and_time[1] = to_sun.y;
            cb.sun_dir_and_time[2] = to_sun.z;
            cb.sun_dir_and_time[3] = time_sec;
            cb.params[0] = aspect;
            cb.params[1] = std::tan(cam.fov_y * 0.5f);
            cb.params[2] = 1.0f;
            std::memcpy(mapped.pData, &cb, sizeof(cb));
            ctx->Unmap(gpu_->sky_cb, 0);
        }
        ctx->OMSetDepthStencilState(gpu_->dss_depth_off, 0);
        ctx->OMSetBlendState(gpu_->bs_opaque, nullptr, 0xFFFFFFFFu);
        ctx->RSSetState(gpu_->rs_cull_none);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(gpu_->sky_vs, nullptr, 0);
        ctx->PSSetShader(gpu_->sky_ps, nullptr, 0);
        ctx->VSSetConstantBuffers(0, 1, &gpu_->sky_cb);
        ctx->PSSetConstantBuffers(0, 1, &gpu_->sky_cb);
        ctx->Draw(3, 0);
    }

    // 2. Smooth Anti-Aliased Stellaris Glowing Orbit Ribbons (ZERO 1px dotted lines!)
    {
        D3D11_MAPPED_SUBRESOURCE lcb{};
        if (SUCCEEDED(ctx->Map(gpu_->line_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &lcb)) && lcb.pData) {
            std::memcpy(lcb.pData, vp_t.m, sizeof(float) * 16);
            ctx->Unmap(gpu_->line_cb, 0);
        }
        ctx->OMSetDepthStencilState(gpu_->dss_depth_ro, 0);
        ctx->OMSetBlendState(gpu_->bs_alpha, nullptr, 0xFFFFFFFFu);
        ctx->RSSetState(gpu_->rs_cull_none);
        ctx->IASetInputLayout(gpu_->line_il);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ctx->VSSetShader(gpu_->line_vs, nullptr, 0);
        ctx->PSSetShader(gpu_->line_ps, nullptr, 0);
        ctx->VSSetConstantBuffers(0, 1, &gpu_->line_cb);

        UINT lstride = sizeof(LineVertex), loff = 0;
        ctx->IASetVertexBuffers(0, 1, &gpu_->line_vb, &lstride, &loff);

        for (size_t i = 0; i < SolarEphemeris::kBodyCount; ++i) {
            const BodyId bid = static_cast<BodyId>(i);
            const auto& d = eph.def(bid);
            if (d.orbit_radius <= 0.01f) continue;

            const auto pts = eph.sample_orbit_ring(bid, 160);
            if (pts.size() < 2 || pts.size() * 2 > gpu_->line_vb_cap) continue;

            const bool hi = (bid == hovered_body || bid == selected_body);
            const float alpha = hi ? 0.92f : (d.playable ? 0.58f : 0.32f);
            const float boost = hi ? 1.48f : 1.05f;
            const Vec3 bpos = eph.state(bid).position;
            const Vec3 center = (d.parent == BodyId::Count) ? Vec3{0.0f, 0.0f, 0.0f} : eph.state(d.parent).position;
            const float b_ang = std::atan2(bpos.z - center.z, bpos.x - center.x);
            const float tan_half_fov = std::tan(cam.fov_y * 0.5f);
            const float inv_vp_h = 1.0f / std::max(1.0f, static_cast<float>(vp_h));
            const float base_world_w = clampf(cam.distance * 0.0024f + d.orbit_radius * 0.0020f, 0.045f, 0.42f);

            D3D11_MAPPED_SUBRESOURCE vb_map{};
            if (SUCCEEDED(ctx->Map(gpu_->line_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &vb_map)) && vb_map.pData) {
                auto* dst = static_cast<LineVertex*>(vb_map.pData);
                const size_t npts = pts.size();
                for (size_t k = 0; k < npts; ++k) {
                    const size_t k_prev = (k == 0) ? (npts - 2) : (k - 1);
                    const size_t k_next = (k + 1 >= npts) ? 1 : (k + 1);
                    const Vec3 tangent = normalize(pts[k_next] - pts[k_prev]);
                    const Vec3 to_cam = eye - pts[k];
                    const float dist_cam = std::max(1.0f, length(to_cam));
                    Vec3 side = cross(tangent, to_cam * (1.0f / dist_cam));
                    if (length(side) < 1e-4f) {
                        side = normalize(pts[k] - center);
                    } else {
                        side = normalize(side);
                    }
                    // Camera-facing billboard ribbon with guaranteed >= 1.75px half-width eliminates grazing-angle stippling!
                    const float px_world = dist_cam * (2.0f * tan_half_fov) * inv_vp_h;
                    const float half_w = std::max(base_world_w, px_world * 1.75f) * (hi ? 1.45f : 1.0f);
                    const Vec3 out_p = pts[k] + side * half_w;
                    const Vec3 in_p  = pts[k] - side * half_w;

                    const float p_ang = std::atan2(pts[k].z - center.z, pts[k].x - center.x);
                    float da = b_ang - p_ang;
                    while (da < 0.0f) da += kTwoPi;
                    while (da >= kTwoPi) da -= kTwoPi;
                    const float trail = 0.46f + 0.54f * std::exp(-da * 1.10f);
                    const float r = std::min(1.0f, d.orbit_color_rgb[0] * boost * (0.85f + 0.35f * trail));
                    const float g = std::min(1.0f, d.orbit_color_rgb[1] * boost * (0.85f + 0.35f * trail));
                    const float b = std::min(1.0f, d.orbit_color_rgb[2] * boost * (0.85f + 0.35f * trail));
                    const float a = std::min(1.0f, alpha * trail);

                    dst[k * 2 + 0] = {{in_p.x, in_p.y, in_p.z}, {r, g, b, a}, -1.0f};
                    dst[k * 2 + 1] = {{out_p.x, out_p.y, out_p.z}, {r, g, b, a},  1.0f};
                }
                ctx->Unmap(gpu_->line_vb, 0);
                ctx->Draw(static_cast<UINT>(pts.size() * 2), 0);
            }
        }
    }

    // 3. All 10 celestial bodies (Sun + Earth natural + Moon + 7 placeholder planets)
    ctx->OMSetDepthStencilState(gpu_->dss_depth_rw, 0);
    ctx->OMSetBlendState(gpu_->bs_opaque, nullptr, 0xFFFFFFFFu);
    ctx->RSSetState(gpu_->rs_cull_back);
    ctx->IASetInputLayout(gpu_->planet_il);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    UINT pstride = sizeof(PlanetVertex), poff = 0;
    ctx->IASetVertexBuffers(0, 1, &gpu_->sphere_vb, &pstride, &poff);
    ctx->IASetIndexBuffer(gpu_->sphere_ib, DXGI_FORMAT_R32_UINT, 0);
    ctx->VSSetShader(gpu_->planet_vs, nullptr, 0);
    ctx->PSSetShader(gpu_->planet_ps, nullptr, 0);
    ctx->PSSetSamplers(0, 1, &gpu_->linear_wrap);

    auto body_tilt_mat = [](BodyId id, float axial_tilt) -> Mat4 {
        if (id == BodyId::Saturn) {
            // Iconic 3D Cassini tilt: opens ~40.8 deg toward the default solar view (vs 1.76 deg edge-on!)
            return Mat4::rotation_x(20.0f * kDeg2Rad) * Mat4::rotation_z(-24.0f * kDeg2Rad);
        }
        return Mat4::rotation_z(axial_tilt);
    };

    for (size_t i = 0; i < SolarEphemeris::kBodyCount; ++i) {
        const BodyId bid = static_cast<BodyId>(i);
        const auto& d = eph.def(bid);
        const auto& s = eph.state(bid);

        const Mat4 world = Mat4::scaling(d.visual_radius, d.visual_radius, d.visual_radius) *
                           Mat4::rotation_y(s.spin_angle) *
                           body_tilt_mat(bid, d.axial_tilt) *
                           Mat4::translation(s.position);
        const Mat4 world_t = Mat4::transpose(world);
        const Vec3 sun_dir = d.emissive ? Vec3{0.0f, 1.0f, 0.0f} : normalize(Vec3{0.0f, 0.0f, 0.0f} - s.position);

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(gpu_->planet_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) && mapped.pData) {
            PlanetCB cb{};
            std::memcpy(cb.world, world_t.m, sizeof(cb.world));
            std::memcpy(cb.view_proj, vp_t.m, sizeof(cb.view_proj));
            cb.sun_dir_and_emissive[0] = sun_dir.x;
            cb.sun_dir_and_emissive[1] = sun_dir.y;
            cb.sun_dir_and_emissive[2] = sun_dir.z;
            cb.sun_dir_and_emissive[3] = d.emissive ? 1.0f : 0.0f;
            cb.cam_pos_and_time[0] = eye.x;
            cb.cam_pos_and_time[1] = eye.y;
            cb.cam_pos_and_time[2] = eye.z;
            cb.cam_pos_and_time[3] = time_sec;
            cb.atmo_color_and_str[0] = d.atmosphere_rgb[0];
            cb.atmo_color_and_str[1] = d.atmosphere_rgb[1];
            cb.atmo_color_and_str[2] = d.atmosphere_rgb[2];
            cb.atmo_color_and_str[3] = d.atmosphere_strength;
            const float sel_boost = (bid == hovered_body || bid == selected_body) ? 1.14f : 1.0f;
            const float sat_damp  = (bid == BodyId::Saturn) ? 0.84f : 1.0f;
            cb.tint_and_flags[0] = sel_boost * sat_damp;
            cb.tint_and_flags[1] = sel_boost * sat_damp;
            cb.tint_and_flags[2] = sel_boost * sat_damp;
            cb.tint_and_flags[3] = (bid == BodyId::Earth) ? 1.0f : 0.0f;
            cb.extra_params[0] = 0.0f;
            cb.extra_params[1] = 1.0f; // True per-fragment radial point lighting from Sun at (0,0,0)!
            // Lower ambient on Jupiter/Saturn for crisp dramatic Stellaris terminators; bright rocky floor on Mercury/Moon!
            cb.extra_params[2] = (bid == BodyId::Jupiter || bid == BodyId::Saturn ||
                                  bid == BodyId::Uranus  || bid == BodyId::Neptune) ? 0.04f : 0.25f;
            std::memcpy(mapped.pData, &cb, sizeof(cb));
            ctx->Unmap(gpu_->planet_cb, 0);
        }

        ID3D11ShaderResourceView* srv = gpu_->body_srvs[i];
        ctx->VSSetConstantBuffers(0, 1, &gpu_->planet_cb);
        ctx->PSSetConstantBuffers(0, 1, &gpu_->planet_cb);
        ctx->PSSetShaderResources(0, 1, &srv);
        ctx->DrawIndexed(gpu_->sphere_index_count, 0, 0);
    }

    // 4. Translucent planetary rings (Saturn & Uranus)
    ctx->OMSetDepthStencilState(gpu_->dss_depth_ro, 0);
    ctx->OMSetBlendState(gpu_->bs_alpha, nullptr, 0xFFFFFFFFu);
    ctx->RSSetState(gpu_->rs_cull_none);
    ctx->IASetVertexBuffers(0, 1, &gpu_->ring_vb, &pstride, &poff);
    ctx->IASetIndexBuffer(gpu_->ring_ib, DXGI_FORMAT_R32_UINT, 0);
    ctx->VSSetShader(gpu_->ring_vs, nullptr, 0);
    ctx->PSSetShader(gpu_->ring_ps, nullptr, 0);

    for (BodyId bid : {BodyId::Saturn, BodyId::Uranus}) {
        const auto& d = eph.def(bid);
        const auto& s = eph.state(bid);
        const float r_scale = d.visual_radius * d.ring_inner;
        const Mat4 world = Mat4::scaling(r_scale, r_scale, r_scale) *
                           body_tilt_mat(bid, d.axial_tilt) *
                           Mat4::translation(s.position);
        const Mat4 world_t = Mat4::transpose(world);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(gpu_->planet_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) && mapped.pData) {
            PlanetCB cb{};
            std::memcpy(cb.world, world_t.m, sizeof(cb.world));
            std::memcpy(cb.view_proj, vp_t.m, sizeof(cb.view_proj));
            cb.atmo_color_and_str[0] = (bid == BodyId::Uranus) ? 1.0f : 0.0f;
            cb.tint_and_flags[0] = (bid == BodyId::Saturn) ? 0.90f : 0.62f;
            cb.tint_and_flags[1] = (bid == BodyId::Saturn) ? 0.82f : 0.86f;
            cb.tint_and_flags[2] = (bid == BodyId::Saturn) ? 0.64f : 0.90f;
            cb.tint_and_flags[3] = 1.0f;
            std::memcpy(mapped.pData, &cb, sizeof(cb));
            ctx->Unmap(gpu_->planet_cb, 0);
        }
        ctx->VSSetConstantBuffers(0, 1, &gpu_->planet_cb);
        ctx->PSSetConstantBuffers(0, 1, &gpu_->planet_cb);
        ctx->DrawIndexed(gpu_->ring_index_count, 0, 0);
    }

    // 5. Stellaris Volumetric Outer Star Corona & Planetary Atmosphere Shells (CullMode=FRONT + Additive!)
    if (gpu_->atmo_vs && gpu_->atmo_ps && gpu_->rs_cull_front && gpu_->bs_additive) {
        ctx->OMSetDepthStencilState(gpu_->dss_depth_ro, 0);
        ctx->OMSetBlendState(gpu_->bs_additive, nullptr, 0xFFFFFFFFu);
        ctx->RSSetState(gpu_->rs_cull_front);
        ctx->IASetVertexBuffers(0, 1, &gpu_->sphere_vb, &pstride, &poff);
        ctx->IASetIndexBuffer(gpu_->sphere_ib, DXGI_FORMAT_R32_UINT, 0);
        ctx->VSSetShader(gpu_->atmo_vs, nullptr, 0);
        ctx->PSSetShader(gpu_->atmo_ps, nullptr, 0);

        for (size_t i = 0; i < SolarEphemeris::kBodyCount; ++i) {
            const BodyId bid = static_cast<BodyId>(i);
            const auto& d = eph.def(bid);
            const auto& s = eph.state(bid);
            if (!d.emissive && d.atmosphere_strength < 0.08f) continue;

            const int passes = d.emissive ? 2 : 1;
            for (int pass = 0; pass < passes; ++pass) {
                const float shell_scale = d.emissive
                    ? (pass == 0 ? d.visual_radius * 1.28f : d.visual_radius * 1.88f)
                    : (d.visual_radius * 1.095f);
                const Mat4 world = Mat4::scaling(shell_scale, shell_scale, shell_scale) *
                                   Mat4::translation(s.position);
                const Mat4 world_t = Mat4::transpose(world);
                const Vec3 sun_dir = d.emissive ? Vec3{0.0f, 1.0f, 0.0f} : normalize(Vec3{0.0f, 0.0f, 0.0f} - s.position);

                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (SUCCEEDED(ctx->Map(gpu_->planet_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) && mapped.pData) {
                    PlanetCB cb{};
                    std::memcpy(cb.world, world_t.m, sizeof(cb.world));
                    std::memcpy(cb.view_proj, vp_t.m, sizeof(cb.view_proj));
                    cb.sun_dir_and_emissive[0] = sun_dir.x;
                    cb.sun_dir_and_emissive[1] = sun_dir.y;
                    cb.sun_dir_and_emissive[2] = sun_dir.z;
                    cb.sun_dir_and_emissive[3] = d.emissive ? 1.0f : 0.0f;
                    cb.cam_pos_and_time[0] = eye.x;
                    cb.cam_pos_and_time[1] = eye.y;
                    cb.cam_pos_and_time[2] = eye.z;
                    cb.cam_pos_and_time[3] = time_sec;
                    cb.atmo_color_and_str[0] = d.emissive ? 1.0f : d.atmosphere_rgb[0];
                    cb.atmo_color_and_str[1] = d.emissive ? (pass == 0 ? 0.86f : 0.56f) : d.atmosphere_rgb[1];
                    cb.atmo_color_and_str[2] = d.emissive ? (pass == 0 ? 0.42f : 0.14f) : d.atmosphere_rgb[2];
                    cb.atmo_color_and_str[3] = d.emissive ? (pass == 0 ? 1.25f : 0.42f) : (d.atmosphere_strength * 0.95f);
                    cb.tint_and_flags[0] = d.emissive ? (pass == 0 ? 2.4f : 5.0f) : ((bid == BodyId::Earth) ? 3.2f : 3.8f);
                    std::memcpy(mapped.pData, &cb, sizeof(cb));
                    ctx->Unmap(gpu_->planet_cb, 0);
                }
                ctx->VSSetConstantBuffers(0, 1, &gpu_->planet_cb);
                ctx->PSSetConstantBuffers(0, 1, &gpu_->planet_cb);
                ctx->DrawIndexed(gpu_->sphere_index_count, 0, 0);
            }
        }
    }
}

#else
SolarRenderer::~SolarRenderer() = default;
#endif

bool SolarRenderer::pick_body_screen(const SolarEphemeris& eph,
                                     const SolarCamera& cam,
                                     float vp_w,
                                     float vp_h,
                                     float mouse_x,
                                     float mouse_y,
                                     BodyId& out_body) const {
    const Vec3 eye = cam.eye_position();
    Vec3 ro{}, rd{};
    build_camera_ray_lh(eye, cam.target, {0.0f, 1.0f, 0.0f}, cam.fov_y, vp_w, vp_h, mouse_x, mouse_y, ro, rd);

    // 1. Direct 3D ray-sphere test (prefer closest hit)
    float best_t = 1e9f;
    bool hit = false;
    for (size_t i = 0; i < SolarEphemeris::kBodyCount; ++i) {
        const BodyId bid = static_cast<BodyId>(i);
        const auto& d = eph.def(bid);
        const auto& s = eph.state(bid);
        float t = 0.0f;
        if (ray_sphere_intersect(ro, rd, s.position, d.visual_radius * 1.25f, t) && t < best_t) {
            best_t = t;
            out_body = bid;
            hit = true;
        }
    }
    if (hit) return true;

    // 2. Generous 2D screen-space pick radius (24px) so small Moon & inner planets are effortless to click!
    const auto markers = project_body_markers(eph, cam, vp_w, vp_h);
    float best_px = 26.0f;
    for (const auto& m : markers) {
        if (!m.visible) continue;
        const float dist_px = std::hypot(mouse_x - m.screen.x, mouse_y - m.screen.y);
        const float pick_r = std::max(22.0f, m.screen_radius_px + 8.0f);
        if (dist_px < pick_r && dist_px < best_px) {
            best_px = dist_px;
            out_body = m.id;
            hit = true;
        }
    }
    return hit;
}

std::vector<ProjectedBodyMarker> SolarRenderer::project_body_markers(const SolarEphemeris& eph,
                                                                     const SolarCamera& cam,
                                                                     float vp_w,
                                                                     float vp_h) const {
    std::vector<ProjectedBodyMarker> out;
    out.reserve(SolarEphemeris::kBodyCount);

    const float aspect = vp_w / std::max(1.0f, vp_h);
    const Vec3 eye = cam.eye_position();
    const Mat4 view = Mat4::look_at_lh(eye, cam.target, {0.0f, 1.0f, 0.0f});
    const Mat4 proj = Mat4::perspective_fov_lh(cam.fov_y, aspect, 0.25f, 1200.0f);
    const Mat4 vp = view * proj;
    const float f_px = (vp_h * 0.5f) / std::tan(cam.fov_y * 0.5f);

    const Vec3 sun_pos = eph.state(BodyId::Sun).position;
    const float sun_rad = eph.def(BodyId::Sun).visual_radius;

    for (size_t i = 0; i < SolarEphemeris::kBodyCount; ++i) {
        const BodyId bid = static_cast<BodyId>(i);
        const auto& d = eph.def(bid);
        const auto& s = eph.state(bid);

        ProjectedBodyMarker m{};
        m.id = bid;
        m.playable = d.playable;
        float depth = 0.0f;
        if (project_point_lh(vp, s.position, vp_w, vp_h, m.screen, depth)) {
            const Vec3 to_body = s.position - eye;
            const float dist = std::max(0.5f, length(to_body));
            bool occluded_by_sun = false;
            if (bid != BodyId::Sun) {
                float t_sun = 0.0f;
                if (ray_sphere_intersect(eye, to_body * (1.0f / dist), sun_pos, sun_rad * 1.06f, t_sun) &&
                    t_sun < dist - d.visual_radius) {
                    occluded_by_sun = true;
                }
            }
            m.screen_radius_px = clampf((d.visual_radius / dist) * f_px, 6.0f, 220.0f);
            m.visible = !occluded_by_sun &&
                        (m.screen.x >= -80.0f && m.screen.x <= vp_w + 80.0f &&
                         m.screen.y >= -80.0f && m.screen.y <= vp_h + 80.0f);
        }
        out.push_back(m);
    }
    return out;
}

} // namespace pp
