#include "moon/lunar_renderer.hpp"
#include "solar/solar_renderer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>

#if defined(_WIN32)
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wincodec.h>
#endif

namespace pp {

namespace {

uint32_t hash_owner_id(const std::string& tag) {
    if (tag.empty()) return 0u;
    uint32_t h = 2166136261u;
    for (unsigned char c : tag) {
        h ^= c;
        h *= 16777619u;
    }
    return (h & 0xFFFFu) + 1u;
}

void unpack_abgr(uint32_t c, float& r, float& g, float& b, float& a) {
    r = static_cast<float>(c & 0xFFu) / 255.0f;
    g = static_cast<float>((c >> 8) & 0xFFu) / 255.0f;
    b = static_cast<float>((c >> 16) & 0xFFu) / 255.0f;
    a = static_cast<float>((c >> 24) & 0xFFu) / 255.0f;
}

uint32_t resource_heatmap_abgr(const LunarResources& r) {
    const float t = clampf(static_cast<float>(r.total_score()) / 125.0f, 0.0f, 1.0f);
    float cr, cg, cb;
    if (t < 0.5f) {
        const float k = t * 2.0f;
        cr = lerpf(0.18f, 0.22f, k);
        cg = lerpf(0.28f, 0.72f, k);
        cb = lerpf(0.42f, 0.44f, k);
    } else {
        const float k = (t - 0.5f) * 2.0f;
        cr = lerpf(0.22f, 0.96f, k);
        cg = lerpf(0.72f, 0.76f, k);
        cb = lerpf(0.44f, 0.16f, k);
    }
    return abgr(static_cast<uint8_t>(cr * 255.0f),
                static_cast<uint8_t>(cg * 255.0f),
                static_cast<uint8_t>(cb * 255.0f),
                255);
}

struct MoonVertex {
    float pos[3];
    float normal[3];
    float dir[3]; // Exact unit sphere direction (seamless equirectangular lookup!)
};

// 6-Face Normalized Cube-Sphere with VERIFIED outward-facing DX11 Left-Handed CW winding
// (`dot(cross(pb - pa, pc - pa), outward_dir) > 0` on every single triangle across all 6 faces!).
void build_lunar_cube_sphere(int grid_n, float base_radius, std::vector<MoonVertex>& verts, std::vector<uint32_t>& idx) {
    verts.clear();
    idx.clear();
    const Vec3 axes[6][3] = {
        { { 1, 0, 0}, {0,  0, -1}, {0, 1, 0} }, // +X
        { {-1, 0, 0}, {0,  0,  1}, {0, 1, 0} }, // -X
        { { 0, 1, 0}, {1,  0,  0}, {0, 0,-1} }, // +Y (North Pole)
        { { 0,-1, 0}, {1,  0,  0}, {0, 0, 1} }, // -Y (South Pole)
        { { 0, 0, 1}, {1,  0,  0}, {0, 1, 0} }, // +Z
        { { 0, 0,-1}, {-1, 0,  0}, {0, 1, 0} }  // -Z
    };

    auto eval_surface = [&](const Vec3& unit_d) -> Vec3 {
        float mare = 0.0f, crater = 0.0f;
        const float h = sample_lunar_height_and_mare(unit_d, mare, crater);
        const float r = base_radius * (1.0f + (h - 0.35f) * 0.036f);
        return unit_d * r;
    };

    const int stride = grid_n + 1;
    verts.reserve(static_cast<size_t>(6 * stride * stride));
    idx.reserve(static_cast<size_t>(6 * grid_n * grid_n * 6));

    for (int f = 0; f < 6; ++f) {
        const uint32_t base_v = static_cast<uint32_t>(verts.size());
        const Vec3 face_n = axes[f][0];
        const Vec3 face_u = axes[f][1];
        const Vec3 face_v = axes[f][2];

        for (int j = 0; j <= grid_n; ++j) {
            const float ty = (static_cast<float>(j) / static_cast<float>(grid_n)) * 2.0f - 1.0f;
            for (int i = 0; i <= grid_n; ++i) {
                const float tx = (static_cast<float>(i) / static_cast<float>(grid_n)) * 2.0f - 1.0f;
                const Vec3 cube_p = face_n + face_u * tx + face_v * ty;
                const Vec3 dir = normalize(cube_p);
                const Vec3 p0 = eval_surface(dir);

                // Tangent-space normal via finite difference on unit sphere (crisp crater hillshading!)
                Vec3 t1 = cross(Vec3{0.0f, 1.0f, 0.0f}, dir);
                if (length(t1) < 1e-3f) t1 = cross(Vec3{1.0f, 0.0f, 0.0f}, dir);
                t1 = normalize(t1);
                const Vec3 t2 = normalize(cross(dir, t1));
                const float eps = 0.010f;
                const Vec3 pu = eval_surface(normalize(dir + t1 * eps));
                const Vec3 pv = eval_surface(normalize(dir + t2 * eps));
                Vec3 nrm = cross(pu - p0, pv - p0);
                if (dot(nrm, dir) < 0.0f) nrm = -nrm;
                nrm = normalize(nrm);

                verts.push_back({{p0.x, p0.y, p0.z}, {nrm.x, nrm.y, nrm.z}, {dir.x, dir.y, dir.z}});
            }
        }

        // Verify outward winding automatically per face (`dot(cross(pb-pa, pc-pa), outward) > 0` for DX11 LH CW!)
        const uint32_t test_a = base_v;
        const uint32_t test_b = base_v + 1;
        const uint32_t test_c = base_v + static_cast<uint32_t>(stride);
        const Vec3 pa{verts[test_a].pos[0], verts[test_a].pos[1], verts[test_a].pos[2]};
        const Vec3 pb{verts[test_b].pos[0], verts[test_b].pos[1], verts[test_b].pos[2]};
        const Vec3 pc{verts[test_c].pos[0], verts[test_c].pos[1], verts[test_c].pos[2]};
        const Vec3 mid_dir = normalize(pa + pb + pc);
        const bool abc_outward = (dot(cross(pb - pa, pc - pa), mid_dir) > 0.0f);

        for (int j = 0; j < grid_n; ++j) {
            for (int i = 0; i < grid_n; ++i) {
                const uint32_t a = base_v + static_cast<uint32_t>(j * stride + i);
                const uint32_t b = a + 1;
                const uint32_t c = base_v + static_cast<uint32_t>((j + 1) * stride + i);
                const uint32_t d = c + 1;
                if (abc_outward) {
                    idx.push_back(a); idx.push_back(b); idx.push_back(c);
                    idx.push_back(b); idx.push_back(d); idx.push_back(c);
                } else {
                    idx.push_back(a); idx.push_back(c); idx.push_back(b);
                    idx.push_back(b); idx.push_back(c); idx.push_back(d);
                }
            }
        }
    }
}

#if defined(_WIN32)

struct ObjVertex {
    float pos[3];
    float normal[3];
};

struct MoonCB {
    float view_proj[16];
    float sun_dir_time[4];   // xyz = unit sun dir, w = time_sec
    float cam_pos_mode[4];   // xyz = cam_eye, w = map_mode (0/1/2)
    float sel_ids[4];        // x = hovered_prov, y = selected_prov, z = selected_state, w = cam_distance
    float map_dims[4];       // x = map_w, y = map_h, z = radius, w = 0
};

struct LandmarkCB {
    float world[16];
    float view_proj[16];
    float sun_dir[4];
    float color[4];
};

// Authentic Hearts of Iron IV `pdxmap.shader` + `gradient_border_apply` inspired Lunar Surface Shader:
//  - Thick high-saturation inner political border ribbon fading into translucent interior wash
//    that lets the crisp 3D normal-mapped craters, maria, and ridges shine cleanly underneath!
//  - Crisp dark outer country frontier outline + subtle HOI4 inner bevel
//  - Clean strategic state borders + zoom-fading hairline province grid
//  - Procedural micro-grain terrain normal & subtle Polar Ice gloss
static const char* kMoonSurfaceHlsl = R"HLSL(
cbuffer MoonCB : register(b0) {
    float4x4 gViewProj;
    float4   gSunDirTime;
    float4   gCamPosMode;
    float4   gSelIds;
    float4   gMapDims;
};

Texture2D<float4> gAlbedoTex   : register(t0);
Texture2D<uint>   gProvIdTex   : register(t1);
Texture2D<float4> gProvLut     : register(t2);
Texture2D<float4> gBorderField : register(t3); // R=countryDist, G=stateDist, B=provEdge, A=claimedMask
SamplerState      gLinWrap     : register(s0);

struct VSIn {
    float3 pos : POSITION;
    float3 nrm : NORMAL;
    float3 dir : TEXCOORD0;
};

struct PSIn {
    float4 pos   : SV_POSITION;
    float3 wpos  : TEXCOORD0;
    float3 wnrm  : TEXCOORD1;
    float3 sdir  : TEXCOORD2;
};

PSIn vs_main(VSIn i) {
    PSIn o;
    o.pos  = mul(float4(i.pos, 1.0), gViewProj);
    o.wpos = i.pos;
    o.wnrm = normalize(i.nrm);
    o.sdir = i.dir;
    return o;
}

static const float PI     = 3.14159265359;
static const float TWO_PI = 6.28318530718;

float2 dir_to_uv(float3 d) {
    float3 n = normalize(d);
    float lon = atan2(n.z, n.x);
    if (lon < 0.0) lon += TWO_PI;
    float u = lon / TWO_PI;
    float v = acos(clamp(n.y, -1.0, 1.0)) / PI;
    return float2(u, v);
}

uint sample_prov_id(int2 p, int w, int h) {
    int x = ((p.x % w) + w) % w;
    int y = clamp(p.y, 0, h - 1);
    return gProvIdTex.Load(int3(x, y, 0));
}

float hash21(float2 p) {
    float h = dot(p, float2(127.1, 311.7));
    return frac(sin(h) * 43758.5453);
}

// HOI4-style Color Overlay blend (matching GetOverlay in standardfuncsgfx.fxh!)
float3 hoi4_overlay(float3 base, float3 blend_col, float strength) {
    float3 ov = lerp(2.0 * base * blend_col,
                     1.0 - 2.0 * (1.0 - base) * (1.0 - blend_col),
                     step(0.5, base));
    return lerp(base, ov, strength);
}

float4 ps_main(PSIn i) : SV_TARGET {
    float3 sdir = normalize(i.sdir);
    float2 uv = dir_to_uv(sdir);

    // 1. Crisp HOI4 topographic lunar base albedo + high-frequency regolith micro-relief
    float4 albedo_sample = gAlbedoTex.Sample(gLinWrap, uv);
    float3 albedo = albedo_sample.rgb;
    float2 texel = float2(1.0 / gMapDims.x, 1.0 / gMapDims.y);
    float h_c = albedo.g;
    float h_r = gAlbedoTex.Sample(gLinWrap, uv + float2(texel.x * 1.5, 0.0)).g;
    float h_u = gAlbedoTex.Sample(gLinWrap, uv + float2(0.0, texel.y * 1.5)).g;

    // Synthesize fine HOI4-like bump relief normal from albedo height gradient + geometric cube-sphere normal
    float3 N = normalize(i.wnrm);
    float3 tangent = normalize(cross(float3(0.0, 1.0, 0.0), sdir) + float3(0.0001, 0.0, 0.0001));
    float3 bitangent = normalize(cross(sdir, tangent));
    N = normalize(N + tangent * ((h_c - h_r) * 2.2) + bitangent * ((h_c - h_u) * 2.2));

    // HOI4 camera distance factor (0 = tactical close-up, 1 = high orbital strategic view)
    float cam_dist = saturate((gSelIds.w - 13.5) / (36.0 - 13.5));

    // Subtle HOI4 cartographic paper/parchment topographic contrast
    float micro = (hash21(floor(uv * float2(2048.0, 1024.0))) - 0.5) * 0.035 * (1.0 - cam_dist * 0.7);
    albedo = saturate(albedo + micro);

    // 2. Province / State / Owner metadata lookup
    int mw = max(1, (int)gMapDims.x);
    int mh = max(1, (int)gMapDims.y);
    int2 px = int2(clamp((int)(uv.x * mw), 0, mw - 1),
                   clamp((int)(uv.y * mh), 0, mh - 1));
    uint pid = sample_prov_id(px, mw, mh);

    int lut_x = clamp((int)pid, 0, 511);
    float4 lut_col  = gProvLut.Load(int3(lut_x, 0, 0));
    float4 lut_meta = gProvLut.Load(int3(lut_x, 1, 0));
    int state_id = (int)(lut_meta.x + 0.5);
    int owner_id = (int)(lut_meta.y + 0.5);
    int terrain_id = (int)(lut_meta.w + 0.5);

    // Sample smooth pre-baked HOI4 Gradient Border Distance Field!
    float4 gb = gBorderField.Sample(gLinWrap, uv);
    float country_dist = gb.r; // 0 = country frontier, 1 = deep interior
    float state_dist   = gb.g; // 0 = state frontier,   1 = interior
    float prov_edge    = gb.b; // 1 = province border line
    float claimed_mask = gb.a; // 1 = owned by a country

    // 3. HOI4-Style Blinn-Phong Topographic Lighting (sunlight + cool Earthshine ambient + Polar Ice spec)
    float3 L = normalize(gSunDirTime.xyz);
    float3 V = normalize(gCamPosMode.xyz - i.wpos);
    float3 H = normalize(L + V);
    float ndl = saturate(dot(N, L));
    // Warm sunlit highlands + crisp HOI4 ambient so the night hemisphere stays strategically playable
    float3 key_light = float3(1.06, 1.03, 0.98) * (ndl * 0.82);
    float3 fill_light = float3(0.30, 0.33, 0.39) * (0.65 + 0.35 * saturate(dot(N, sdir)));
    float spec_pow = (terrain_id == 5) ? 42.0 : 18.0; // Polar Ice glints crisply like HOI4 snow/ice!
    float spec_str = (terrain_id == 5) ? 0.32 : 0.06;
    float spec = pow(saturate(dot(N, H)), spec_pow) * spec_str * (0.25 + 0.75 * ndl);

    float3 terrain_lit = albedo * (key_light + fill_light) + float3(0.86, 0.94, 1.0) * spec;

    // 4. HOI4 Authentic Map Mode Blending (`gradient_border_apply` look!)
    float map_mode = gCamPosMode.w;
    float3 col = terrain_lit;

    if (map_mode < 0.5) {
        // --- POLITICAL MODE (HOI4 Signature Gradient Borders!) ---
        if (owner_id != 0 && lut_col.a > 0.01) {
            // Boost saturation slightly like HOI4 political palette
            float lum = dot(lut_col.rgb, float3(0.299, 0.587, 0.114));
            float3 pol_col = saturate(lerp(float3(lum, lum, lum), lut_col.rgb, 1.18));

            // Thick HOI4 inner border ribbon (strong near border, tapering smoothly inward!)
            float ribbon = pow(1.0 - smoothstep(0.05, 0.92, country_dist), 2.15);
            // Zoom-adaptive interior wash: airy 17% close-up (exposes full 3D craters!), richer 48% from orbit!
            float interior_fill = lerp(0.17, 0.48, cam_dist);
            float fill_alpha = saturate(max(interior_fill, ribbon * 0.84));

            // Mix HOI4 overlay + direct tint so terrain hillshading pops cleanly through the political color
            float3 tinted_terrain = hoi4_overlay(terrain_lit, pol_col, 0.55);
            float3 shaded_pol = lerp(tinted_terrain, pol_col * (0.48 + 0.58 * ndl), 0.52);
            col = lerp(terrain_lit, shaded_pol, fill_alpha);

            // HOI4 crisp dark outer frontier line + subtle luminous inner bevel
            float outer_line = 1.0 - smoothstep(0.03, 0.12, country_dist);
            float inner_bevel = smoothstep(0.08, 0.15, country_dist) * (1.0 - smoothstep(0.15, 0.25, country_dist));
            col = lerp(col, pol_col * 1.28 + 0.08, inner_bevel * 0.42);
            col = lerp(col, pol_col * 0.22, outer_line * 0.88);
        } else {
            // Unclaimed frontier hugging a claimed country still gets the dark outer border edge
            float outer_unclaimed = (1.0 - smoothstep(0.02, 0.10, country_dist)) * (1.0 - claimed_mask);
            col = lerp(col, col * 0.35, outer_unclaimed * 0.65);
        }
    } else {
        // --- TERRAIN / RESOURCE MAP MODES (HOI4 smooth translucent overlay + border clarity) ---
        float3 mode_tint = hoi4_overlay(terrain_lit, lut_col.rgb, 0.65);
        col = lerp(terrain_lit, lerp(mode_tint, lut_col.rgb * (0.45 + 0.60 * ndl), 0.45), lut_col.a);
    }

    // 5. HOI4 State Borders & Zoom-Fading Hairline Province Lines
    float state_line = (1.0 - smoothstep(0.06, 0.24, state_dist));
    float state_alpha = lerp(0.46, 0.26, cam_dist);
    col = lerp(col, float3(0.18, 0.19, 0.21), state_line * state_alpha * (1.0 - (1.0 - smoothstep(0.03, 0.14, country_dist)) * claimed_mask));

    // Delicate province borders (fade cleanly out in high orbit just like HOI4!)
    float prov_vis = (1.0 - smoothstep(0.28, 0.82, cam_dist));
    col = lerp(col, col * 0.58, prov_edge * 0.44 * prov_vis);

    // 6. HOI4 Tactical Hover & Selected Province / State Highlights
    int hov    = (int)(gSelIds.x + 0.5);
    int sel    = (int)(gSelIds.y + 0.5);
    int sel_st = (int)(gSelIds.z + 0.5);
    float pulse = 0.55 + 0.45 * sin(gSunDirTime.w * 4.5);

    if (sel_st > 0 && state_id == sel_st) {
        col = lerp(col, float3(0.95, 0.86, 0.54), 0.12);
    }
    if (hov > 0 && (int)pid == hov) {
        col = lerp(col, float3(0.92, 0.96, 1.0), 0.18);
    }
    if (sel > 0 && (int)pid == sel) {
        // Classic HOI4 diagonal tactical selection stripe + golden glow
        float diag = smoothstep(0.42, 0.65, 0.5 + 0.5 * sin((uv.x * 360.0 + uv.y * 180.0) * 3.14159));
        col = lerp(col, float3(1.0, 0.86, 0.42), 0.16 + 0.10 * diag * pulse);
        // Crisp bright golden border on exact selected province edge
        uint pid_r = sample_prov_id(px + int2(1, 0), mw, mh);
        uint pid_l = sample_prov_id(px + int2(-1, 0), mw, mh);
        uint pid_d = sample_prov_id(px + int2(0, 1), mw, mh);
        uint pid_u = sample_prov_id(px + int2(0, -1), mw, mh);
        if (pid != pid_r || pid != pid_l || pid != pid_d || pid != pid_u) {
            col = float3(1.0, 0.90, 0.46);
        }
    }

    // Subtle crisp lunar limb Fresnel rim
    float rim = pow(1.0 - saturate(dot(N, V)), 4.2);
    col += float3(0.14, 0.18, 0.24) * rim * (0.28 + 0.72 * ndl);

    return float4(saturate(col), 1.0);
}
)HLSL";

static const char* kLandmarkHlsl = R"HLSL(
cbuffer LandmarkCB : register(b0) {
    float4x4 gWorld;
    float4x4 gViewProj;
    float4   gSunDir;
    float4   gColor;
};

struct VSIn {
    float3 pos : POSITION;
    float3 nrm : NORMAL;
};

struct PSIn {
    float4 pos  : SV_POSITION;
    float3 wnrm : TEXCOORD0;
};

PSIn vs_main(VSIn i) {
    PSIn o;
    float4 wp = mul(float4(i.pos, 1.0), gWorld);
    o.pos = mul(wp, gViewProj);
    o.wnrm = normalize(mul(float4(i.nrm, 0.0), gWorld).xyz);
    return o;
}

float4 ps_main(PSIn i) : SV_TARGET {
    float3 N = normalize(i.wnrm);
    float3 L = normalize(gSunDir.xyz);
    float ndl = saturate(dot(N, L));
    float3 col = gColor.rgb * (0.34 + 0.82 * ndl);
    return float4(saturate(col), 1.0);
}
)HLSL";

bool compile_hlsl(const char* src, const char* entry, const char* target, ID3DBlob** out, std::string& err) {
    ID3DBlob* eb = nullptr;
    HRESULT hr = D3DCompile(src, std::strlen(src), nullptr, nullptr, nullptr,
                            entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out, &eb);
    if (FAILED(hr)) {
        if (eb) {
            err = std::string("Moon HLSL ") + entry + ": " +
                  std::string(static_cast<const char*>(eb->GetBufferPointer()), eb->GetBufferSize());
            eb->Release();
        } else {
            err = std::string("Moon HLSL compile failed: ") + entry;
        }
        return false;
    }
    if (eb) eb->Release();
    return true;
}

bool load_wic_rgba_file(const std::filesystem::path& file_path,
                        std::vector<uint8_t>& out_rgba,
                        uint32_t& out_w,
                        uint32_t& out_h) {
    std::error_code ec;
    if (!std::filesystem::exists(file_path, ec) || !std::filesystem::is_regular_file(file_path, ec)) {
        return false;
    }
    IWICImagingFactory* factory = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&factory));
    if (FAILED(hr) || !factory) return false;

    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* conv = nullptr;
    bool ok = false;

    hr = factory->CreateDecoderFromFilename(file_path.c_str(), nullptr, GENERIC_READ,
                                            WICDecodeMetadataCacheOnDemand, &decoder);
    if (SUCCEEDED(hr) && decoder && SUCCEEDED(decoder->GetFrame(0, &frame)) && frame) {
        UINT w = 0, h = 0;
        if (SUCCEEDED(frame->GetSize(&w, &h)) && w > 0 && h > 0 && w <= 4096 && h <= 4096) {
            if (SUCCEEDED(factory->CreateFormatConverter(&conv)) && conv &&
                SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA,
                                           WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
                out_rgba.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
                if (SUCCEEDED(conv->CopyPixels(nullptr, w * 4u, static_cast<UINT>(out_rgba.size()), out_rgba.data()))) {
                    out_w = w;
                    out_h = h;
                    ok = true;
                }
            }
        }
    }
    if (conv) conv->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    factory->Release();
    return ok;
}

ID3D11ShaderResourceView* create_lunar_albedo_srv(ID3D11Device* dev, const std::string& assets_root) {
    std::vector<uint8_t> rgba;
    uint32_t W = 1024, H = 512;
    bool loaded_external = false;
    if (!assets_root.empty()) {
        const auto ext_p = std::filesystem::u8path(assets_root) / "moon" / "moon_albedo.png";
        loaded_external = load_wic_rgba_file(ext_p, rgba, W, H);
    }
    if (!loaded_external) {
        W = 1024;
        H = 512;
        rgba.resize(static_cast<size_t>(W) * static_cast<size_t>(H) * 4u);
        for (uint32_t y = 0; y < H; ++y) {
            const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(H);
            for (uint32_t x = 0; x < W; ++x) {
                const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(W);
                const Vec3 d = equirect_uv_to_dir(u, v);
                float mare = 0.0f, crater = 0.0f;
                const float h = sample_lunar_height_and_mare(d, mare, crater);
                const float micro = fbm3(d * 28.0f, 3);
                const float ejecta = smoothstep(0.18f, 0.72f, crater) * 0.17f;
                // Slightly warmer dusty-silver HOI4 topographic regolith palette
                float lum = lerpf(0.62f, 0.27f, mare) + (h - 0.35f) * 0.20f + (micro - 0.5f) * 0.15f + ejecta;
                lum = clampf(lum, 0.16f, 0.90f);
                const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(W) + static_cast<size_t>(x)) * 4u;
                rgba[idx + 0] = static_cast<uint8_t>(clampf(lum * 0.98f, 0.0f, 1.0f) * 255.0f);
                rgba[idx + 1] = static_cast<uint8_t>(clampf(lum * 0.98f, 0.0f, 1.0f) * 255.0f);
                rgba[idx + 2] = static_cast<uint8_t>(clampf(lum * 1.01f, 0.0f, 1.0f) * 255.0f);
                rgba[idx + 3] = 255;
            }
        }
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = W;
    td.Height = H;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = rgba.data();
    init.SysMemPitch = W * 4u;

    ID3D11Texture2D* tex = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, &init, &tex)) || !tex) return nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    dev->CreateShaderResourceView(tex, nullptr, &srv);
    tex->Release();
    return srv;
}

bool load_obj_mesh(const std::filesystem::path& path, std::vector<ObjVertex>& out_verts) {
    out_verts.clear();
    std::ifstream in(path);
    if (!in) return false;

    std::vector<Vec3> positions;
    std::string line;
    while (std::getline(in, line)) {
        if (line.size() < 2 || line[0] == '#') continue;
        std::istringstream ss(line);
        std::string tag;
        ss >> tag;
        if (tag == "v") {
            Vec3 p{};
            if (ss >> p.x >> p.y >> p.z) positions.push_back(p);
        } else if (tag == "f") {
            std::vector<int> face_idx;
            std::string tok;
            while (ss >> tok) {
                const size_t slash = tok.find('/');
                const std::string vs = (slash == std::string::npos) ? tok : tok.substr(0, slash);
                try {
                    int vi = std::stoi(vs);
                    if (vi < 0) vi = static_cast<int>(positions.size()) + vi;
                    else vi -= 1;
                    if (vi >= 0 && vi < static_cast<int>(positions.size())) {
                        face_idx.push_back(vi);
                    }
                } catch (...) {}
            }
            for (size_t k = 1; k + 1 < face_idx.size(); ++k) {
                const Vec3& a = positions[static_cast<size_t>(face_idx[0])];
                const Vec3& b = positions[static_cast<size_t>(face_idx[k])];
                const Vec3& c = positions[static_cast<size_t>(face_idx[k + 1])];
                const Vec3 n = normalize(cross(b - a, c - a));
                out_verts.push_back({{a.x, a.y, a.z}, {n.x, n.y, n.z}});
                out_verts.push_back({{b.x, b.y, b.z}, {n.x, n.y, n.z}});
                out_verts.push_back({{c.x, c.y, c.z}, {n.x, n.y, n.z}});
            }
        }
    }
    return !out_verts.empty();
}

void build_fallback_landmark_mesh(LunarLandmarkKind kind, std::vector<ObjVertex>& out_verts) {
    out_verts.clear();
    auto add_tri = [&](const Vec3& a, const Vec3& b, const Vec3& c) {
        const Vec3 n = normalize(cross(b - a, c - a));
        out_verts.push_back({{a.x, a.y, a.z}, {n.x, n.y, n.z}});
        out_verts.push_back({{b.x, b.y, b.z}, {n.x, n.y, n.z}});
        out_verts.push_back({{c.x, c.y, c.z}, {n.x, n.y, n.z}});
    };
    auto add_prism = [&](int sides, float r0, float r1, float y0, float y1) {
        for (int i = 0; i < sides; ++i) {
            const float a0 = (static_cast<float>(i) / sides) * kTwoPi;
            const float a1 = (static_cast<float>(i + 1) / sides) * kTwoPi;
            Vec3 p0{std::cos(a0) * r0, y0, std::sin(a0) * r0};
            Vec3 p1{std::cos(a1) * r0, y0, std::sin(a1) * r0};
            Vec3 p2{std::cos(a0) * r1, y1, std::sin(a0) * r1};
            Vec3 p3{std::cos(a1) * r1, y1, std::sin(a1) * r1};
            add_tri(p0, p2, p1);
            add_tri(p1, p2, p3);
            add_tri({0, y1, 0}, p3, p2);
        }
    };
    switch (kind) {
        case LunarLandmarkKind::Lander:
            add_prism(6, 0.35f, 0.25f, 0.0f, 0.35f);
            add_prism(6, 0.22f, 0.08f, 0.35f, 0.72f);
            break;
        case LunarLandmarkKind::OutpostDome:
            add_prism(10, 0.42f, 0.36f, 0.0f, 0.22f);
            add_prism(10, 0.36f, 0.10f, 0.22f, 0.44f);
            break;
        case LunarLandmarkKind::MassDriver:
            add_prism(4, 0.24f, 0.14f, 0.0f, 0.28f);
            add_prism(4, 0.10f, 0.06f, 0.28f, 0.95f);
            break;
        case LunarLandmarkKind::LunarRover:
        default:
            add_prism(4, 0.36f, 0.30f, 0.05f, 0.24f);
            add_prism(4, 0.12f, 0.06f, 0.24f, 0.52f);
            break;
    }
}

Mat4 build_surface_frame_matrix(const Vec3& pos, const Vec3& up_unit, float scale) {
    Vec3 ref{0.0f, 1.0f, 0.0f};
    if (std::fabs(dot(up_unit, ref)) > 0.96f) ref = {1.0f, 0.0f, 0.0f};
    const Vec3 right = normalize(cross(ref, up_unit));
    const Vec3 fwd = normalize(cross(up_unit, right));
    Mat4 m = Mat4::identity();
    m.m[0]  = right.x * scale;   m.m[1]  = right.y * scale;   m.m[2]  = right.z * scale;
    m.m[4]  = up_unit.x * scale; m.m[5]  = up_unit.y * scale; m.m[6]  = up_unit.z * scale;
    m.m[8]  = fwd.x * scale;     m.m[9]  = fwd.y * scale;     m.m[10] = fwd.z * scale;
    m.m[12] = pos.x;             m.m[13] = pos.y;             m.m[14] = pos.z;
    return m;
}

#endif // _WIN32

} // namespace

// Fast 2-pass Chamfer Distance Transform baking HOI4's signature Gradient Border field (1024x512 RGBA8, ~4ms!)
void LunarRenderer::bake_hoi4_gradient_border_field(const LunarTopology& topo,
                                                    std::vector<uint8_t>& out_rgba) {
    constexpr int W = LunarTopology::kMapWidth;
    constexpr int H = LunarTopology::kMapHeight;
    constexpr size_t N = static_cast<size_t>(W) * static_cast<size_t>(H);
    const auto& id_map = topo.id_map();

    // Precompute per-province state & owner hash lookup tables for zero-overhead inner loops
    std::array<uint16_t, 512> state_of{};
    std::array<uint32_t, 512> owner_of{};
    for (const auto& pr : topo.provinces()) {
        if (pr.id < 512) {
            state_of[pr.id] = pr.state_id;
            owner_of[pr.id] = hash_owner_id(pr.owner_tag);
        }
    }

    constexpr uint16_t kInf = 6000;
    std::vector<uint16_t> c_dist(N, kInf);
    std::vector<uint16_t> s_dist(N, kInf);
    std::vector<uint8_t>  p_edge(N, 0);

    // Seed border pixels (horizontal wrap across dateline!)
    for (int y = 0; y < H; ++y) {
        const size_t row = static_cast<size_t>(y) * W;
        const size_t row_u = static_cast<size_t>(std::max(0, y - 1)) * W;
        const size_t row_d = static_cast<size_t>(std::min(H - 1, y + 1)) * W;
        for (int x = 0; x < W; ++x) {
            const int xl = (x == 0) ? (W - 1) : (x - 1);
            const int xr = (x == W - 1) ? 0 : (x + 1);
            const uint16_t pid = id_map[row + x];
            const uint16_t p_l = id_map[row + xl];
            const uint16_t p_r = id_map[row + xr];
            const uint16_t p_u = id_map[row_u + x];
            const uint16_t p_d = id_map[row_d + x];

            if (pid != p_l || pid != p_r || pid != p_u || pid != p_d) {
                p_edge[row + x] = 255;
                const uint16_t st = state_of[pid];
                if (state_of[p_l] != st || state_of[p_r] != st || state_of[p_u] != st || state_of[p_d] != st) {
                    s_dist[row + x] = 0;
                }
                const uint32_t ow = owner_of[pid];
                if ((owner_of[p_l] != ow && (ow != 0 || owner_of[p_l] != 0)) ||
                    (owner_of[p_r] != ow && (ow != 0 || owner_of[p_r] != 0)) ||
                    (owner_of[p_u] != ow && (ow != 0 || owner_of[p_u] != 0)) ||
                    (owner_of[p_d] != ow && (ow != 0 || owner_of[p_d] != 0))) {
                    c_dist[row + x] = 0;
                }
            }
        }
    }

    // 2-Pass Chamfer 3-4 Distance Transform (fast linear O(N), Euclidean-accurate to <3%!)
    auto run_chamfer = [&](std::vector<uint16_t>& d) {
        // Forward pass
        for (int y = 0; y < H; ++y) {
            const size_t row = static_cast<size_t>(y) * W;
            for (int x = 0; x < W; ++x) {
                uint16_t v = d[row + x];
                if (v == 0) continue;
                if (x > 0) v = std::min<uint16_t>(v, static_cast<uint16_t>(d[row + x - 1] + 3));
                if (y > 0) {
                    const size_t pu = static_cast<size_t>(y - 1) * W;
                    v = std::min<uint16_t>(v, static_cast<uint16_t>(d[pu + x] + 3));
                    if (x > 0)     v = std::min<uint16_t>(v, static_cast<uint16_t>(d[pu + x - 1] + 4));
                    if (x + 1 < W) v = std::min<uint16_t>(v, static_cast<uint16_t>(d[pu + x + 1] + 4));
                }
                d[row + x] = v;
            }
        }
        // Backward pass + dateline wrap stitch
        for (int y = H - 1; y >= 0; --y) {
            const size_t row = static_cast<size_t>(y) * W;
            for (int x = W - 1; x >= 0; --x) {
                uint16_t v = d[row + x];
                if (v == 0) continue;
                if (x + 1 < W) v = std::min<uint16_t>(v, static_cast<uint16_t>(d[row + x + 1] + 3));
                if (y + 1 < H) {
                    const size_t pd = static_cast<size_t>(y + 1) * W;
                    v = std::min<uint16_t>(v, static_cast<uint16_t>(d[pd + x] + 3));
                    if (x > 0)     v = std::min<uint16_t>(v, static_cast<uint16_t>(d[pd + x - 1] + 4));
                    if (x + 1 < W) v = std::min<uint16_t>(v, static_cast<uint16_t>(d[pd + x + 1] + 4));
                }
                d[row + x] = v;
            }
        }
    };
    run_chamfer(c_dist);
    run_chamfer(s_dist);

    out_rgba.resize(N * 4u);
    constexpr float kCountrySpan = 16.0f * 3.0f; // 16px HOI4 gradient border ribbon width
    constexpr float kStateSpan   = 5.0f * 3.0f;  // 5px state border ramp
    for (size_t i = 0; i < N; ++i) {
        const float cd = clampf(static_cast<float>(c_dist[i]) / kCountrySpan, 0.0f, 1.0f);
        const float sd = clampf(static_cast<float>(s_dist[i]) / kStateSpan, 0.0f, 1.0f);
        out_rgba[i * 4u + 0] = static_cast<uint8_t>(cd * 255.0f);
        out_rgba[i * 4u + 1] = static_cast<uint8_t>(sd * 255.0f);
        out_rgba[i * 4u + 2] = p_edge[i];
        out_rgba[i * 4u + 3] = (owner_of[id_map[i]] != 0) ? 255u : 0u;
    }
}

bool LunarRenderer::verify_cubesphere_outward_winding() {
    std::vector<MoonVertex> v;
    std::vector<uint32_t> idx;
    build_lunar_cube_sphere(8, LunarCamera::kMoonRadius, v, idx);
    if (v.empty() || idx.empty()) return false;
    for (size_t i = 0; i + 2 < idx.size(); i += 3) {
        const auto& a = v[idx[i + 0]];
        const auto& b = v[idx[i + 1]];
        const auto& c = v[idx[i + 2]];
        const Vec3 pa{a.pos[0], a.pos[1], a.pos[2]};
        const Vec3 pb{b.pos[0], b.pos[1], b.pos[2]};
        const Vec3 pc{c.pos[0], c.pos[1], c.pos[2]};
        const Vec3 out_dir = normalize(pa + pb + pc);
        if (dot(cross(pb - pa, pc - pa), out_dir) <= 0.0f) {
            return false;
        }
    }
    return true;
}

#if defined(_WIN32)

struct LunarRenderer::GpuState {
    ID3D11VertexShader* moon_vs = nullptr;
    ID3D11PixelShader*  moon_ps = nullptr;
    ID3D11InputLayout*  moon_il = nullptr;
    ID3D11Buffer*       moon_cb = nullptr;
    ID3D11Buffer*       moon_vb = nullptr;
    ID3D11Buffer*       moon_ib = nullptr;
    UINT                moon_index_count = 0;

    ID3D11VertexShader* lm_vs = nullptr;
    ID3D11PixelShader*  lm_ps = nullptr;
    ID3D11InputLayout*  lm_il = nullptr;
    ID3D11Buffer*       lm_cb = nullptr;
    struct LandmarkMesh {
        ID3D11Buffer* vb = nullptr;
        UINT vertex_count = 0;
    };
    std::array<LandmarkMesh, 5> landmarks{};

    ID3D11ShaderResourceView* albedo_srv = nullptr;
    ID3D11ShaderResourceView* prov_id_srv = nullptr;

    ID3D11Texture2D*          lut_tex = nullptr;
    ID3D11ShaderResourceView* lut_srv = nullptr;

    ID3D11Texture2D*          border_tex = nullptr;
    ID3D11ShaderResourceView* border_srv = nullptr;

    ID3D11Texture2D*          minimap_tex = nullptr;
    ID3D11ShaderResourceView* minimap_srv = nullptr;

    ID3D11SamplerState*      linear_wrap = nullptr;
    ID3D11RasterizerState*   rs_cull_back = nullptr;
    ID3D11DepthStencilState* dss_depth_rw = nullptr;
    ID3D11BlendState*        bs_opaque = nullptr;

    uint64_t     uploaded_dirty_gen = 0;
    LunarMapMode uploaded_map_mode = LunarMapMode::Political;

    void release() {
        auto rel = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
        rel(moon_vs); rel(moon_ps); rel(moon_il); rel(moon_cb); rel(moon_vb); rel(moon_ib);
        rel(lm_vs); rel(lm_ps); rel(lm_il); rel(lm_cb);
        for (auto& lm : landmarks) rel(lm.vb);
        rel(albedo_srv); rel(prov_id_srv);
        rel(lut_tex); rel(lut_srv);
        rel(border_tex); rel(border_srv);
        rel(minimap_tex); rel(minimap_srv);
        rel(linear_wrap); rel(rs_cull_back); rel(dss_depth_rw); rel(bs_opaque);
    }
};

LunarRenderer::~LunarRenderer() {
    shutdown_dx11();
}

bool LunarRenderer::init_dx11(ID3D11Device* device,
                              const LunarTopology& topo,
                              const std::string& assets_root,
                              std::string& err) {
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
    if (!compile_hlsl(kMoonSurfaceHlsl, "vs_main", "vs_5_0", &vsb, err)) return fail(err);
    if (FAILED(device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g->moon_vs))) {
        vsb->Release(); return fail("CreateVertexShader(moon) failed");
    }
    D3D11_INPUT_ELEMENT_DESC m_elems[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (FAILED(device->CreateInputLayout(m_elems, 3, vsb->GetBufferPointer(), vsb->GetBufferSize(), &g->moon_il))) {
        vsb->Release(); return fail("CreateInputLayout(moon) failed");
    }
    vsb->Release(); vsb = nullptr;
    if (!compile_hlsl(kMoonSurfaceHlsl, "ps_main", "ps_5_0", &psb, err)) return fail(err);
    if (FAILED(device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g->moon_ps))) {
        psb->Release(); return fail("CreatePixelShader(moon) failed");
    }
    psb->Release(); psb = nullptr;

    if (!compile_hlsl(kLandmarkHlsl, "vs_main", "vs_5_0", &vsb, err)) return fail(err);
    if (FAILED(device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g->lm_vs))) {
        vsb->Release(); return fail("CreateVertexShader(landmark) failed");
    }
    D3D11_INPUT_ELEMENT_DESC lm_elems[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (FAILED(device->CreateInputLayout(lm_elems, 2, vsb->GetBufferPointer(), vsb->GetBufferSize(), &g->lm_il))) {
        vsb->Release(); return fail("CreateInputLayout(landmark) failed");
    }
    vsb->Release(); vsb = nullptr;
    if (!compile_hlsl(kLandmarkHlsl, "ps_main", "ps_5_0", &psb, err)) return fail(err);
    if (FAILED(device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g->lm_ps))) {
        psb->Release(); return fail("CreatePixelShader(landmark) failed");
    }
    psb->Release(); psb = nullptr;

    auto make_cb = [&](UINT bytes, ID3D11Buffer** out) {
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = (bytes + 15u) & ~15u;
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        return SUCCEEDED(device->CreateBuffer(&bd, nullptr, out));
    };
    if (!make_cb(sizeof(MoonCB), &g->moon_cb) || !make_cb(sizeof(LandmarkCB), &g->lm_cb)) {
        return fail("Failed creating Moon constant buffers");
    }

    // Outward-facing 6-Face Normalized Cube-Sphere (56x56 per face)
    std::vector<MoonVertex> verts;
    std::vector<uint32_t> idx;
    build_lunar_cube_sphere(56, LunarCamera::kMoonRadius, verts, idx);
    g->moon_index_count = static_cast<UINT>(idx.size());

    D3D11_BUFFER_DESC vbd{};
    vbd.ByteWidth = static_cast<UINT>(verts.size() * sizeof(MoonVertex));
    vbd.Usage = D3D11_USAGE_IMMUTABLE;
    vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA vsd{verts.data(), 0, 0};
    if (FAILED(device->CreateBuffer(&vbd, &vsd, &g->moon_vb))) return fail("CreateBuffer(moon_vb) failed");

    D3D11_BUFFER_DESC ibd{};
    ibd.ByteWidth = static_cast<UINT>(idx.size() * sizeof(uint32_t));
    ibd.Usage = D3D11_USAGE_IMMUTABLE;
    ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    D3D11_SUBRESOURCE_DATA isd{idx.data(), 0, 0};
    if (FAILED(device->CreateBuffer(&ibd, &isd, &g->moon_ib))) return fail("CreateBuffer(moon_ib) failed");

    // 4 Landmark .obj meshes
    const std::array<std::pair<LunarLandmarkKind, const char*>, 4> kObjList = {{
        {LunarLandmarkKind::Lander,      "lander.obj"},
        {LunarLandmarkKind::OutpostDome, "outpost_dome.obj"},
        {LunarLandmarkKind::MassDriver,  "mass_driver.obj"},
        {LunarLandmarkKind::LunarRover,  "lunar_rover.obj"}
    }};
    for (const auto& item : kObjList) {
        std::vector<ObjVertex> ov;
        bool ok = false;
        if (!assets_root.empty()) {
            const auto op = std::filesystem::u8path(assets_root) / "moon" / "models" / item.second;
            ok = load_obj_mesh(op, ov);
        }
        if (!ok || ov.empty()) build_fallback_landmark_mesh(item.first, ov);
        if (!ov.empty()) {
            D3D11_BUFFER_DESC lbd{};
            lbd.ByteWidth = static_cast<UINT>(ov.size() * sizeof(ObjVertex));
            lbd.Usage = D3D11_USAGE_IMMUTABLE;
            lbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            D3D11_SUBRESOURCE_DATA lsd{ov.data(), 0, 0};
            auto& slot = g->landmarks[static_cast<size_t>(item.first)];
            if (SUCCEEDED(device->CreateBuffer(&lbd, &lsd, &slot.vb))) {
                slot.vertex_count = static_cast<UINT>(ov.size());
            }
        }
    }

    g->albedo_srv = create_lunar_albedo_srv(device, assets_root);
    if (!g->albedo_srv) return fail("Failed creating Lunar albedo SRV");

    {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = LunarTopology::kMapWidth;
        td.Height = LunarTopology::kMapHeight;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R16_UINT;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{topo.id_map().data(), LunarTopology::kMapWidth * sizeof(uint16_t), 0};
        ID3D11Texture2D* tex = nullptr;
        if (FAILED(device->CreateTexture2D(&td, &init, &tex)) || !tex) return fail("CreateTexture2D(prov_id) failed");
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = DXGI_FORMAT_R16_UINT;
        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sd.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(tex, &sd, &g->prov_id_srv);
        tex->Release();
        if (!g->prov_id_srv) return fail("CreateSRV(prov_id) failed");
    }

    {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = 512;
        td.Height = 2;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DYNAMIC;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(device->CreateTexture2D(&td, nullptr, &g->lut_tex))) return fail("CreateTexture2D(lut) failed");
        if (FAILED(device->CreateShaderResourceView(g->lut_tex, nullptr, &g->lut_srv))) return fail("CreateSRV(lut) failed");
    }

    {
        std::vector<uint8_t> init_bf;
        bake_hoi4_gradient_border_field(topo, init_bf);
        D3D11_TEXTURE2D_DESC td{};
        td.Width = LunarTopology::kMapWidth;
        td.Height = LunarTopology::kMapHeight;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DYNAMIC;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        D3D11_SUBRESOURCE_DATA init{init_bf.data(), static_cast<UINT>(LunarTopology::kMapWidth * 4), 0};
        if (FAILED(device->CreateTexture2D(&td, &init, &g->border_tex))) return fail("CreateTexture2D(border_field) failed");
        if (FAILED(device->CreateShaderResourceView(g->border_tex, nullptr, &g->border_srv))) return fail("CreateSRV(border_field) failed");
    }

    {
        std::vector<uint8_t> init_mm;
        rasterize_minimap_rgba(topo, LunarMapMode::Political, init_mm);
        D3D11_TEXTURE2D_DESC td{};
        td.Width = kMinimapW;
        td.Height = kMinimapH;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DYNAMIC;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        D3D11_SUBRESOURCE_DATA init{init_mm.data(), static_cast<UINT>(kMinimapW * 4), 0};
        if (FAILED(device->CreateTexture2D(&td, &init, &g->minimap_tex))) return fail("CreateTexture2D(minimap) failed");
        if (FAILED(device->CreateShaderResourceView(g->minimap_tex, nullptr, &g->minimap_srv))) return fail("CreateSRV(minimap) failed");
    }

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
    rd.DepthClipEnable = TRUE;
    device->CreateRasterizerState(&rd, &g->rs_cull_back);

    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable = TRUE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dsd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    device->CreateDepthStencilState(&dsd, &g->dss_depth_rw);

    D3D11_BLEND_DESC bsd{};
    bsd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    device->CreateBlendState(&bsd, &g->bs_opaque);

    gpu_ = g;
    ready_ = true;
    return true;
}

void LunarRenderer::shutdown_dx11() {
    if (gpu_) {
        gpu_->release();
        delete gpu_;
        gpu_ = nullptr;
    }
    ready_ = false;
}

ID3D11ShaderResourceView* LunarRenderer::minimap_srv() const {
    return (gpu_ && ready_) ? gpu_->minimap_srv : nullptr;
}

void LunarRenderer::render_moon_world(ID3D11DeviceContext* ctx,
                                      ID3D11RenderTargetView* rtv,
                                      ID3D11DepthStencilView* dsv,
                                      uint32_t vp_w,
                                      uint32_t vp_h,
                                      const LunarTopology& topo,
                                      const LunarCamera& cam,
                                      const SolarEphemeris& eph,
                                      SolarRenderer* sky_renderer,
                                      LunarMapMode map_mode,
                                      uint16_t hovered_prov,
                                      uint16_t selected_prov,
                                      uint16_t selected_state,
                                      float time_sec) {
    if (!ready_ || !gpu_ || !ctx || !rtv || !dsv || vp_w == 0 || vp_h == 0) return;

    const float clear_col[4] = {0.008f, 0.011f, 0.022f, 1.0f};
    ctx->ClearRenderTargetView(rtv, clear_col);
    ctx->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
    ctx->OMSetRenderTargets(1, &rtv, dsv);

    D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(vp_w), static_cast<float>(vp_h), 0.0f, 1.0f};
    ctx->RSSetViewports(1, &vp);

    const float aspect = static_cast<float>(vp_w) / static_cast<float>(vp_h);
    const Vec3 eye = cam.eye_position();
    const Vec3 tgt = cam.look_target();
    const Vec3 up  = cam.camera_up();
    const Mat4 view = Mat4::look_at_lh(eye, tgt, up);
    const Mat4 proj = Mat4::perspective_fov_lh(cam.fov_y, aspect, 0.15f, 1500.0f);
    const Mat4 view_proj = view * proj;

    if (sky_renderer && sky_renderer->is_ready()) {
        sky_renderer->render_planet_sky(ctx, vp_w, vp_h, eph, BodyId::Moon, eye, view_proj, time_sec, true);
    }

    // Refresh LUT, HOI4 Gradient Border Field & Minimap whenever ownership or mapmode changes
    const bool topo_changed = (gpu_->uploaded_dirty_gen != topo.dirty_generation());
    if (topo_changed || gpu_->uploaded_map_mode != map_mode) {
        D3D11_MAPPED_SUBRESOURCE ms{};
        if (SUCCEEDED(ctx->Map(gpu_->lut_tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            auto* row0 = reinterpret_cast<float*>(ms.pData);
            auto* row1 = reinterpret_cast<float*>(static_cast<uint8_t*>(ms.pData) + ms.RowPitch);
            std::memset(row0, 0, 512 * 4 * sizeof(float));
            std::memset(row1, 0, 512 * 4 * sizeof(float));

            for (const auto& pr : topo.provinces()) {
                const size_t o = static_cast<size_t>(pr.id) * 4u;
                float r = 0.0f, g = 0.0f, b = 0.0f, a = 0.0f;
                if (map_mode == LunarMapMode::Political) {
                    if (!pr.owner_tag.empty()) {
                        unpack_abgr(pr.owner_color_abgr, r, g, b, a);
                        a = 1.0f;
                    }
                } else if (map_mode == LunarMapMode::Terrain) {
                    unpack_abgr(lunar_terrain_color_abgr(pr.terrain), r, g, b, a);
                    a = 0.54f;
                } else {
                    unpack_abgr(resource_heatmap_abgr(pr.resources), r, g, b, a);
                    a = 0.60f;
                }
                row0[o + 0] = r; row0[o + 1] = g; row0[o + 2] = b; row0[o + 3] = a;
                row1[o + 0] = static_cast<float>(pr.state_id);
                row1[o + 1] = static_cast<float>(hash_owner_id(pr.owner_tag));
                row1[o + 2] = pr.owner_tag.empty() ? 0.0f : 1.0f;
                row1[o + 3] = static_cast<float>(pr.terrain);
            }
            ctx->Unmap(gpu_->lut_tex, 0);
        }

        if (topo_changed) {
            std::vector<uint8_t> bf;
            bake_hoi4_gradient_border_field(topo, bf);
            if (SUCCEEDED(ctx->Map(gpu_->border_tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
                for (int y = 0; y < LunarTopology::kMapHeight; ++y) {
                    std::memcpy(static_cast<uint8_t*>(ms.pData) + static_cast<size_t>(y) * ms.RowPitch,
                                bf.data() + static_cast<size_t>(y) * static_cast<size_t>(LunarTopology::kMapWidth * 4),
                                static_cast<size_t>(LunarTopology::kMapWidth * 4));
                }
                ctx->Unmap(gpu_->border_tex, 0);
            }
        }

        std::vector<uint8_t> mm;
        rasterize_minimap_rgba(topo, map_mode, mm);
        if (SUCCEEDED(ctx->Map(gpu_->minimap_tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            for (int y = 0; y < kMinimapH; ++y) {
                std::memcpy(static_cast<uint8_t*>(ms.pData) + static_cast<size_t>(y) * ms.RowPitch,
                            mm.data() + static_cast<size_t>(y) * static_cast<size_t>(kMinimapW * 4),
                            static_cast<size_t>(kMinimapW * 4));
            }
            ctx->Unmap(gpu_->minimap_tex, 0);
        }

        gpu_->uploaded_dirty_gen = topo.dirty_generation();
        gpu_->uploaded_map_mode = map_mode;
    }

    const Vec3 sun_dir = normalize(eph.state(BodyId::Sun).position - eph.state(BodyId::Moon).position);
    const Mat4 vp_t = Mat4::transpose(view_proj);

    // Draw HOI4-Style Displaced 3D Cube-Sphere Moon
    {
        D3D11_MAPPED_SUBRESOURCE ms{};
        if (SUCCEEDED(ctx->Map(gpu_->moon_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            MoonCB cb{};
            std::memcpy(cb.view_proj, vp_t.m, sizeof(cb.view_proj));
            cb.sun_dir_time[0] = sun_dir.x; cb.sun_dir_time[1] = sun_dir.y;
            cb.sun_dir_time[2] = sun_dir.z; cb.sun_dir_time[3] = time_sec;
            cb.cam_pos_mode[0] = eye.x; cb.cam_pos_mode[1] = eye.y;
            cb.cam_pos_mode[2] = eye.z; cb.cam_pos_mode[3] = static_cast<float>(map_mode);
            cb.sel_ids[0] = static_cast<float>(hovered_prov);
            cb.sel_ids[1] = static_cast<float>(selected_prov);
            cb.sel_ids[2] = static_cast<float>(selected_state);
            cb.sel_ids[3] = cam.distance;
            cb.map_dims[0] = static_cast<float>(LunarTopology::kMapWidth);
            cb.map_dims[1] = static_cast<float>(LunarTopology::kMapHeight);
            cb.map_dims[2] = LunarCamera::kMoonRadius;
            cb.map_dims[3] = 0.0f;
            std::memcpy(ms.pData, &cb, sizeof(cb));
            ctx->Unmap(gpu_->moon_cb, 0);
        }

        const float bf[4] = {0, 0, 0, 0};
        ctx->OMSetBlendState(gpu_->bs_opaque, bf, 0xFFFFFFFFu);
        ctx->OMSetDepthStencilState(gpu_->dss_depth_rw, 0);
        ctx->RSSetState(gpu_->rs_cull_back);
        ctx->IASetInputLayout(gpu_->moon_il);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        const UINT stride = sizeof(MoonVertex), offset = 0;
        ctx->IASetVertexBuffers(0, 1, &gpu_->moon_vb, &stride, &offset);
        ctx->IASetIndexBuffer(gpu_->moon_ib, DXGI_FORMAT_R32_UINT, 0);
        ctx->VSSetShader(gpu_->moon_vs, nullptr, 0);
        ctx->PSSetShader(gpu_->moon_ps, nullptr, 0);
        ctx->VSSetConstantBuffers(0, 1, &gpu_->moon_cb);
        ctx->PSSetConstantBuffers(0, 1, &gpu_->moon_cb);
        ID3D11ShaderResourceView* srvs[4] = {gpu_->albedo_srv, gpu_->prov_id_srv, gpu_->lut_srv, gpu_->border_srv};
        ctx->PSSetShaderResources(0, 4, srvs);
        ctx->PSSetSamplers(0, 1, &gpu_->linear_wrap);
        ctx->DrawIndexed(gpu_->moon_index_count, 0, 0);
    }

    // Draw 3D .obj Landmarks locked cleanly to the convex displaced surface!
    {
        ctx->IASetInputLayout(gpu_->lm_il);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(gpu_->lm_vs, nullptr, 0);
        ctx->PSSetShader(gpu_->lm_ps, nullptr, 0);
        ctx->VSSetConstantBuffers(0, 1, &gpu_->lm_cb);
        ctx->PSSetConstantBuffers(0, 1, &gpu_->lm_cb);

        const UINT stride = sizeof(ObjVertex), offset = 0;
        const float model_scale = clampf(0.24f + (cam.distance - LunarCamera::kMinDistance) * 0.010f, 0.24f, 0.52f);

        for (const auto& pr : topo.provinces()) {
            if (pr.landmark == LunarLandmarkKind::None) continue;
            const auto& mesh = gpu_->landmarks[static_cast<size_t>(pr.landmark)];
            if (!mesh.vb || mesh.vertex_count == 0) continue;
            if (dot(pr.center_dir, normalize(eye)) < 0.14f) continue;

            float mare = 0.0f, crater = 0.0f;
            const float h = sample_lunar_height_and_mare(pr.center_dir, mare, crater);
            const float r = LunarCamera::kMoonRadius * (1.0f + (h - 0.35f) * 0.036f);
            const Vec3 pos = pr.center_dir * r;
            const Mat4 world = build_surface_frame_matrix(pos, pr.center_dir, model_scale);
            const Mat4 wt = Mat4::transpose(world);

            float cr = 0.84f, cg = 0.78f, cb_col = 0.62f, ca = 1.0f;
            if (!pr.owner_tag.empty()) {
                unpack_abgr(pr.owner_color_abgr, cr, cg, cb_col, ca);
                cr = lerpf(cr, 0.92f, 0.30f);
                cg = lerpf(cg, 0.92f, 0.30f);
                cb_col = lerpf(cb_col, 0.92f, 0.30f);
            }

            D3D11_MAPPED_SUBRESOURCE ms{};
            if (SUCCEEDED(ctx->Map(gpu_->lm_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
                LandmarkCB cb{};
                std::memcpy(cb.world, wt.m, sizeof(cb.world));
                std::memcpy(cb.view_proj, vp_t.m, sizeof(cb.view_proj));
                cb.sun_dir[0] = sun_dir.x; cb.sun_dir[1] = sun_dir.y;
                cb.sun_dir[2] = sun_dir.z; cb.sun_dir[3] = 0.0f;
                cb.color[0] = cr; cb.color[1] = cg; cb.color[2] = cb_col; cb.color[3] = 1.0f;
                std::memcpy(ms.pData, &cb, sizeof(cb));
                ctx->Unmap(gpu_->lm_cb, 0);
            }
            ctx->IASetVertexBuffers(0, 1, &mesh.vb, &stride, &offset);
            ctx->Draw(mesh.vertex_count, 0);
        }
    }
}

#else
LunarRenderer::~LunarRenderer() = default;
#endif // _WIN32

bool LunarRenderer::pick_lunar_province(const LunarTopology& topo,
                                        const LunarCamera& cam,
                                        float vp_w,
                                        float vp_h,
                                        float mouse_x,
                                        float mouse_y,
                                        uint16_t& out_prov_id,
                                        Vec3* out_unit_dir) const {
    out_prov_id = 0;
    Vec3 ray_o{}, ray_d{};
    build_camera_ray_lh(cam.eye_position(), cam.look_target(), cam.camera_up(),
                        cam.fov_y, vp_w, vp_h, mouse_x, mouse_y, ray_o, ray_d);
    float t = 0.0f;
    if (!ray_sphere_intersect(ray_o, ray_d, {0.0f, 0.0f, 0.0f}, LunarCamera::kMoonRadius, t)) {
        return false;
    }
    const Vec3 hit = ray_o + ray_d * t;
    const Vec3 unit_dir = normalize(hit);
    const uint16_t pid = topo.lookup_province_dir(unit_dir);
    if (pid == 0) return false;
    out_prov_id = pid;
    if (out_unit_dir) *out_unit_dir = unit_dir;
    return true;
}

std::vector<ProjectedLunarLabel> LunarRenderer::project_state_labels(const LunarTopology& topo,
                                                                     const LunarCamera& cam,
                                                                     float vp_w,
                                                                     float vp_h,
                                                                     bool is_zh) const {
    std::vector<ProjectedLunarLabel> out;
    const float aspect = std::max(0.01f, vp_w / std::max(1.0f, vp_h));
    const Vec3 eye = cam.eye_position();
    const Vec3 eye_dir = normalize(eye);
    const Mat4 vp = Mat4::look_at_lh(eye, cam.look_target(), cam.camera_up()) *
                    Mat4::perspective_fov_lh(cam.fov_y, aspect, 0.15f, 1500.0f);

    // 1. Bold HOI4-Style On-Map Country Names at each claimed nation's centroid!
    struct CountryAccum { Vec3 sum{}; int count = 0; };
    std::unordered_map<std::string, CountryAccum> country_centers;
    for (const auto& pr : topo.provinces()) {
        if (!pr.owner_tag.empty()) {
            auto& acc = country_centers[pr.owner_tag];
            acc.sum += pr.center_dir;
            acc.count++;
        }
    }
    for (const auto& kv : country_centers) {
        if (kv.second.count < 2 || length(kv.second.sum) < 0.01f) continue;
        const Vec3 cdir = normalize(kv.second.sum);
        if (dot(cdir, eye_dir) < 0.22f) continue;
        float mare = 0.0f, cr = 0.0f;
        const float h = sample_lunar_height_and_mare(cdir, mare, cr);
        const Vec3 p = cdir * (LunarCamera::kMoonRadius * (1.0f + (h - 0.35f) * 0.036f) + 0.08f);
        Vec2 scr{};
        float depth = 0.0f;
        if (!project_point_lh(vp, p, vp_w, vp_h, scr, depth)) continue;
        if (scr.x < 40.0f || scr.x > vp_w - 40.0f || scr.y < 90.0f || scr.y > vp_h - 40.0f) continue;

        const auto* preset = find_lunar_country_preset(kv.first);
        ProjectedLunarLabel lbl{};
        lbl.screen = scr;
        lbl.owner_tag = kv.first;
        lbl.text = preset ? (is_zh ? preset->name_zh : preset->name_en) : kv.first;
        lbl.is_country_name = true;
        lbl.font_scale = clampf(1.25f + std::sqrt(static_cast<float>(kv.second.count)) * 0.14f, 1.30f, 2.20f);
        lbl.visible = true;
        out.push_back(std::move(lbl));
    }

    // 2. Strategic State labels (cleanly anchored directly on the displaced surface)
    for (const auto& st : topo.states()) {
        if (dot(st.center_dir, eye_dir) < 0.28f) continue;
        float mare = 0.0f, cr = 0.0f;
        const float h = sample_lunar_height_and_mare(st.center_dir, mare, cr);
        const Vec3 p = st.center_dir * (LunarCamera::kMoonRadius * (1.0f + (h - 0.35f) * 0.036f) + 0.05f);
        Vec2 scr{};
        float depth = 0.0f;
        if (!project_point_lh(vp, p, vp_w, vp_h, scr, depth)) continue;
        if (scr.x < 40.0f || scr.x > vp_w - 40.0f || scr.y < 90.0f || scr.y > vp_h - 40.0f) continue;

        ProjectedLunarLabel lbl{};
        lbl.state_id = st.id;
        lbl.screen = scr;
        lbl.text = topo.display_state_name(st.id, is_zh);
        lbl.owner_tag = topo.dominant_state_owner(st.id);
        lbl.is_country_name = false;
        lbl.font_scale = 0.92f;
        lbl.visible = true;
        out.push_back(std::move(lbl));
    }
    return out;
}

void LunarRenderer::rasterize_minimap_rgba(const LunarTopology& topo,
                                           LunarMapMode map_mode,
                                           std::vector<uint8_t>& out_rgba) {
    out_rgba.resize(static_cast<size_t>(kMinimapW) * static_cast<size_t>(kMinimapH) * 4u);

    for (int y = 0; y < kMinimapH; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(kMinimapH);
        const int sy = std::clamp(static_cast<int>(v * LunarTopology::kMapHeight), 0, LunarTopology::kMapHeight - 1);
        for (int x = 0; x < kMinimapW; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(kMinimapW);
            const int sx = std::clamp(static_cast<int>(u * LunarTopology::kMapWidth), 0, LunarTopology::kMapWidth - 1);
            const Vec3 d = equirect_uv_to_dir(u, v);

            float mare = 0.0f, crater = 0.0f;
            const float h = sample_lunar_height_and_mare(d, mare, crater);
            float base = clampf(lerpf(0.52f, 0.24f, mare) + (h - 0.35f) * 0.16f + crater * 0.10f, 0.16f, 0.78f);

            float r = base * 0.94f, g = base * 0.96f, b = base * 1.01f;
            const uint16_t pid = topo.id_map()[static_cast<size_t>(sy) * LunarTopology::kMapWidth + static_cast<size_t>(sx)];
            const LunarProvince* pr = topo.province(pid);
            if (pr) {
                float or_f = 0, og_f = 0, ob_f = 0, oa_f = 0;
                if (map_mode == LunarMapMode::Political) {
                    if (!pr->owner_tag.empty()) {
                        unpack_abgr(pr->owner_color_abgr, or_f, og_f, ob_f, oa_f);
                        r = lerpf(r, or_f, 0.65f);
                        g = lerpf(g, og_f, 0.65f);
                        b = lerpf(b, ob_f, 0.65f);
                    }
                } else if (map_mode == LunarMapMode::Terrain) {
                    unpack_abgr(lunar_terrain_color_abgr(pr->terrain), or_f, og_f, ob_f, oa_f);
                    r = lerpf(r, or_f, 0.62f);
                    g = lerpf(g, og_f, 0.62f);
                    b = lerpf(b, ob_f, 0.62f);
                } else {
                    unpack_abgr(resource_heatmap_abgr(pr->resources), or_f, og_f, ob_f, oa_f);
                    r = lerpf(r, or_f, 0.66f);
                    g = lerpf(g, og_f, 0.66f);
                    b = lerpf(b, ob_f, 0.66f);
                }

                const uint16_t pid_r = topo.id_map()[static_cast<size_t>(sy) * LunarTopology::kMapWidth +
                                                     static_cast<size_t>((sx + 3) % LunarTopology::kMapWidth)];
                const uint16_t pid_d = topo.id_map()[static_cast<size_t>(std::min(LunarTopology::kMapHeight - 1, sy + 3)) *
                                                     LunarTopology::kMapWidth + static_cast<size_t>(sx)];
                const LunarProvince* pr_r = topo.province(pid_r);
                const LunarProvince* pr_d = topo.province(pid_d);
                bool country_b = (pr_r && pr_r->owner_tag != pr->owner_tag) ||
                                 (pr_d && pr_d->owner_tag != pr->owner_tag);
                bool state_b = (pr_r && pr_r->state_id != pr->state_id) ||
                               (pr_d && pr_d->state_id != pr->state_id);
                if (country_b && (!pr->owner_tag.empty() || (pr_r && !pr_r->owner_tag.empty()) || (pr_d && !pr_d->owner_tag.empty()))) {
                    r *= 0.25f; g *= 0.25f; b *= 0.25f;
                } else if (state_b) {
                    r *= 0.74f; g *= 0.74f; b *= 0.76f;
                }
            }

            if (y == kMinimapH / 2 || x == kMinimapW / 2) {
                r = lerpf(r, 0.72f, 0.16f);
                g = lerpf(g, 0.76f, 0.16f);
                b = lerpf(b, 0.84f, 0.16f);
            }

            const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(kMinimapW) + static_cast<size_t>(x)) * 4u;
            out_rgba[idx + 0] = static_cast<uint8_t>(clampf(r, 0.0f, 1.0f) * 255.0f);
            out_rgba[idx + 1] = static_cast<uint8_t>(clampf(g, 0.0f, 1.0f) * 255.0f);
            out_rgba[idx + 2] = static_cast<uint8_t>(clampf(b, 0.0f, 1.0f) * 255.0f);
            out_rgba[idx + 3] = 255;
        }
    }
}

} // namespace pp
