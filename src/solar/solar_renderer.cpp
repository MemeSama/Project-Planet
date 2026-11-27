#include "solar/solar_renderer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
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

struct AsteroidInstance {
    float orbit_params[4]; // x=orbit_r, y=angle0, z=orbit_speed, w=y_offset
    float rot_scale[4];    // xyz=unit spin axis, w=scale
    float color_spin[4];   // rgb=albedo tint, w=spin_speed
};

struct alignas(16) PlanetCB {
    float world[16];
    float view_proj[16];
    float sun_dir_and_emissive[4]; // xyz=dir to sun, w=emissive(0/1)
    float cam_pos_and_time[4];     // xyz=cam world pos, w=time
    float atmo_color_and_str[4];   // rgb=atmo color, w=atmo strength
    float tint_and_flags[4];       // rgb=tint, w=is_earth_clouds(0/1)
    float extra_params[4];         // x=pin_far_plane(0/1), y=radial_sun, z=ambient_floor, w=reserved
    float sky_geo_dir[4];          // xyz=fixed celestial unit dir, w=sky_dist (>0 enables GPU-live Earth celestial lock)
    float sky_map_params[4];       // x=map_w, y=map_h, z=water_height, w=equator_ratio
    float sky_fallback_cam[4];     // xyz=fallback cam_eye, w=0
    float sky_fallback_look[4];    // xyz=fallback cam_look_dir, w=0
};

struct alignas(16) AsteroidCB {
    float view_proj[16];
    float cam_pos_and_time[4];     // xyz=cam_eye, w=sim_time (freezes on pause!)
    float sun_pos_and_belt[4];     // xyz=sun_pos, w=belt_visual_boost
};

struct alignas(16) SkyCB {
    float inv_rot_vp[16];
    float sun_dir_and_time[4];
    float params[4]; // x=aspect, y=fov_tan, z=milky_way_boost, w=hdr_main_scene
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

    // Rich Stellaris sapphire/teal + ionized rose-violet nebula clouds + warm golden galactic core
    float3 nebBlue   = float3(0.055, 0.145, 0.305);
    float3 nebTeal   = float3(0.045, 0.190, 0.255);
    float3 nebViolet = float3(0.245, 0.105, 0.295);
    float3 nebGold   = float3(0.420, 0.275, 0.145);
    float3 mwCol = lerp(nebBlue, nebTeal, smoothstep(0.25, 0.75, n1));
    mwCol = lerp(mwCol, nebViolet, smoothstep(0.38, 0.76, n2));
    mwCol = lerp(mwCol, nebGold, coreGlow * 0.82);
    float darkRift = 1.0 - 0.68 * exp(-galLat * galLat * 76.0) * dustLane;
    col += mwCol * band * nebMask * darkRift * (0.78 + 0.56 * Params.z);

    // Off-plane volumetric Stellaris emission & dust clouds (galaxy_nebula.shader inspired)
    float offNeb1 = saturate(noise3d(dir * 2.3 + float3(4.2, 1.1, 3.7)) - 0.42) * 2.1;
    float offNeb2 = saturate(noise3d(dir * 4.4 + float3(1.7, 6.3, 2.2)) - 0.48) * 1.9;
    float offNeb3 = saturate(noise3d(dir * 3.1 + float3(-2.5, 3.8, 5.4)) - 0.52) * 1.8;
    col += (float3(0.042, 0.095, 0.185) * offNeb1 +
            float3(0.135, 0.062, 0.165) * offNeb2 +
            float3(0.035, 0.125, 0.155) * offNeb3) * (0.58 + 0.38 * Params.z);

    // Multi-tier crisp Stellaris spectral pinpoint stars (O/B blue-white, G yellow-white, K/M warm amber)
    float s1 = star_layer(dir, 185.0, 0.955);
    float s2 = star_layer(dir, 325.0, 0.970) * 0.85;
    float s3 = star_layer(dir, 108.0, 0.984) * 1.48;
    float s4 = star_layer(dir, 56.0,  0.993) * 2.05;
    float3 starRnd = hash33(floor(dir * 185.0));
    float3 tint = lerp(float3(0.68, 0.86, 1.0), float3(1.0, 0.84, 0.58), starRnd.z);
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
// PL_NO_GLOBE_HOOK
cbuffer PlanetCB : register(b0) {
    float4x4 World;
    float4x4 ViewProj;
    float4   SunDirEmissive;
    float4   CamPosTime;
    float4   AtmoColorStr;
    float4   TintFlags;
    float4   ExtraParams;
    float4   SkyGeoDir;
    float4   SkyMapParams;
    float4   SkyFallbackCam;
    float4   SkyFallbackLook;
};

cbuffer HOI4LiveCommonCB : register(b1) {
    float4x4 HOI4_ViewProj;
    float4x4 HOI4_InvViewProj;
    float4   HOI4_Pad0[5];
    float3   HOI4_CamPos;
    float    HOI4_HdrRange;
    float3   HOI4_CamLookDir;
    float    HOI4_GlobalTime;
    float4   HOI4_FowParams;
    float4   HOI4_DayNightSun;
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
    float3 sunDir : TEXCOORD3;
};

float psky_eff_eq(float w, float h, float eqIn) {
    float eq = (eqIn > 0.05 && eqIn < 0.95) ? eqIn : (672.0 / 2048.0);
    float aspect = h / max(16.0, w);
    if (aspect <= 0.375) return eq;
    float tallEq = clamp(1.0 - (w * 0.260) / max(16.0, h), eq, 0.50);
    float t = smoothstep(0.375, 0.44, aspect);
    return lerp(eq, tallEq, t);
}

float psky_eff_scale(float h, float r, float effEq) {
    float maxSpan = max(effEq * h, (1.0 - effEq) * h);
    float capSpan = 1.85 * r;
    return (maxSpan > capSpan && maxSpan > 1.0) ? (capSpan / maxSpan) : 1.0;
}

float psky_flat_z_to_lat(float z, float w, float h, float r, float eqIn) {
    float effEq = psky_eff_eq(w, h, eqIn);
    float sc = psky_eff_scale(h, r, effEq);
    float zc = clamp(z, 0.0, h);
    return 2.0 * atan(exp(sc * (zc - effEq * h) / r)) - 1.57079632679;
}

float3 psky_rot_celestial(float3 g, float cf, float sf, float cl0, float sl0) {
    // Exact SO(3) rigid celestial-sphere rotation matching kEarthPolarCapHlsl & sky.shader (det = +1)
    float gx = -g.x;
    float gz =  g.z;
    float px = gx * cf - gz * sf;
    float py = gx * sf + gz * cf;
    float pz = g.y;
    return float3(px, py * cl0 + pz * sl0, -py * sl0 + pz * cl0);
}

VSOut vs_main(VSIn v) {
    VSOut o;
    o.uv = v.uv;
    if (SkyGeoDir.w > 0.5) {
        // GPU-live Earth celestial-sphere lock (0-frame lag, 360-deg Date-Line seamless, rigid with starfield!)
        bool useLive = (HOI4_CamPos.y > 5.0 && HOI4_CamPos.y < 40000.0 && length(HOI4_CamLookDir) > 0.5);
        float3 camPos  = useLive ? HOI4_CamPos : SkyFallbackCam.xyz;
        float3 camLook = useLive ? normalize(HOI4_CamLookDir) : normalize(SkyFallbackLook.xyz);

        float w  = (SkyMapParams.x > 16.0) ? SkyMapParams.x : 5632.0;
        float h  = (SkyMapParams.y > 16.0) ? SkyMapParams.y : 2048.0;
        float wh = SkyMapParams.z;
        float eq = (SkyMapParams.w > 0.05 && SkyMapParams.w < 0.95) ? SkyMapParams.w : (672.0 / 2048.0);
        float effEq = psky_eff_eq(w, h, eq);
        float r = w / 6.28318530718;

        float denom = max(0.05, -camLook.y);
        float tRay  = max(0.0, camPos.y - wh) / denom;
        float fx    = camPos.x + camLook.x * tRay;
        float fz    = clamp(camPos.z + camLook.z * tRay, -1200.0, h + 1200.0);

        float baseLat = psky_flat_z_to_lat(fz, w, h, r, eq);
        float orbitK  = smoothstep(650.0, 1550.0, camPos.y);
        float eqZ     = effEq * h;
        float sEnd    = clamp(camPos.y * 0.11, 20.0, max(40.0, eqZ - 40.0));
        float sStart  = max(sEnd + 40.0, min(eqZ, clamp(camPos.y * 0.34, 260.0, eqZ)));
        float sT      = 1.0 - smoothstep(sEnd, sStart, fz);
        float nEnd    = h - 40.0;
        float nStart  = min(nEnd - 40.0, max(eqZ + 240.0, h - clamp(camPos.y * 0.24, 220.0, 540.0)));
        float nT      = smoothstep(nStart, nEnd, fz);
        float latS    = psky_flat_z_to_lat(0.0, w, h, r, eq);
        float latN    = psky_flat_z_to_lat(h, w, h, r, eq);
        float sBoost  = max(0.25, (latS + 1.52) * 1.18);
        float nBoost  = max(0.20, (1.52 - latN) * 1.18);
        float lat0    = clamp(baseLat - sBoost * orbitK * sT + nBoost * orbitK * nT, -1.50, 1.50);
        float focusLon = fx * (6.28318530718 / w);

        float cf = cos(focusLon), sf = sin(focusLon);
        float cl0 = cos(lat0),    sl0 = sin(lat0);

        float3 centerDir = normalize(psky_rot_celestial(normalize(SkyGeoDir.xyz), cf, sf, cl0, sl0));
        float3 localOff  = mul(float4(v.pos, 0.0), World).xyz;
        float3 localNrm  = normalize(mul(float4(v.normal, 0.0), World).xyz);
        float3 rotOff    = psky_rot_celestial(localOff, cf, sf, cl0, sl0);
        float3 rotNrm    = normalize(psky_rot_celestial(localNrm, cf, sf, cl0, sl0));

        o.wpos   = centerDir * SkyGeoDir.w + rotOff;
        o.wnrm   = rotNrm;
        o.sunDir = normalize(psky_rot_celestial(normalize(SunDirEmissive.xyz), cf, sf, cl0, sl0));

        float3 absPos = camPos + o.wpos;
        o.pos = useLive ? mul(HOI4_ViewProj, float4(absPos, 1.0))
                        : mul(float4(o.wpos, 1.0), ViewProj);
        if (o.pos.w > 0.0) {
            o.pos.z = o.pos.w * 0.999992;
        }
        return o;
    }

    float4 wp = mul(float4(v.pos, 1.0), World);
    o.wpos = wp.xyz;
    o.wnrm = normalize(mul(float4(v.normal, 0.0), World).xyz);
    o.sunDir = SunDirEmissive.xyz;
    o.pos = mul(wp, ViewProj);
    if (ExtraParams.x > 0.5 && o.pos.w > 0.0) {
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
        float3 sOut = saturate(sunCol * 1.18);
        if (ExtraParams.x > 0.5) {
            sOut = pow(max(sOut, 0.0001), 2.2) * 2.2;
            return float4(sOut, 0.0);
        }
        return float4(sOut, 1.0);
    }

    float3 rawL = (ExtraParams.y > 0.5) ? (float3(0.0, 0.0, 0.0) - i.wpos) : i.sunDir;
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

    float3 outCol = saturate(col);
    if (ExtraParams.x > 0.5) {
        // Convert sRGB planet shading cleanly into HOI4's Linear HDR MainScene without bloom blowout
        outCol = pow(max(outCol, 0.0001), 2.2) * 1.18;
        return float4(outCol, 0.0);
    }
    return float4(outCol, 1.0);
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
    float ang = i.uv.y * 6.2831853;
    if (AtmoColorStr.x > 1.5) {
        // Stellaris Asteroid Belt / Kuiper Belt soft translucent cosmic dust ribbon (concentrically aligned!)
        float radial = exp(-pow((r - 0.50) * 6.2, 2.0));
        float wisps = 0.68 + 0.18 * sin(ang * 5.0 + r * 14.0) + 0.14 * cos(ang * 11.0 - r * 22.0);
        float fine = 0.82 + 0.18 * sin(r * 48.0 + ang * 3.0);
        float alpha = saturate(radial * wisps * fine * TintFlags.w);
        float3 col = TintFlags.rgb * (0.85 + 0.30 * wisps);
        return float4(saturate(col), alpha);
    }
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

// Zero-Lag GPU-Live Earth Full-Globe Backing, HOI4 Colormap, Organic Arctic Sea Ice & Sunlit Antarctica!
// Binds HOI4's live MainScene b0 constant buffer directly at register(b1) so ViewProj, vCamPos,
// vCamLookAtDir & DayNight_Hour_SunDir match HOI4's pdxmap/pdxwater on the EXACT SAME GPU frame
// (0-frame lag, 0 stutter, 0 flicker!), while rendering real HOI4 continents + night city lights
// behind CPU-culled far-side terrain (0 black far side!).
const char* kEarthPolarCapHlslPart1 = R"(
// PL_NO_GLOBE_HOOK
cbuffer PlanetCB : register(b0) {
    float4x4 World;
    float4x4 ViewProj;       // CPU fallback VP
    float4   SunDirEmissive; // xyz=fallback sun_dir, w=time
    float4   CamPosTime;     // xyz=fallback cam_eye, w=reserved
    float4   AtmoColorStr;   // xyz=fallback cam_look_dir, w=reserved
    float4   TintFlags;      // x=map_w, y=map_h, z=water_height, w=equator_ratio
    float4   ExtraParams;    // x=fallback_day_hour, y=skirt_mode(0/1), z=has_colormap(0/1), w=reserved
};

cbuffer HOI4LiveCommonCB : register(b1) {
    float4x4 HOI4_ViewProj;
    float4x4 HOI4_InvViewProj;
    float4   HOI4_Pad0[5];
    float3   HOI4_CamPos;
    float    HOI4_HdrRange;
    float3   HOI4_CamLookDir;
    float    HOI4_GlobalTime;
    float4   HOI4_FowParams;
    float4   HOI4_DayNightSun;
};

Texture2D    EarthColormapTex : register(t0);
SamplerState LinearWrap       : register(s0);

struct VSIn {
    float3 pos    : POSITION;
    float3 normal : NORMAL;
    float2 uv     : TEXCOORD0;
};

struct VSOut {
    float4 pos    : SV_POSITION;
    float3 wpos   : TEXCOORD0;
    float3 wnrm   : TEXCOORD1;
    float3 geoPos : TEXCOORD2;
    float4 camDat : TEXCOORD3; // xyz=live_cam_pos, w=skirt_fade
};

float pc_hash3(float3 p) {
    p = frac(p * 0.3183099 + float3(0.11, 0.17, 0.23));
    p *= 17.0;
    return frac(p.x * p.y * p.z * (p.x + p.y + p.z));
}

float pc_noise3(float3 x) {
    float3 i = floor(x);
    float3 f = frac(x);
    f = f * f * (3.0 - 2.0 * f);
    float n000 = pc_hash3(i + float3(0,0,0));
    float n100 = pc_hash3(i + float3(1,0,0));
    float n010 = pc_hash3(i + float3(0,1,0));
    float n110 = pc_hash3(i + float3(1,1,0));
    float n001 = pc_hash3(i + float3(0,0,1));
    float n101 = pc_hash3(i + float3(1,0,1));
    float n011 = pc_hash3(i + float3(0,1,1));
    float n111 = pc_hash3(i + float3(1,1,1));
    return lerp(lerp(lerp(n000, n100, f.x), lerp(n010, n110, f.x), f.y),
                lerp(lerp(n001, n101, f.x), lerp(n011, n111, f.x), f.y), f.z);
}

float pc_fbm(float3 p) {
    float v = 0.0;
    float a = 0.5;
    for (int k = 0; k < 4; ++k) {
        v += a * pc_noise3(p);
        p = p * 2.07 + float3(3.1, 1.7, 2.3);
        a *= 0.5;
    }
    return v;
}

float pc_eff_eq(float w, float h, float eqIn) {
    float eq = (eqIn > 0.05 && eqIn < 0.95) ? eqIn : (672.0 / 2048.0);
    float aspect = h / max(16.0, w);
    if (aspect <= 0.375) return eq;
    float tallEq = clamp(1.0 - (w * 0.260) / max(16.0, h), eq, 0.50);
    float t = smoothstep(0.375, 0.44, aspect);
    return lerp(eq, tallEq, t);
}

float pc_eff_scale(float h, float r, float effEq) {
    float maxSpan = max(effEq * h, (1.0 - effEq) * h);
    float capSpan = 1.85 * r;
    return (maxSpan > capSpan && maxSpan > 1.0) ? (capSpan / maxSpan) : 1.0;
}

float pc_flat_z_to_lat(float z, float w, float h, float r, float eqIn) {
    float effEq = pc_eff_eq(w, h, eqIn);
    float sc = pc_eff_scale(h, r, effEq);
    float zc = clamp(z, 0.0, h);
    return 2.0 * atan(exp(sc * (zc - effEq * h) / r)) - 1.57079632679;
}

void pc_eval_live_globe(out bool useLive, out float3 camPos, out float3 center,
                        out float focusLon, out float lat0, out float r) {
    useLive = (HOI4_CamPos.y > 5.0 && HOI4_CamPos.y < 40000.0 && length(HOI4_CamLookDir) > 0.5);
    camPos  = useLive ? HOI4_CamPos : CamPosTime.xyz;
    float3 camLook = useLive ? normalize(HOI4_CamLookDir) : normalize(AtmoColorStr.xyz);

    float w  = (TintFlags.x > 16.0) ? TintFlags.x : 5632.0;
    float h  = (TintFlags.y > 16.0) ? TintFlags.y : 2048.0;
    float wh = TintFlags.z;
    float eq = (TintFlags.w > 0.05 && TintFlags.w < 0.95) ? TintFlags.w : (672.0 / 2048.0);
    float effEq = pc_eff_eq(w, h, eq);
    r = w / 6.28318530718;

    float denom = max(0.05, -camLook.y);
    float tRay  = max(0.0, camPos.y - wh) / denom;
    float fx    = camPos.x + camLook.x * tRay;
    float fz    = clamp(camPos.z + camLook.z * tRay, -1200.0, h + 1200.0);

    // Exact match with globe_math.hpp & PL_FocusZToLat0 (Conformal 1:1 Gudermannian + TNO tall-map support + orbital poles!)
    float baseLat = pc_flat_z_to_lat(fz, w, h, r, eq);
    float orbitK  = smoothstep(650.0, 1550.0, camPos.y);
    float eqZ     = effEq * h;
    float sEnd    = clamp(camPos.y * 0.11, 20.0, max(40.0, eqZ - 40.0));
    float sStart  = max(sEnd + 40.0, min(eqZ, clamp(camPos.y * 0.34, 260.0, eqZ)));
    float sT      = 1.0 - smoothstep(sEnd, sStart, fz);
    float nEnd    = h - 40.0;
    float nStart  = min(nEnd - 40.0, max(eqZ + 240.0, h - clamp(camPos.y * 0.24, 220.0, 540.0)));
    float nT      = smoothstep(nStart, nEnd, fz);
    float latS    = pc_flat_z_to_lat(0.0, w, h, r, eq);
    float latN    = pc_flat_z_to_lat(h, w, h, r, eq);
    float sBoost  = max(0.25, (latS + 1.52) * 1.18);
    float nBoost  = max(0.20, (1.52 - latN) * 1.18);
    lat0          = clamp(baseLat - sBoost * orbitK * sT + nBoost * orbitK * nT, -1.50, 1.50);

    float rIn   = saturate((camPos.y - 20.0) / 20.0);
    float rOut  = 1.0 - saturate((camPos.y - 1050.0) / 600.0);
    float sIn   = rIn * rIn * (3.0 - 2.0 * rIn);
    float sOut  = rOut * rOut * (3.0 - 2.0 * rOut);
    float latC  = max(0.40, cos(lat0));
    float fracL = clamp(1.0 - 0.72 * latC, 0.20, 0.66);
    float apexY = wh + fracL * sIn * sOut * max(0.0, camPos.y - wh);

    center   = float3(fx, apexY - r, fz);
    focusLon = fx * (6.28318530718 / w);
}

VSOut vs_main(VSIn v) {
    VSOut o;
    bool useLive;
    float3 camPos, center;
    float focusLon, lat0, r;
    pc_eval_live_globe(useLive, camPos, center, focusLon, lat0, r);

    float3 g = normalize(v.pos);
    float cf = cos(focusLon), sf = sin(focusLon);
    float cl0 = cos(lat0),    sl0 = sin(lat0);

    // Preserve det = +1 front-facing winding: lon_abs = atan2(-g.x, g.z), lat = asin(g.y)
    float gx = -g.x;
    float gz =  g.z;
    float px = gx * cf - gz * sf;
    float py = gx * sf + gz * cf;
    float pz = g.y;

    float3 nw = normalize(float3(px, py * cl0 + pz * sl0, -py * sl0 + pz * cl0));
    float wMap = (TintFlags.x > 16.0) ? TintFlags.x : 5632.0;
    float hMap = (TintFlags.y > 16.0) ? TintFlags.y : 2048.0;
    float eqIn = (TintFlags.w > 0.05 && TintFlags.w < 0.95) ? TintFlags.w : (672.0 / 2048.0);
    float latSouthDegVS = pc_flat_z_to_lat(0.0, wMap, hMap, r, eqIn) * 57.29578;
    float vLatDeg = asin(clamp(g.y, -1.0, 1.0)) * 57.29578;
    // For tall native-pole mods (TNO), use a wide 4-deg gentle ramp (<2.0 deg slope -> NEVER back-face culled!)
    // lifting smoothly from r-1.85 up to r+0.35 (strictly ABOVE r+0.0 pitch-black pdxwater, strictly BELOW r+1.5+
    // TNO Antarctic land!) so ZERO pdxwater RGB(0,0,0) seam pixels can ever bleed through along z=0!
    float innerAntLift = (latSouthDegVS < -50.0 && ExtraParams.y <= 0.5)
        ? (1.0 - smoothstep(latSouthDegVS + 0.15, latSouthDegVS + 4.20, vLatDeg))
        : 0.0;
    float rShell = (ExtraParams.y > 0.5)
        ? (r + lerp(0.88, 1.25, smoothstep(1100.0, 2400.0, camPos.y)))
        : lerp(r - 1.85, r + 0.35, innerAntLift);
    float3 wpos = center + nw * rShell;
    o.wpos = wpos;
    o.wnrm = nw;
    o.geoPos = g;
    o.camDat = float4(camPos, smoothstep(320.0, 700.0, camPos.y));

    float4 cp = useLive ? mul(HOI4_ViewProj, float4(wpos, 1.0)) : mul(float4(wpos, 1.0), ViewProj);
    if (cp.w > 0.001) {
        float z = cp.z / cp.w;
        if (z > 0.9960) {
            float e = z - 0.9960;
            cp.z = cp.w * (0.9960 + 0.0036 * (e / (e + 0.0045)));
        }
    }
    o.pos = cp;
    return o;
}
)";

const char* kEarthPolarCapHlslPart2 = R"(
float4 ps_main(VSOut i) : SV_TARGET {
    float3 n = normalize(i.wnrm);
    float3 g = normalize(i.geoPos);
    float3 camPos = i.camDat.xyz;
    float3 v = normalize(camPos - i.wpos);

    float wMap  = (TintFlags.x > 16.0) ? TintFlags.x : 5632.0;
    float hMap  = (TintFlags.y > 16.0) ? TintFlags.y : 2048.0;
    float eqIn  = (TintFlags.w > 0.05 && TintFlags.w < 0.95) ? TintFlags.w : (672.0 / 2048.0);
    float rMap  = wMap / 6.28318530718;
    float effEq = pc_eff_eq(wMap, hMap, eqIn);
    float latSc = pc_eff_scale(hMap, rMap, effEq);
    float latSouthDeg = pc_flat_z_to_lat(0.0,  wMap, hMap, rMap, eqIn) * 57.29578;
    float latNorthDeg = pc_flat_z_to_lat(hMap, wMap, hMap, rMap, eqIn) * 57.29578;
    bool hasNativeSouthPole = (latSouthDeg < -50.0);

    float lat = asin(clamp(g.y, -1.0, 1.0));
    float lon = atan2(-g.x, g.z);
    float latDeg = lat * 57.29578;
    float skirtMode = ExtraParams.y;
    float outAlpha = 0.0;
    bool inSouthSkirt = false;
    bool inNorthSkirt = false;
    float n1 = pc_fbm(g * 7.5 + float3(1.2, -0.7, 2.4));
    float n2 = pc_fbm(g * 22.0 + float3(4.3, 2.1, -1.9));

    if (skirtMode > 0.5) {
        // Dynamic depth-occluded ocean-only seam feather band:
        // - North (both Vanilla & TNO): organic fractal-feathered fade across HOI4's northern map/cloud edge (zero sharp circle or zipper teeth!).
        // - South Vanilla: feathers southern ocean border seamlessly into matched dark-navy Southern Ocean.
        // - South TNO (hasNativeSouthPole): NEVER draw elevated skirt over playable Weddell Sea / Antarctic coastline!
        float latJitN = latDeg + (n1 - 0.5) * 2.6;
        inSouthSkirt = !hasNativeSouthPole && (latDeg >= (latSouthDeg - 0.55) && latDeg <= (latSouthDeg + 5.50));
        inNorthSkirt = hasNativeSouthPole
            ? (latDeg >= (latNorthDeg - 8.50) && latDeg <= (latNorthDeg + 0.55))
            : (latDeg >= (latNorthDeg - 5.20) && latDeg <= (latNorthDeg + 0.55));
        if (!inSouthSkirt && !inNorthSkirt) discard;
        float aS = inSouthSkirt ? (1.0 - smoothstep(latSouthDeg + 0.25, latSouthDeg + 5.50, latDeg)) : 0.0;
        float aN = inNorthSkirt
            ? (hasNativeSouthPole
                   ? smoothstep(latNorthDeg - 7.20, latNorthDeg - 0.25, latJitN)
                   : smoothstep(latNorthDeg - 5.20, latNorthDeg - 0.08, latDeg))
            : 0.0;
        outAlpha = max(aS, aN) * i.camDat.w;
        if (outAlpha < 0.004) discard;
    }

    // Live HOI4 DayNight_Hour_SunDir directly from GPU b1 (with CPU fallback)
    bool useLive = (HOI4_CamPos.y > 5.0 && HOI4_CamPos.y < 40000.0 && length(HOI4_CamLookDir) > 0.5);
    float3 hoiSun  = useLive ? HOI4_DayNightSun.yzw : SunDirEmissive.xyz;
    float  hoiHour = useLive ? HOI4_DayNightSun.x   : ExtraParams.x;

    float nightTerm = 0.35;
    if (length(hoiSun) > 0.05) {
        float hoiX = frac((lon / 6.2831853) - (2793.0 / 5632.0) + hoiHour);
        float yFrac = saturate((latDeg + 90.0) / 180.0);
        float gnY = -cos(yFrac * 3.14159265);
        float xzLen = 1.0 - abs(gnY);
        float3 hoiGN = normalize(float3(sin(hoiX * 6.2831853) * xzLen, gnY, cos(hoiX * 6.2831853) * xzLen));
        nightTerm = saturate((dot(hoiGN, hoiSun) + 0.08) / 0.16);
    }

    float seamAway = (latDeg < 0.0)
        ? (1.0 - smoothstep(latSouthDeg - 6.5, latSouthDeg, latDeg))
        : smoothstep(latNorthDeg, latNorthDeg + 4.5, latDeg);
    float ndv = saturate(dot(n, v));

    // Calibrated ocean match for HOI4's Linear-HDR MainScene tonemapper:
    // - Vanilla North (+66N): proven ±1 RGB match to #313a50 + natural grazing limb-darkening falloff!
    // - Vanilla South (-38S): proven match to #182434-#1d2b3e darker Southern Atlantic/Indian Ocean!
    // - TNO: pitch-black ocean RGB(0,0,0) on north.
    float3 col;
    if (hasNativeSouthPole) {
        col = float3(0.0005, 0.0008, 0.0014);
    } else {
        float altT = smoothstep(1350.0, 2400.0, camPos.y);
        float southBlend = 1.0 - smoothstep(-10.0, 10.0, latDeg);
        float3 loAltSeaN = float3(0.058, 0.073, 0.104);
        float3 hiAltSeaN = float3(0.066, 0.082, 0.115);
        float3 loAltSeaS = float3(0.028, 0.042, 0.066);
        float3 hiAltSeaS = float3(0.032, 0.047, 0.074);
        float3 loAltSea = lerp(loAltSeaN, loAltSeaS, southBlend);
        float3 hiAltSea = lerp(hiAltSeaN, hiAltSeaS, southBlend);
        float limbDark = lerp(0.38, 1.00, smoothstep(0.02, 0.36, ndv));
        float3 baseSea = lerp(loAltSea, hiAltSea, altT) * lerp(1.03, 0.90, nightTerm) * lerp(1.0, limbDark, seamAway);
        float3 shallowSea = baseSea * float3(1.07, 1.08, 1.09);
        col = lerp(baseSea, shallowSea, smoothstep(0.32, 0.72, n1) * seamAway);
        float3 halfVec = normalize(v + normalize(float3(0.28, 0.86, -0.42)));
        float seaGlint = pow(saturate(dot(n, halfVec)), 10.0) * (1.0 - 0.45 * nightTerm) * seamAway * limbDark;
        col += float3(0.005, 0.007, 0.010) * seaGlint;
    }

    if (skirtMode <= 0.5) {
        float ndl = saturate(dot(n, normalize(float3(0.35, 0.85, -0.38))));
        float landShade = lerp(1.04, 0.76, nightTerm) * (0.86 + 0.16 * ndl);

        // 0. Full-globe real HOI4 Colormap + City Night-Lights backing inside playable latitudes:
        //    Whenever HOI4's CPU flat-map frustum culler skips far-side continents (Siberia/Russia/Canada behind
        //    the North Pole), pdxwater discards dry land and reveals this exact HOI4 satellite terrain seamlessly!
        if (ExtraParams.z > 0.5 && latDeg >= (latSouthDeg - 0.4) && latDeg <= (latNorthDeg + 0.4)) {
            float flatZ = effEq * hMap + (rMap / latSc) * log(max(1e-5, tan(0.7853981634 + 0.5 * clamp(lat, -1.48, 1.48))));
            float uMap = frac(lon / 6.28318530718);
            float vMap = clamp(1.0 - flatZ / hMap, 0.001, 0.999);
            float4 cm = EarthColormapTex.Sample(LinearWrap, float2(uMap, vMap));
            float3 cmLin = pow(max(cm.rgb, 0.0001), 2.2) * lerp(0.58, 0.26, nightTerm) * (0.74 + 0.30 * ndl);
            // Warm HOI4 night city lights from colormap alpha channel!
            cmLin += float3(0.82, 0.52, 0.18) * cm.a * smoothstep(0.38, 0.82, nightTerm) * 0.72;
            float edgeFade = smoothstep(latSouthDeg - 0.4, latSouthDeg + 1.2, latDeg)
                           * (1.0 - smoothstep(latNorthDeg - 1.2, latNorthDeg + 0.4, latDeg));
            col = lerp(col, cmLin, edgeFade);
        }

        // 1. Organic Drifting Arctic Sea-Ice Floes & Fractured Polar Pack (strictly north of latNorthDeg!)
        float iceNoise = pc_fbm(g * 11.0 + float3(2.3, -1.4, 0.8)) * 0.62
                       + pc_fbm(g * 28.0 + float3(-3.1, 4.2, 1.7)) * 0.38;
        float iceEdge = latDeg + (iceNoise - 0.50) * 14.5;
        float floeStart = max(69.5, latNorthDeg + 2.8);
        float packStart = max(75.5, latNorthDeg + 7.8);
        float floeMask = smoothstep(floeStart, floeStart + 6.8, iceEdge) * smoothstep(0.40, 0.66, n2);
        float packMask = smoothstep(packStart, min(86.0, packStart + 7.5), iceEdge);
        float arcticMask = saturate(max(packMask * (0.76 + 0.24 * n2), floeMask * 0.75));
        float leadCrack = smoothstep(0.03, 0.11, abs(n2 - 0.48));
        arcticMask *= lerp(0.45, 1.0, leadCrack);
        arcticMask *= smoothstep(latNorthDeg + 0.8, latNorthDeg + 4.8, latDeg);
        if (hasNativeSouthPole) {
            // Visible organic dark-CRT drifting Arctic sea-ice floes over TNO's pitch-black sea (zero circular cutout!)
            float3 tnoArcticIce = lerp(float3(0.055, 0.075, 0.102), float3(0.165, 0.205, 0.258), smoothstep(0.20, 0.78, iceNoise)) * landShade;
            col = lerp(col, tnoArcticIce, arcticMask * 0.88);
        } else {
            // Crisp frost-white drifting Arctic floes cleanly brighter than Vanilla's #313a50 dark-navy ocean!
            float3 arcticIce = lerp(float3(0.22, 0.28, 0.36), float3(0.52, 0.58, 0.66), smoothstep(0.22, 0.80, iceNoise)) * landShade;
            col = lerp(col, arcticIce, arcticMask);
        }

        // 2. Antarctica Polar Cap:
        //    - Vanilla maps (latSouthDeg > -50): crisp solid procedural Antarctica continent + Peninsula, Weddell & Ross Seas.
        //    - Tall mods with native playable Antarctica (e.g. TNO): exact symmetric world-normal n.y shading matching
        //      outer TNO Antarctica's top (193) and left/right flanks (177-178) + 3-octave matte snow terrain grain!
        if (hasNativeSouthPole) {
            float antMask = 1.0 - smoothstep(latSouthDeg + 0.9, latSouthDeg + 3.4, latDeg);
            float tnoRelief = (pc_fbm(g * 24.0 + float3(-2.1, 3.3, 1.1)) - 0.5) * 0.055
                            + (pc_fbm(g * 72.0 + float3(5.4, -1.7, 2.9)) - 0.5) * 0.042
                            + (pc_fbm(g * 165.0 + float3(-4.2, 1.9, -3.1)) - 0.5) * 0.028;
            float tnoSphereShade = lerp(0.84, 1.00, smoothstep(0.32, 0.94, saturate(n.y)));
            float3 tnoAntIce = (float3(0.358, 0.365, 0.362) + tnoRelief) * tnoSphereShade;
            col = lerp(col, tnoAntIce, antMask);
        } else {
            float penLon = lon + 1.05;
            float peninsula = 8.5 * exp(-penLon * penLon * 12.0);
            float weddellLon = lon + 0.72;
            float weddell = -4.5 * exp(-weddellLon * weddellLon * 9.5);
            float rossLon = (lon > 0.0) ? (lon - 3.05) : (lon + 3.23);
            float ross = -5.8 * exp(-rossLon * rossLon * 8.5);
            float antCoastLat = -56.5 + peninsula + weddell + ross + (n1 - 0.5) * 5.2 + (n2 - 0.5) * 2.0;
            float antMask  = 1.0 - smoothstep(antCoastLat - 0.35, antCoastLat + 0.35, latDeg);
            float antShelf = (1.0 - smoothstep(antCoastLat + 0.1, antCoastLat + 3.4, latDeg)) * (1.0 - antMask);
            float driftIce = (1.0 - smoothstep(antCoastLat + 0.8, antCoastLat + 6.0, latDeg)) * smoothstep(0.56, 0.78, n2) * (1.0 - antMask);
            float ridge = smoothstep(0.36, 0.76, pc_fbm(g * 15.0 + float3(-2.1, 3.3, 1.1)));
            float3 antSnow = lerp(float3(0.26, 0.32, 0.41), float3(0.58, 0.64, 0.72), ridge * 0.68 + n2 * 0.32) * landShade;
            col = lerp(col, float3(0.08, 0.12, 0.18) * lerp(1.0, 0.85, nightTerm), antShelf * 0.65);
            col = lerp(col, float3(0.20, 0.26, 0.34) * landShade, driftIce * 0.62);
            col = lerp(col, antSnow, antMask);
        }
    }

    return float4(max(col, 0.0), outAlpha);
}
)";

// Zero-Lag GPU-Live Volumetric Sapphire-Blue Earth Atmosphere Halo Shell for HOI4's Linear HDR MainScene!
// Reads HOI4's live GPU MainScene b0 at register(b1) for 0-frame lag, 0 stutter, 0 flicker during motion!
const char* kEarthAtmoHaloHlsl = R"(
// PL_NO_GLOBE_HOOK
cbuffer PlanetCB : register(b0) {
    float4x4 World;
    float4x4 ViewProj;
    float4   SunDirEmissive; // xyz=fallback sun_dir, w=mode (0=outer halo, 1=inner limb)
    float4   CamPosTime;     // xyz=fallback cam_eye, w=reserved
    float4   AtmoColorStr;   // xyz=fallback cam_look_dir, w=reserved
    float4   TintFlags;      // x=map_w, y=map_h, z=water_height, w=equator_ratio
    float4   ExtraParams;    // x=outer_ratio(1.085), y=inner_offset(2.2)
};

cbuffer HOI4LiveCommonCB : register(b1) {
    float4x4 HOI4_ViewProj;
    float4x4 HOI4_InvViewProj;
    float4   HOI4_Pad0[5];
    float3   HOI4_CamPos;
    float    HOI4_HdrRange;
    float3   HOI4_CamLookDir;
    float    HOI4_GlobalTime;
    float4   HOI4_FowParams;
    float4   HOI4_DayNightSun;
};

struct VSIn {
    float3 pos    : POSITION;
    float3 normal : NORMAL;
    float2 uv     : TEXCOORD0;
};

struct VSOut {
    float4 pos    : SV_POSITION;
    float3 wpos   : TEXCOORD0;
    float3 wnrm   : TEXCOORD1;
    float4 camInt : TEXCOORD2; // xyz=live_cam_pos, w=atmo_fade
};

VSOut vs_main(VSIn v) {
    VSOut o;
    bool useLive = (HOI4_CamPos.y > 5.0 && HOI4_CamPos.y < 40000.0 && length(HOI4_CamLookDir) > 0.5);
    float3 camPos  = useLive ? HOI4_CamPos : CamPosTime.xyz;
    float3 camLook = useLive ? normalize(HOI4_CamLookDir) : normalize(AtmoColorStr.xyz);

    float w  = (TintFlags.x > 16.0) ? TintFlags.x : 5632.0;
    float h  = (TintFlags.y > 16.0) ? TintFlags.y : 2048.0;
    float wh = TintFlags.z;
    float eq = (TintFlags.w > 0.05 && TintFlags.w < 0.95) ? TintFlags.w : (672.0 / 2048.0);
    float aspect = h / max(16.0, w);
    float effEq = (aspect <= 0.375) ? eq : lerp(eq, clamp(1.0 - (w * 0.260) / max(16.0, h), eq, 0.50), smoothstep(0.375, 0.44, aspect));
    float r  = w / 6.28318530718;
    float maxSpan = max(effEq * h, (1.0 - effEq) * h);
    float latSc = (maxSpan > 1.85 * r && maxSpan > 1.0) ? ((1.85 * r) / maxSpan) : 1.0;

    float denom = max(0.05, -camLook.y);
    float tRay  = max(0.0, camPos.y - wh) / denom;
    float fx    = camPos.x + camLook.x * tRay;
    float fz    = clamp(camPos.z + camLook.z * tRay, -1200.0, h + 1200.0);

    float zc      = clamp(fz, 0.0, h);
    float baseLat = 2.0 * atan(exp(latSc * (zc - effEq * h) / r)) - 1.57079632679;
    float orbitK  = smoothstep(650.0, 1550.0, camPos.y);
    float eqZ     = effEq * h;
    float sEnd    = clamp(camPos.y * 0.11, 20.0, max(40.0, eqZ - 40.0));
    float sStart  = max(sEnd + 40.0, min(eqZ, clamp(camPos.y * 0.34, 260.0, eqZ)));
    float sT      = 1.0 - smoothstep(sEnd, sStart, fz);
    float nEnd    = h - 40.0;
    float nStart  = min(nEnd - 40.0, max(eqZ + 240.0, h - clamp(camPos.y * 0.24, 220.0, 540.0)));
    float nT      = smoothstep(nStart, nEnd, fz);
    float latS    = 2.0 * atan(exp(latSc * (0.0 - effEq * h) / r)) - 1.57079632679;
    float latN    = 2.0 * atan(exp(latSc * (h   - effEq * h) / r)) - 1.57079632679;
    float sBoost  = max(0.25, (latS + 1.52) * 1.18);
    float nBoost  = max(0.20, (1.52 - latN) * 1.18);
    float lat0    = clamp(baseLat - sBoost * orbitK * sT + nBoost * orbitK * nT, -1.50, 1.50);

    float rIn   = saturate((camPos.y - 20.0) / 20.0);
    float rOut  = 1.0 - saturate((camPos.y - 1050.0) / 600.0);
    float sIn   = rIn * rIn * (3.0 - 2.0 * rIn);
    float sOut  = rOut * rOut * (3.0 - 2.0 * rOut);
    float latC  = max(0.40, cos(lat0));
    float fracL = clamp(1.0 - 0.72 * latC, 0.20, 0.66);
    float apexY = wh + fracL * sIn * sOut * max(0.0, camPos.y - wh);
    float3 center = float3(fx, apexY - r, fz);

    float3 g = normalize(v.pos);
    float3 nw = normalize(float3(-g.x, g.z, g.y));
    float shellR = (SunDirEmissive.w > 0.5) ? (r + ExtraParams.y) : (r * ExtraParams.x);
    float3 wpos = center + nw * shellR;
    o.wpos = wpos;
    o.wnrm = nw;
    o.camInt = float4(camPos, smoothstep(340.0, 1100.0, camPos.y));

    float4 cp = useLive ? mul(HOI4_ViewProj, float4(wpos, 1.0)) : mul(float4(wpos, 1.0), ViewProj);
    if (cp.w > 0.001) {
        float z = cp.z / cp.w;
        if (z > 0.9960) {
            float e = z - 0.9960;
            cp.z = cp.w * (0.9960 + 0.0036 * (e / (e + 0.0045)));
        }
    }
    o.pos = cp;
    return o;
}

float4 ps_main(VSOut i) : SV_TARGET {
    float intensity = i.camInt.w;
    if (intensity < 0.005) discard;
    float3 n = normalize(i.wnrm);
    float3 toCam = normalize(i.camInt.xyz - i.wpos);
    if (SunDirEmissive.w > 0.5) {
        float ndv = saturate(dot(n, toCam));
        float limb = pow(1.0 - ndv, 4.8);
        float3 innerCol = float3(0.015, 0.075, 0.295) * limb * intensity * 0.42;
        return float4(max(innerCol, 0.0), 0.0);
    }
    float ndc = saturate(dot(n, -toCam));
    float t = saturate(ndc / 0.395);
    float glow = pow(t, 2.35);
    float core = pow(t, 4.20);
    float3 deepBlue = float3(0.016, 0.088, 0.390);
    float3 skyBlue  = float3(0.052, 0.235, 0.740);
    float3 halo = lerp(deepBlue, skyBlue, saturate(core * 1.25)) * glow * intensity * 0.68;
    return float4(max(halo, 0.0), 0.0);
}
)";

// Ported directly from Stellaris `gfx/FX/asteroid.shader`:
// Per-instance 3D faceted rocky & icy asteroid belt shader with continuous axis-angle TimeRot tumble
// and radial Sun point-lighting (freezes seamlessly when HOI4 is Space-paused!).
const char* kAsteroidShaderHlsl = R"(
// PL_NO_GLOBE_HOOK
cbuffer AsteroidCB : register(b0) {
    float4x4 ViewProj;
    float4   CamPosTime;   // xyz=cam_eye, w=sim_time
    float4   SunPosBelt;   // xyz=sun_pos, w=boost
};

struct VSIn {
    float3 pos        : POSITION;
    float3 normal     : NORMAL;
    float2 uv         : TEXCOORD0;
    float4 orbitParam : TEXCOORD1; // x=orbit_r, y=angle0, z=orbit_speed, w=y_offset
    float4 rotScale   : TEXCOORD2; // xyz=unit spin axis, w=scale
    float4 colorSpin  : TEXCOORD3; // rgb=albedo tint, w=spin_speed
};

struct VSOut {
    float4 pos   : SV_POSITION;
    float3 wpos  : TEXCOORD0;
    float3 wnrm  : TEXCOORD1;
    float3 color : TEXCOORD2;
    float  isIcy : TEXCOORD3;
};

float3 rotate_axis_angle(float3 v, float3 axis, float angle) {
    float s = sin(angle);
    float c = cos(angle);
    return v * c + cross(axis, v) * s + axis * dot(axis, v) * (1.0 - c);
}

VSOut vs_main(VSIn v) {
    VSOut o;
    float simT = CamPosTime.w;
    float3 axis = normalize(v.rotScale.xyz);
    float spinAng = v.orbitParam.y * 3.7 + simT * v.colorSpin.w;
    float3 lp = rotate_axis_angle(v.pos * v.rotScale.w, axis, spinAng);
    float3 ln = normalize(rotate_axis_angle(v.normal, axis, spinAng));

    float orbAng = v.orbitParam.y + simT * v.orbitParam.z;
    float r = v.orbitParam.x;
    float3 center = float3(cos(orbAng) * r, v.orbitParam.w, sin(orbAng) * r);
    float3 wp = center + lp;

    o.wpos = wp;
    o.wnrm = ln;
    o.color = v.colorSpin.rgb;
    o.isIcy = (r > 135.0) ? 1.0 : 0.0;
    o.pos = mul(float4(wp, 1.0), ViewProj);
    return o;
}

float4 ps_main(VSOut i) : SV_TARGET {
    float3 n = normalize(i.wnrm);
    float3 l = normalize(SunPosBelt.xyz - i.wpos);
    float3 v = normalize(CamPosTime.xyz - i.wpos);
    float ndl = dot(n, l);
    float lit = smoothstep(-0.14, 0.28, ndl) * saturate(ndl * 1.15 + 0.08);
    float amb = (i.isIcy > 0.5) ? 0.36 : 0.32;
    float3 h = normalize(l + v);
    float specPow = (i.isIcy > 0.5) ? 28.0 : 12.0;
    float specStr = (i.isIcy > 0.5) ? 0.42 : 0.16;
    float spec = pow(saturate(dot(n, h)), specPow) * saturate(ndl) * specStr;
    float rim = pow(1.0 - saturate(dot(n, v)), 2.2) * 0.24;
    float3 sunTint = (i.isIcy > 0.5) ? float3(0.88, 0.94, 1.0) : float3(1.0, 0.94, 0.84);
    float3 col = i.color * (amb + lit * 1.25 * sunTint) + sunTint * spec + float3(0.22, 0.30, 0.42) * rim;
    return float4(saturate(col), 1.0);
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

// Displaced faceted rocky asteroid mesh (subdivided octahedron with sharp per-face normals for Stellaris look!)
void build_asteroid_mesh(std::vector<PlanetVertex>& verts, std::vector<uint32_t>& idx) {
    verts.clear();
    idx.clear();
    const float t = (1.0f + std::sqrt(5.0f)) * 0.5f;
    std::vector<Vec3> p = {
        normalize({-1,  t,  0}), normalize({ 1,  t,  0}), normalize({-1, -t,  0}), normalize({ 1, -t,  0}),
        normalize({ 0, -1,  t}), normalize({ 0,  1,  t}), normalize({ 0, -1, -t}), normalize({ 0,  1, -t}),
        normalize({ t,  0, -1}), normalize({ t,  0,  1}), normalize({-t,  0, -1}), normalize({-t,  0,  1})
    };
    std::vector<std::array<uint32_t, 3>> faces = {
        {0,11,5},{0,5,1},{0,1,7},{0,7,10},{0,10,11},
        {1,5,9},{5,11,4},{11,10,2},{10,7,6},{7,1,8},
        {3,9,4},{3,4,2},{3,2,6},{3,6,8},{3,8,9},
        {4,9,5},{2,4,11},{6,2,10},{8,6,7},{9,8,1}
    };
    // 1 level of Loop/icosphere subdivision -> 80 crisp faceted triangles (fast x720 instances!)
    std::vector<std::array<uint32_t, 3>> sub;
    sub.reserve(faces.size() * 4u);
    auto mid_pt = [&](uint32_t a, uint32_t b) -> uint32_t {
        Vec3 m = normalize((p[a] + p[b]) * 0.5f);
        p.push_back(m);
        return static_cast<uint32_t>(p.size() - 1u);
    };
    for (const auto& f : faces) {
        const uint32_t ab = mid_pt(f[0], f[1]);
        const uint32_t bc = mid_pt(f[1], f[2]);
        const uint32_t ca = mid_pt(f[2], f[0]);
        sub.push_back({f[0], ab, ca});
        sub.push_back({f[1], bc, ab});
        sub.push_back({f[2], ca, bc});
        sub.push_back({ab, bc, ca});
    }
    // Irregular lumpy potato/boulder rock displacement (anisotropic + 3D noise)
    for (auto& v : p) {
        const float n1 = fbm3(v * 2.1f + Vec3{1.4f, -2.1f, 0.8f}, 3);
        const float n2 = fbm3(v * 4.8f + Vec3{-3.2f, 1.7f, 2.5f}, 2);
        const float r = 0.70f + 0.44f * n1 + 0.16f * (n2 - 0.5f);
        v = {v.x * r * 1.18f, v.y * r * 0.84f, v.z * r * 1.04f};
    }
    // Emit flat-shaded vertices so each facet catches crisp directional sunlight
    for (const auto& f : sub) {
        const Vec3 a = p[f[0]], b = p[f[1]], c = p[f[2]];
        // Ensure outward normal matching DX11 CW front-facing winding
        Vec3 n = normalize(cross(b - a, c - a));
        const Vec3 centroid = (a + b + c) * (1.0f / 3.0f);
        const bool flip = dot(n, centroid) < 0.0f;
        if (flip) n = -n;
        const uint32_t base = static_cast<uint32_t>(verts.size());
        verts.push_back({{a.x, a.y, a.z}, {n.x, n.y, n.z}, {0.0f, 0.0f}});
        verts.push_back({{b.x, b.y, b.z}, {n.x, n.y, n.z}, {1.0f, 0.0f}});
        verts.push_back({{c.x, c.y, c.z}, {n.x, n.y, n.z}, {0.5f, 1.0f}});
        if (!flip) {
            idx.push_back(base + 0); idx.push_back(base + 1); idx.push_back(base + 2);
        } else {
            idx.push_back(base + 0); idx.push_back(base + 2); idx.push_back(base + 1);
        }
    }
}

std::vector<AsteroidInstance> build_sol_asteroid_instances() {
    std::vector<AsteroidInstance> inst;
    inst.reserve(720);
    auto h = [](uint32_t x) -> float {
        x = ((x >> 16) ^ x) * 0x45d9f3bu;
        x = ((x >> 16) ^ x) * 0x45d9f3bu;
        x = (x >> 16) ^ x;
        return static_cast<float>(x & 0xFFFFFFu) / static_cast<float>(0x1000000u);
    };

    // 1. Main Rocky Asteroid Belt (400 instanced asteroids between Mars r=61 & Jupiter r=88)
    for (uint32_t i = 0; i < 400u; ++i) {
        const float u0 = h(i * 11u + 1u);
        const float u1 = h(i * 11u + 2u);
        const float u2 = h(i * 11u + 3u);
        const float u3 = h(i * 11u + 4u);
        const float u4 = h(i * 11u + 5u);
        const float u5 = h(i * 11u + 6u);
        const float u6 = h(i * 11u + 7u);
        const float u7 = h(i * 11u + 8u);
        // Bell-curved radial concentration around r = 74.5 (69.2..79.8)
        const float rad_t = 0.5f * (u0 + u1);
        const float r = 69.2f + rad_t * 10.6f;
        const float ang0 = u2 * kTwoPi;
        const float spd = 0.0076f + (1.0f - rad_t) * 0.0028f;
        const float y_off = (u3 + u4 - 1.0f) * 1.85f;
        const Vec3 axis = normalize({u5 * 2.0f - 1.0f, u6 * 2.0f - 1.0f, u7 * 2.0f - 1.0f});
        // Sleek Stellaris Main Belt rock sizing so close foreground rocks never look like giant silhouettes
        const float sc = (i < 14u) ? (0.34f + u0 * 0.18f) : (0.11f + std::pow(u1, 1.8f) * 0.22f);
        const float tone = 0.44f + u3 * 0.28f;
        const float warm = 0.88f + u5 * 0.20f;
        AsteroidInstance a{};
        a.orbit_params[0] = r; a.orbit_params[1] = ang0; a.orbit_params[2] = spd; a.orbit_params[3] = y_off;
        a.rot_scale[0] = axis.x; a.rot_scale[1] = axis.y; a.rot_scale[2] = axis.z; a.rot_scale[3] = sc;
        a.color_spin[0] = clampf(tone * warm, 0.25f, 0.85f);
        a.color_spin[1] = clampf(tone * 0.94f, 0.22f, 0.78f);
        a.color_spin[2] = clampf(tone * 0.85f, 0.20f, 0.70f);
        a.color_spin[3] = (u6 > 0.5f ? 1.0f : -1.0f) * (0.18f + u7 * 0.55f);
        inst.push_back(a);
    }

    // 2. Icy Kuiper Belt (320 instanced icy planetoids beyond Neptune r=180)
    for (uint32_t i = 0; i < 320u; ++i) {
        const uint32_t s = 9000u + i * 13u;
        const float u0 = h(s + 1u);
        const float u1 = h(s + 2u);
        const float u2 = h(s + 3u);
        const float u3 = h(s + 4u);
        const float u4 = h(s + 5u);
        const float u5 = h(s + 6u);
        const float u6 = h(s + 7u);
        const float u7 = h(s + 8u);
        const float rad_t = 0.5f * (u0 + u1);
        const float r = 191.0f + rad_t * 23.0f;
        const float ang0 = u2 * kTwoPi;
        const float spd = 0.0018f + (1.0f - rad_t) * 0.0009f;
        const float y_off = (u3 + u4 - 1.0f) * 3.85f;
        const Vec3 axis = normalize({u5 * 2.0f - 1.0f, u6 * 2.0f - 1.0f, u7 * 2.0f - 1.0f});
        const float sc = (i < 12u) ? (0.58f + u0 * 0.30f) : (0.22f + std::pow(u1, 1.7f) * 0.38f);
        const float tone = 0.54f + u3 * 0.30f;
        AsteroidInstance a{};
        a.orbit_params[0] = r; a.orbit_params[1] = ang0; a.orbit_params[2] = spd; a.orbit_params[3] = y_off;
        a.rot_scale[0] = axis.x; a.rot_scale[1] = axis.y; a.rot_scale[2] = axis.z; a.rot_scale[3] = sc;
        a.color_spin[0] = clampf(tone * 0.78f, 0.34f, 0.82f);
        a.color_spin[1] = clampf(tone * 0.92f, 0.44f, 0.90f);
        a.color_spin[2] = clampf(tone * 1.08f, 0.56f, 0.98f);
        a.color_spin[3] = (u6 > 0.5f ? 1.0f : -1.0f) * (0.12f + u7 * 0.36f);
        inst.push_back(a);
    }
    return inst;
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
            } else if (id == BodyId::Neptune) {
                float s = fbm3(Vec3{n.x * 3.0f, n.y * 8.0f, n.z * 3.0f}, 4);
                r = 0.16f + 0.12f * s; g = 0.32f + 0.16f * s; b = 0.74f + 0.20f * s;
            } else if (id == BodyId::Ceres) {
                float c = fbm3(n * 8.5f + Vec3{2.1f, -0.8f, 1.4f}, 4);
                float spot = smoothstep(0.82f, 0.92f, fbm3(n * 16.0f + Vec3{5.0f, 1.2f, -3.1f}, 3));
                float l = 0.34f + c * 0.26f;
                r = lerpf(l * 1.02f, 0.90f, spot * 0.75f);
                g = lerpf(l * 0.98f, 0.92f, spot * 0.75f);
                b = lerpf(l * 0.94f, 0.95f, spot * 0.75f);
            } else if (id == BodyId::Phobos) {
                float c = fbm3(n * 9.0f + Vec3{-1.8f, 2.2f, 0.9f}, 4);
                float l = 0.30f + c * 0.28f;
                r = l * 1.12f; g = l * 0.92f; b = l * 0.80f;
            } else if (id == BodyId::Io) {
                // Volcanic sulfur plains + fiery orange plumes + dark obsidian calderas
                float s1 = fbm3(n * 6.5f + Vec3{1.3f, 2.7f, -1.9f}, 4);
                float cald = smoothstep(0.70f, 0.84f, fbm3(n * 14.0f + Vec3{-2.4f, 0.5f, 3.1f}, 3));
                Vec3 sulf = lerp3({0.84f, 0.76f, 0.26f}, {0.92f, 0.52f, 0.16f}, smoothstep(0.32f, 0.72f, s1));
                sulf = lerp3(sulf, {0.22f, 0.14f, 0.10f}, cald * 0.85f);
                r = sulf.x; g = sulf.y; b = sulf.z;
            } else if (id == BodyId::Europa) {
                // Bright pale ice sheet crisscrossed by rusty-brown tectonic lineae
                float ice = fbm3(n * 5.0f + Vec3{0.4f, -1.7f, 2.8f}, 4);
                float ridge = std::fabs(fbm3(n * 13.0f + Vec3{3.2f, 1.1f, -2.4f}, 3) - 0.5f);
                float crack = smoothstep(0.065f, 0.012f, ridge);
                Vec3 col = lerp3({0.78f, 0.82f, 0.86f}, {0.92f, 0.94f, 0.97f}, ice);
                col = lerp3(col, {0.56f, 0.34f, 0.22f}, crack * 0.72f);
                r = col.x; g = col.y; b = col.z;
            } else if (id == BodyId::Ganymede) {
                float reg = fbm3(n * 4.2f + Vec3{-2.1f, 0.8f, 1.7f}, 4);
                float groove = fbm3(n * 14.0f, 3);
                Vec3 dark_r = {0.38f, 0.35f, 0.32f};
                Vec3 light_r = {0.72f, 0.70f, 0.66f};
                Vec3 col = lerp3(dark_r, light_r, smoothstep(0.42f, 0.64f, reg)) * (0.86f + 0.26f * groove);
                r = col.x; g = col.y; b = col.z;
            } else if (id == BodyId::Callisto) {
                float base = fbm3(n * 7.0f + Vec3{2.8f, -1.3f, 0.7f}, 4);
                float craters = smoothstep(0.76f, 0.88f, fbm3(n * 20.0f, 3));
                float l = 0.26f + base * 0.22f;
                r = lerpf(l * 1.04f, 0.84f, craters * 0.72f);
                g = lerpf(l * 0.96f, 0.84f, craters * 0.72f);
                b = lerpf(l * 0.90f, 0.86f, craters * 0.72f);
            } else if (id == BodyId::Enceladus) {
                float s = fbm3(n * 7.5f + Vec3{-1.1f, 3.4f, 2.0f}, 4);
                float stripe = smoothstep(0.65f, 0.85f, fbm3(Vec3{n.x * 6.0f, n.y * 14.0f, n.z * 6.0f}, 3));
                r = lerpf(0.84f + 0.12f * s, 0.64f, stripe * 0.45f);
                g = lerpf(0.88f + 0.10f * s, 0.82f, stripe * 0.35f);
                b = lerpf(0.94f + 0.06f * s, 0.96f, stripe * 0.25f);
            } else if (id == BodyId::Titan) {
                // Iconic smooth hazy golden-orange nitrogen-methane cloud deck
                float swirl = fbm3(Vec3{n.x * 2.8f, n.y * 7.5f, n.z * 2.8f} + Vec3{1.5f, 0.2f, -2.1f}, 4);
                float hood = smoothstep(0.68f, 0.95f, std::fabs(lat) / (0.5f * kPi));
                r = lerpf(0.84f + 0.12f * swirl, 0.64f, hood * 0.35f);
                g = lerpf(0.56f + 0.14f * swirl, 0.46f, hood * 0.35f);
                b = lerpf(0.20f + 0.10f * swirl, 0.26f, hood * 0.25f);
            } else if (id == BodyId::Titania) {
                float c = fbm3(n * 8.0f + Vec3{3.1f, -2.2f, 1.3f}, 4);
                float l = 0.52f + c * 0.26f;
                r = l * 0.90f; g = l * 0.96f; b = l * 1.04f;
            } else { // Triton: pinkish-cream & frosty cyan nitrogen-ice cantaloupe plains
                float t1 = fbm3(n * 6.0f + Vec3{-0.7f, 1.9f, -2.5f}, 4);
                float t2 = fbm3(n * 14.0f, 3);
                Vec3 pink = {0.82f, 0.72f, 0.68f};
                Vec3 frost = {0.66f, 0.80f, 0.88f};
                Vec3 col = lerp3(pink, frost, smoothstep(0.38f, 0.72f, t1)) * (0.86f + 0.24f * t2);
                r = col.x; g = col.y; b = col.z;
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
    ID3D11VertexShader* polar_vs = nullptr;
    ID3D11PixelShader*  polar_ps = nullptr;
    ID3D11VertexShader* earth_atmo_vs = nullptr;
    ID3D11PixelShader*  earth_atmo_ps = nullptr;
    ID3D11VertexShader* asteroid_vs = nullptr;
    ID3D11PixelShader*  asteroid_ps = nullptr;
    ID3D11InputLayout*  asteroid_il = nullptr;
    ID3D11Buffer*       asteroid_cb = nullptr;
    ID3D11Buffer*       asteroid_vb = nullptr;
    ID3D11Buffer*       asteroid_ib = nullptr;
    ID3D11Buffer*       asteroid_inst_vb = nullptr;
    UINT                asteroid_index_count = 0;
    UINT                asteroid_instance_count = 0;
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
    ID3D11BlendState*        bs_alpha_hdr = nullptr;
    ID3D11BlendState*        bs_additive = nullptr;
    ID3D11BlendState*        bs_additive_hdr = nullptr;

    std::array<ID3D11ShaderResourceView*, SolarEphemeris::kBodyCount> body_srvs{};
    ID3D11ShaderResourceView* earth_colormap_srv = nullptr;

    void release() {
        auto rel = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
        rel(sky_vs); rel(sky_ps); rel(sky_cb);
        rel(planet_vs); rel(planet_ps); rel(planet_il); rel(planet_cb);
        rel(sphere_vb); rel(sphere_ib);
        rel(ring_vs); rel(ring_ps); rel(atmo_vs); rel(atmo_ps);
        rel(polar_vs); rel(polar_ps); rel(earth_atmo_vs); rel(earth_atmo_ps);
        rel(asteroid_vs); rel(asteroid_ps); rel(asteroid_il); rel(asteroid_cb);
        rel(asteroid_vb); rel(asteroid_ib); rel(asteroid_inst_vb);
        rel(ring_vb); rel(ring_ib);
        rel(line_vs); rel(line_ps); rel(line_il); rel(line_cb); rel(line_vb);
        rel(linear_wrap); rel(rs_cull_back); rel(rs_cull_front); rel(rs_cull_none);
        rel(dss_depth_rw); rel(dss_depth_off); rel(dss_depth_ro);
        rel(bs_opaque); rel(bs_alpha); rel(bs_alpha_hdr); rel(bs_additive); rel(bs_additive_hdr);
        rel(earth_colormap_srv);
        for (auto*& s : body_srvs) rel(s);
    }
};

ID3D11ShaderResourceView* load_hoi4_earth_colormap_dds(ID3D11Device* dev) {
    if (!dev) return nullptr;
    wchar_t exe_buf[MAX_PATH]{};
    const DWORD n = GetModuleFileNameW(nullptr, exe_buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return nullptr;
    const std::filesystem::path dds_path =
        std::filesystem::path(exe_buf).parent_path() / L"map" / L"terrain" / L"colormap_rgb_cityemissivemask_a.dds";
    std::ifstream in(dds_path, std::ios::binary | std::ios::ate);
    if (!in) return nullptr;
    const std::streamsize sz = in.tellg();
    if (sz < 128 + 64 * 64 * 4 || sz > 64 * 1024 * 1024) return nullptr;
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    in.seekg(0, std::ios::beg);
    if (!in.read(reinterpret_cast<char*>(buf.data()), sz)) return nullptr;

    auto rd_u32 = [&](size_t off) -> uint32_t {
        uint32_t v = 0;
        std::memcpy(&v, buf.data() + off, sizeof(v));
        return v;
    };
    if (rd_u32(0) != 0x20534444u || rd_u32(4) != 124u) return nullptr; // "DDS "
    const uint32_t h = rd_u32(12);
    const uint32_t w = rd_u32(16);
    const uint32_t rgb_bits = rd_u32(88);
    const uint32_t r_mask = rd_u32(92);
    if (w < 64u || w > 8192u || h < 64u || h > 8192u || rgb_bits != 32u) return nullptr;
    const size_t pixel_bytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
    if (buf.size() < 128u + pixel_bytes) return nullptr;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = (r_mask == 0x00FF0000u) ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{buf.data() + 128u, w * 4u, 0};

    ID3D11Texture2D* tex = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, &init, &tex)) || !tex) return nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    dev->CreateShaderResourceView(tex, nullptr, &srv);
    tex->Release();
    return srv;
}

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

    const std::string polar_hlsl = std::string(kEarthPolarCapHlslPart1) + kEarthPolarCapHlslPart2;
    if (!compile_shader_str(polar_hlsl.c_str(), "vs_main", "vs_5_0", &vsb, err)) return fail(err);
    device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g->polar_vs);
    vsb->Release(); vsb = nullptr;
    if (!compile_shader_str(polar_hlsl.c_str(), "ps_main", "ps_5_0", &psb, err)) return fail(err);
    device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g->polar_ps);
    psb->Release(); psb = nullptr;

    if (!compile_shader_str(kEarthAtmoHaloHlsl, "vs_main", "vs_5_0", &vsb, err)) return fail(err);
    device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g->earth_atmo_vs);
    vsb->Release(); vsb = nullptr;
    if (!compile_shader_str(kEarthAtmoHaloHlsl, "ps_main", "ps_5_0", &psb, err)) return fail(err);
    device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g->earth_atmo_ps);
    psb->Release(); psb = nullptr;

    // 3b. Stellaris instanced 3D asteroid belt shader + input layout
    if (!compile_shader_str(kAsteroidShaderHlsl, "vs_main", "vs_5_0", &vsb, err)) return fail(err);
    device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g->asteroid_vs);
    D3D11_INPUT_ELEMENT_DESC a_elems[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0, 0,  D3D11_INPUT_PER_VERTEX_DATA,   0},
        {"NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT,    0, 12, D3D11_INPUT_PER_VERTEX_DATA,   0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 24, D3D11_INPUT_PER_VERTEX_DATA,   0},
        {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0,  D3D11_INPUT_PER_INSTANCE_DATA, 1},
        {"TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1},
        {"TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D11_INPUT_PER_INSTANCE_DATA, 1},
    };
    device->CreateInputLayout(a_elems, 6, vsb->GetBufferPointer(), vsb->GetBufferSize(), &g->asteroid_il);
    vsb->Release(); vsb = nullptr;
    if (!compile_shader_str(kAsteroidShaderHlsl, "ps_main", "ps_5_0", &psb, err)) return fail(err);
    device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g->asteroid_ps);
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
        !make_cb(sizeof(AsteroidCB), &g->asteroid_cb) ||
        !make_cb(sizeof(float) * 16, &g->line_cb)) {
        return fail("Failed creating SolarRenderer constant buffers");
    }

    // 6. Sphere & ring meshes (128x192 -> 0.187u max diagonal chord sagitta < +0.55 skirt lift: 0% sawtooth seam!)
    std::vector<PlanetVertex> sv;
    std::vector<uint32_t> si;
    build_uv_sphere(128, 192, sv, si);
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

    // 6b. Stellaris faceted rocky/icy 3D asteroid mesh + 720-body instanced belt buffer
    {
        std::vector<PlanetVertex> av;
        std::vector<uint32_t> ai;
        build_asteroid_mesh(av, ai);
        g->asteroid_index_count = static_cast<UINT>(ai.size());
        const auto ainst = build_sol_asteroid_instances();
        g->asteroid_instance_count = static_cast<UINT>(ainst.size());

        D3D11_BUFFER_DESC vbd{};
        vbd.ByteWidth = static_cast<UINT>(av.size() * sizeof(PlanetVertex));
        vbd.Usage = D3D11_USAGE_IMMUTABLE;
        vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA vinit{av.data(), 0, 0};
        device->CreateBuffer(&vbd, &vinit, &g->asteroid_vb);

        D3D11_BUFFER_DESC ibd{};
        ibd.ByteWidth = static_cast<UINT>(ai.size() * sizeof(uint32_t));
        ibd.Usage = D3D11_USAGE_IMMUTABLE;
        ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
        D3D11_SUBRESOURCE_DATA iinit{ai.data(), 0, 0};
        device->CreateBuffer(&ibd, &iinit, &g->asteroid_ib);

        D3D11_BUFFER_DESC instd{};
        instd.ByteWidth = static_cast<UINT>(ainst.size() * sizeof(AsteroidInstance));
        instd.Usage = D3D11_USAGE_IMMUTABLE;
        instd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA inst_init{ainst.data(), 0, 0};
        device->CreateBuffer(&instd, &inst_init, &g->asteroid_inst_vb);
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
    // HDR-safe alpha blend for HOI4's MainScene (blends RGB smoothly while preserving MainScene bloom alpha untouched!)
    bsd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bsd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bsd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bsd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
    bsd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    bsd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bsd.RenderTarget[0].RenderTargetWriteMask =
        D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
    device->CreateBlendState(&bsd, &g->bs_alpha_hdr);
    bsd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    bsd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bsd.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
    bsd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    device->CreateBlendState(&bsd, &g->bs_additive);
    // HDR-safe additive blend for HOI4's MainScene (adds pure RGB radiance while keeping bloom alpha untouched!)
    bsd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bsd.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
    bsd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
    bsd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    device->CreateBlendState(&bsd, &g->bs_additive_hdr);

    // 8. Procedural PBR planet & moon textures + real HOI4 Earth colormap DDS for far-side backing!
    for (size_t i = 0; i < SolarEphemeris::kBodyCount; ++i) {
        g->body_srvs[i] = create_procedural_planet_tex(device, static_cast<BodyId>(i));
    }
    g->earth_colormap_srv = load_hoi4_earth_colormap_dds(device);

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
                                      bool depth_test_existing_world,
                                      float earth_map_w,
                                      float earth_map_h,
                                      float earth_water_height,
                                      float earth_equator_ratio,
                                      const Vec3& cam_look_dir) {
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
    const bool is_earth_orbit_sky = (observer_body == BodyId::Earth && depth_test_existing_world);
    const float w_map = (earth_map_w > 16.0f) ? earth_map_w : 5632.0f;
    const float h_map = (earth_map_h > 16.0f) ? earth_map_h : 2048.0f;
    const float eq_map = (earth_equator_ratio > 0.05f && earth_equator_ratio < 0.95f) ? earth_equator_ratio : (672.0f / 2048.0f);
    const Vec3 look_n = normalize(cam_look_dir);

    // Fixed astronomical Vernal-Equinox alignment + Earth's real 23.44-deg axial obliquity!
    // 100% independent of camera coordinates so sky bodies NEVER spin, jitter, or jump across the Date Line —
    // they stay bolted rigidly to the 3D celestial sphere and rotate 1:1 on GPU with Earth & the starfield!
    auto ecliptic_to_earth_celestial = [](const Vec3& v) -> Vec3 {
        constexpr float kYaw   = 1.77f;
        constexpr float kObliq = 23.44f * kDeg2Rad;
        const float cy = std::cos(kYaw), sy = std::sin(kYaw);
        const float co = std::cos(kObliq), so = std::sin(kObliq);
        const float x1 =  v.x * cy + v.z * sy;
        const float y1 =  v.y;
        const float z1 = -v.x * sy + v.z * cy;
        return normalize(Vec3{x1, y1 * co + z1 * so, -y1 * so + z1 * co});
    };

    for (const auto& sb : sky_bodies) {
        const auto& def = eph.def(sb.id);
        Vec3 dir = sb.direction;
        Vec3 sdir = sb.sun_dir;
        float app_r = sb.apparent_radius;
        if (is_earth_orbit_sky) {
            dir  = ecliptic_to_earth_celestial(sb.direction);
            sdir = sb.is_sun ? Vec3{0.0f, 1.0f, 0.0f} : ecliptic_to_earth_celestial(sb.sun_dir);
            if (sb.id == BodyId::Moon) {
                app_r = 0.044f;
            } else if (sb.id == BodyId::Sun) {
                app_r = 0.032f;
            } else if (sb.id == BodyId::Jupiter) {
                app_r = 0.022f;
            } else if (sb.id == BodyId::Saturn) {
                app_r = 0.020f;
            } else if (sb.id == BodyId::Mars) {
                app_r = 0.015f;
            } else {
                app_r = clampf(app_r * 1.40f, 0.010f, 0.017f);
            }
        }
        const float r = std::tan(app_r) * sky_dist;
        // For Earth-sky GPU-live celestial lock, World holds pure local scale+spin+tilt (VS translates on live GPU!).
        const Mat4 world = is_earth_orbit_sky
            ? (Mat4::scaling(r, r, r) * Mat4::rotation_y(sb.spin_angle) * Mat4::rotation_z(def.axial_tilt))
            : (Mat4::scaling(r, r, r) * Mat4::rotation_y(sb.spin_angle) * Mat4::rotation_z(def.axial_tilt) * Mat4::translation(dir * sky_dist));
        const Mat4 world_t = Mat4::transpose(world);

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(gpu_->planet_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) && mapped.pData) {
            PlanetCB cb{};
            std::memcpy(cb.world, world_t.m, sizeof(cb.world));
            std::memcpy(cb.view_proj, rot_vp_t.m, sizeof(cb.view_proj));
            cb.sun_dir_and_emissive[0] = sdir.x;
            cb.sun_dir_and_emissive[1] = sdir.y;
            cb.sun_dir_and_emissive[2] = sdir.z;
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
            cb.extra_params[2] = 0.22f;
            if (is_earth_orbit_sky) {
                cb.sky_geo_dir[0] = dir.x;
                cb.sky_geo_dir[1] = dir.y;
                cb.sky_geo_dir[2] = dir.z;
                cb.sky_geo_dir[3] = sky_dist;
                cb.sky_map_params[0] = w_map;
                cb.sky_map_params[1] = h_map;
                cb.sky_map_params[2] = earth_water_height;
                cb.sky_map_params[3] = eq_map;
                cb.sky_fallback_cam[0] = cam_eye.x;
                cb.sky_fallback_cam[1] = cam_eye.y;
                cb.sky_fallback_cam[2] = cam_eye.z;
                cb.sky_fallback_look[0] = look_n.x;
                cb.sky_fallback_look[1] = look_n.y;
                cb.sky_fallback_look[2] = look_n.z;
            }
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

void SolarRenderer::render_earth_polar_caps(ID3D11DeviceContext* ctx,
                                            uint32_t vp_w,
                                            uint32_t vp_h,
                                            float map_w,
                                            float map_h,
                                            float water_height,
                                            float equator_ratio,
                                            const Vec3& cam_eye,
                                            const Vec3& cam_look_dir,
                                            const Mat4& view_proj_lh,
                                            const float day_night_sun_dir[4],
                                            float time_sec) {
    if (!ready_ || !gpu_ || !ctx || !gpu_->polar_vs || !gpu_->polar_ps || vp_w == 0 || vp_h == 0) return;

    const float w = (map_w > 16.0f) ? map_w : 5632.0f;
    const float h = (map_h > 16.0f) ? map_h : 2048.0f;
    const float wh = water_height;
    const float eq = (equator_ratio > 0.05f && equator_ratio < 0.95f) ? equator_ratio : (672.0f / 2048.0f);
    const Vec3 d = normalize(cam_look_dir);
    const Mat4 vp_t = Mat4::transpose(view_proj_lh);
    const bool has_cm = (gpu_->earth_colormap_srv != nullptr) &&
                        (std::fabs(w - 5632.0f) < 16.0f && std::fabs(h - 2048.0f) < 16.0f);
    ID3D11ShaderResourceView* cm_srv = has_cm ? gpu_->earth_colormap_srv : gpu_->body_srvs[static_cast<size_t>(BodyId::Earth)];

    // Note: World3DHost binds HOI4's live GPU MainScene b0 directly to VS/PS slot b1 BEFORE this call!
    // Always bind only slot b0 (planet_cb) so slot b1 stays untouched across all 4 passes (zero frame lag!).
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(ctx->Map(gpu_->planet_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) && mapped.pData) {
        PlanetCB cb{};
        std::memcpy(cb.view_proj, vp_t.m, sizeof(cb.view_proj));
        cb.sun_dir_and_emissive[0] = day_night_sun_dir ? day_night_sun_dir[1] : 0.35f;
        cb.sun_dir_and_emissive[1] = day_night_sun_dir ? day_night_sun_dir[2] : 0.85f;
        cb.sun_dir_and_emissive[2] = day_night_sun_dir ? day_night_sun_dir[3] : -0.38f;
        cb.sun_dir_and_emissive[3] = time_sec;
        cb.cam_pos_and_time[0] = cam_eye.x;
        cb.cam_pos_and_time[1] = cam_eye.y;
        cb.cam_pos_and_time[2] = cam_eye.z;
        cb.cam_pos_and_time[3] = 0.0f;
        cb.atmo_color_and_str[0] = d.x;
        cb.atmo_color_and_str[1] = d.y;
        cb.atmo_color_and_str[2] = d.z;
        cb.atmo_color_and_str[3] = 0.0f;
        cb.tint_and_flags[0] = w;
        cb.tint_and_flags[1] = h;
        cb.tint_and_flags[2] = wh;
        cb.tint_and_flags[3] = eq;
        cb.extra_params[0] = day_night_sun_dir ? day_night_sun_dir[0] : 0.0f;
        cb.extra_params[1] = 0.0f; // Pass 1a: full-globe HOI4 colormap backing + organic Arctic sea ice + Antarctica
        cb.extra_params[2] = has_cm ? 1.0f : 0.0f;
        std::memcpy(mapped.pData, &cb, sizeof(cb));
        ctx->Unmap(gpu_->planet_cb, 0);
    }

    ctx->OMSetDepthStencilState(gpu_->dss_depth_rw, 0);
    ctx->OMSetBlendState(gpu_->bs_opaque, nullptr, 0xFFFFFFFFu);
    ctx->RSSetState(gpu_->rs_cull_back);
    UINT stride = sizeof(PlanetVertex), offset = 0;
    ctx->IASetInputLayout(gpu_->planet_il);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->IASetVertexBuffers(0, 1, &gpu_->sphere_vb, &stride, &offset);
    ctx->IASetIndexBuffer(gpu_->sphere_ib, DXGI_FORMAT_R32_UINT, 0);
    ctx->VSSetShader(gpu_->polar_vs, nullptr, 0);
    ctx->PSSetShader(gpu_->polar_ps, nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, &gpu_->planet_cb);
    ctx->PSSetConstantBuffers(0, 1, &gpu_->planet_cb);
    ctx->PSSetShaderResources(0, 1, &cm_srv);
    ctx->PSSetSamplers(0, 1, &gpu_->linear_wrap);
    ctx->DrawIndexed(gpu_->sphere_index_count, 0, 0);

    // Pass 1b: Hardware-depth-occluded Ocean Seam Feather Skirt (altitude-adaptive radius, evaluated live on GPU!)
    if (gpu_->bs_alpha_hdr) {
        if (SUCCEEDED(ctx->Map(gpu_->planet_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) && mapped.pData) {
            PlanetCB cb{};
            std::memcpy(cb.view_proj, vp_t.m, sizeof(cb.view_proj));
            cb.sun_dir_and_emissive[0] = day_night_sun_dir ? day_night_sun_dir[1] : 0.35f;
            cb.sun_dir_and_emissive[1] = day_night_sun_dir ? day_night_sun_dir[2] : 0.85f;
            cb.sun_dir_and_emissive[2] = day_night_sun_dir ? day_night_sun_dir[3] : -0.38f;
            cb.sun_dir_and_emissive[3] = time_sec;
            cb.cam_pos_and_time[0] = cam_eye.x;
            cb.cam_pos_and_time[1] = cam_eye.y;
            cb.cam_pos_and_time[2] = cam_eye.z;
            cb.atmo_color_and_str[0] = d.x;
            cb.atmo_color_and_str[1] = d.y;
            cb.atmo_color_and_str[2] = d.z;
            cb.tint_and_flags[0] = w;
            cb.tint_and_flags[1] = h;
            cb.tint_and_flags[2] = wh;
            cb.tint_and_flags[3] = eq;
            cb.extra_params[0] = day_night_sun_dir ? day_night_sun_dir[0] : 0.0f;
            cb.extra_params[1] = 1.0f; // Ocean feather skirt mode (GPU computes smoothstep(500, 950, liveCamY))
            cb.extra_params[2] = 0.0f;
            std::memcpy(mapped.pData, &cb, sizeof(cb));
            ctx->Unmap(gpu_->planet_cb, 0);
        }
        ctx->OMSetDepthStencilState(gpu_->dss_depth_ro, 0);
        ctx->OMSetBlendState(gpu_->bs_alpha_hdr, nullptr, 0xFFFFFFFFu);
        ctx->DrawIndexed(gpu_->sphere_index_count, 0, 0);
    }

    // 2. Zero-Lag GPU-Live Volumetric Sapphire-Blue Earth Atmosphere Halo (intensity computed on GPU from live cam_y!)
    if (gpu_->earth_atmo_vs && gpu_->earth_atmo_ps && gpu_->bs_additive_hdr) {
        ctx->OMSetDepthStencilState(gpu_->dss_depth_ro, 0);
        ctx->OMSetBlendState(gpu_->bs_additive_hdr, nullptr, 0xFFFFFFFFu);
        ctx->VSSetShader(gpu_->earth_atmo_vs, nullptr, 0);
        ctx->PSSetShader(gpu_->earth_atmo_ps, nullptr, 0);

        // Pass 2a: Outer volumetric sapphire halo shell (R * 1.085, CullMode=FRONT)
        if (SUCCEEDED(ctx->Map(gpu_->planet_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) && mapped.pData) {
            PlanetCB cb{};
            std::memcpy(cb.view_proj, vp_t.m, sizeof(cb.view_proj));
            cb.sun_dir_and_emissive[3] = 0.0f;
            cb.cam_pos_and_time[0] = cam_eye.x;
            cb.cam_pos_and_time[1] = cam_eye.y;
            cb.cam_pos_and_time[2] = cam_eye.z;
            cb.atmo_color_and_str[0] = d.x;
            cb.atmo_color_and_str[1] = d.y;
            cb.atmo_color_and_str[2] = d.z;
            cb.tint_and_flags[0] = w;
            cb.tint_and_flags[1] = h;
            cb.tint_and_flags[2] = wh;
            cb.tint_and_flags[3] = eq;
            cb.extra_params[0] = 1.085f;
            cb.extra_params[1] = 2.2f;
            std::memcpy(mapped.pData, &cb, sizeof(cb));
            ctx->Unmap(gpu_->planet_cb, 0);
        }
        ctx->RSSetState(gpu_->rs_cull_front);
        ctx->VSSetConstantBuffers(0, 1, &gpu_->planet_cb);
        ctx->PSSetConstantBuffers(0, 1, &gpu_->planet_cb);
        ctx->DrawIndexed(gpu_->sphere_index_count, 0, 0);

        // Pass 2b: Delicate front-face Rayleigh atmospheric limb haze hugging Earth's outer curved horizon
        if (SUCCEEDED(ctx->Map(gpu_->planet_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) && mapped.pData) {
            PlanetCB cb{};
            std::memcpy(cb.view_proj, vp_t.m, sizeof(cb.view_proj));
            cb.sun_dir_and_emissive[3] = 1.0f;
            cb.cam_pos_and_time[0] = cam_eye.x;
            cb.cam_pos_and_time[1] = cam_eye.y;
            cb.cam_pos_and_time[2] = cam_eye.z;
            cb.atmo_color_and_str[0] = d.x;
            cb.atmo_color_and_str[1] = d.y;
            cb.atmo_color_and_str[2] = d.z;
            cb.tint_and_flags[0] = w;
            cb.tint_and_flags[1] = h;
            cb.tint_and_flags[2] = wh;
            cb.tint_and_flags[3] = eq;
            cb.extra_params[0] = 1.085f;
            cb.extra_params[1] = 2.2f;
            std::memcpy(mapped.pData, &cb, sizeof(cb));
            ctx->Unmap(gpu_->planet_cb, 0);
        }
        ctx->RSSetState(gpu_->rs_cull_back);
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
                                        float time_sec,
                                        BodyId skip_body) {
    if (!ready_ || !gpu_ || !ctx || !rtv || !dsv || vp_w == 0 || vp_h == 0) return;

    const float clear_col[4] = {0.005f, 0.008f, 0.017f, 1.0f};
    ctx->ClearRenderTargetView(rtv, clear_col);
    ctx->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);

    const float aspect = static_cast<float>(vp_w) / std::max(1.0f, static_cast<float>(vp_h));
    const Vec3 eye = cam.eye_position();
    const Mat4 view = Mat4::look_at_lh(eye, cam.target, {0.0f, 1.0f, 0.0f});
    const Mat4 proj = Mat4::perspective_fov_lh(cam.fov_y, aspect, 0.06f, 1600.0f);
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
            // Hide Moon's bright orbital streak when zoomed into Moon in-place gameplay so the lunar silhouette stays clean!
            if (skip_body == BodyId::Moon && bid == BodyId::Moon) continue;
            const auto& d = eph.def(bid);
            if (d.orbit_radius <= 0.01f) continue;

            const auto pts = eph.sample_orbit_ring(bid, 160);
            if (pts.size() < 2 || pts.size() * 2 > gpu_->line_vb_cap) continue;

            const bool hi = (bid == hovered_body || bid == selected_body);
            const bool parent_hi = d.is_minor_moon && (d.parent == hovered_body || d.parent == selected_body);
            float alpha = hi ? 0.92f
                             : (d.playable ? 0.58f
                                           : (d.is_minor_moon ? (parent_hi ? 0.62f : 0.26f) : 0.32f));
            if (skip_body == BodyId::Moon && bid == BodyId::Earth) alpha *= 0.20f;
            const float boost = (hi || parent_hi) ? 1.48f : 1.05f;
            const Vec3 bpos = eph.state(bid).position;
            const Vec3 center = (d.parent == BodyId::Count) ? Vec3{0.0f, 0.0f, 0.0f} : eph.state(d.parent).position;
            const float b_ang = std::atan2(bpos.z - center.z, bpos.x - center.x);
            const float tan_half_fov = std::tan(cam.fov_y * 0.5f);
            const float inv_vp_h = 1.0f / std::max(1.0f, static_cast<float>(vp_h));
            const float width_scale = d.is_minor_moon ? 0.55f : 1.0f;
            const float base_world_w = clampf(cam.distance * 0.0024f + d.orbit_radius * 0.0020f, 0.045f, 0.42f) * width_scale;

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
                    const float min_px = d.is_minor_moon ? 1.15f : 1.75f;
                    const float half_w = std::max(base_world_w, px_world * min_px) * (hi ? 1.45f : 1.0f);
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

    // 2b. Stellaris Instanced 3D Rocky Main Asteroid Belt & Icy Kuiper Belt (freezes cleanly on HOI4 Space pause!)
    if (gpu_->asteroid_vs && gpu_->asteroid_ps && gpu_->asteroid_il &&
        gpu_->asteroid_vb && gpu_->asteroid_ib && gpu_->asteroid_inst_vb &&
        gpu_->asteroid_index_count > 0 && gpu_->asteroid_instance_count > 0) {
        D3D11_MAPPED_SUBRESOURCE amap{};
        if (SUCCEEDED(ctx->Map(gpu_->asteroid_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &amap)) && amap.pData) {
            AsteroidCB acb{};
            std::memcpy(acb.view_proj, vp_t.m, sizeof(acb.view_proj));
            acb.cam_pos_and_time[0] = eye.x;
            acb.cam_pos_and_time[1] = eye.y;
            acb.cam_pos_and_time[2] = eye.z;
            acb.cam_pos_and_time[3] = static_cast<float>(eph.time());
            acb.sun_pos_and_belt[0] = 0.0f;
            acb.sun_pos_and_belt[1] = 0.0f;
            acb.sun_pos_and_belt[2] = 0.0f;
            acb.sun_pos_and_belt[3] = 1.0f;
            std::memcpy(amap.pData, &acb, sizeof(acb));
            ctx->Unmap(gpu_->asteroid_cb, 0);
        }
        ctx->OMSetDepthStencilState(gpu_->dss_depth_rw, 0);
        ctx->OMSetBlendState(gpu_->bs_opaque, nullptr, 0xFFFFFFFFu);
        ctx->RSSetState(gpu_->rs_cull_back);
        ctx->IASetInputLayout(gpu_->asteroid_il);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11Buffer* vbs[2] = {gpu_->asteroid_vb, gpu_->asteroid_inst_vb};
        UINT strides[2] = {sizeof(PlanetVertex), sizeof(AsteroidInstance)};
        UINT offs[2] = {0u, 0u};
        ctx->IASetVertexBuffers(0, 2, vbs, strides, offs);
        ctx->IASetIndexBuffer(gpu_->asteroid_ib, DXGI_FORMAT_R32_UINT, 0u);
        ctx->VSSetShader(gpu_->asteroid_vs, nullptr, 0);
        ctx->PSSetShader(gpu_->asteroid_ps, nullptr, 0);
        ctx->VSSetConstantBuffers(0, 1, &gpu_->asteroid_cb);
        ctx->PSSetConstantBuffers(0, 1, &gpu_->asteroid_cb);
        ctx->DrawIndexedInstanced(gpu_->asteroid_index_count, gpu_->asteroid_instance_count, 0u, 0, 0u);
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
        if (bid == skip_body) continue;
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
            // Subtle cosmic bounce on gas-giant night hemispheres so Jupiter's bands read softly with crisp terminators!
            cb.extra_params[2] = (bid == BodyId::Jupiter || bid == BodyId::Saturn ||
                                  bid == BodyId::Uranus  || bid == BodyId::Neptune) ? 0.095f : 0.25f;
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

    // 4b. Soft Translucent Stellaris Asteroid Belt & Kuiper Belt Cosmic Dust Ribbons
    for (const auto& belt : eph.asteroid_belts()) {
        // ring_vb spans r=[1.0..1.88] with midpoint r=1.44 -> divide r_mid by 1.44 for exact concentric alignment!
        const float r_mid = 0.5f * (belt.inner_radius + belt.outer_radius);
        const float r_scale = r_mid / 1.44f;
        const Mat4 world = Mat4::scaling(r_scale, 1.0f, r_scale) *
                           Mat4::rotation_y(static_cast<float>(eph.time()) * belt.orbit_speed * 0.4f);
        const Mat4 world_t = Mat4::transpose(world);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(gpu_->planet_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) && mapped.pData) {
            PlanetCB cb{};
            std::memcpy(cb.world, world_t.m, sizeof(cb.world));
            std::memcpy(cb.view_proj, vp_t.m, sizeof(cb.view_proj));
            cb.atmo_color_and_str[0] = 2.0f; // Asteroid belt dust mode!
            cb.tint_and_flags[0] = belt.dust_rgb[0];
            cb.tint_and_flags[1] = belt.dust_rgb[1];
            cb.tint_and_flags[2] = belt.dust_rgb[2];
            cb.tint_and_flags[3] = belt.dust_alpha;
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
            if (bid == skip_body) continue;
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
    const Mat4 proj = Mat4::perspective_fov_lh(cam.fov_y, aspect, 0.06f, 1600.0f);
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
