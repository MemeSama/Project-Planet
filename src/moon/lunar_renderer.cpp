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
#include <utility>

#if defined(_WIN32)
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wincodec.h>
#include <windows.h>
#endif

namespace pp {

namespace {

inline Vec3 xform_point(const Mat4& m, const Vec3& p) {
    return {
        p.x * m.m[0] + p.y * m.m[4] + p.z * m.m[8]  + m.m[12],
        p.x * m.m[1] + p.y * m.m[5] + p.z * m.m[9]  + m.m[13],
        p.x * m.m[2] + p.y * m.m[6] + p.z * m.m[10] + m.m[14]
    };
}

inline Vec3 xform_dir(const Mat4& m, const Vec3& v) {
    return {
        v.x * m.m[0] + v.y * m.m[4] + v.z * m.m[8],
        v.x * m.m[1] + v.y * m.m[5] + v.z * m.m[9],
        v.x * m.m[2] + v.y * m.m[6] + v.z * m.m[10]
    };
}

struct MoonSolarTransform {
    Mat4  moon_world;
    Mat4  inv_moon_world;
    Mat4  rot;
    Mat4  inv_rot;
    float scale = 1.0f;
    Vec3  center{};
};

inline MoonSolarTransform build_moon_solar_transform(const SolarEphemeris& eph) {
    const auto& d = eph.def(BodyId::Moon);
    const auto& s = eph.state(BodyId::Moon);
    const float sc = d.visual_radius / LunarCamera::kMoonRadius;
    const float inv_sc = 1.0f / std::max(1e-5f, sc);
    MoonSolarTransform tr{};
    tr.scale = sc;
    tr.center = s.position;
    tr.rot = Mat4::rotation_y(s.spin_angle) * Mat4::rotation_z(d.axial_tilt);
    tr.inv_rot = Mat4::rotation_z(-d.axial_tilt) * Mat4::rotation_y(-s.spin_angle);
    tr.moon_world = Mat4::scaling(sc, sc, sc) * tr.rot * Mat4::translation(s.position);
    tr.inv_moon_world = Mat4::translation(-s.position) * tr.inv_rot * Mat4::scaling(inv_sc, inv_sc, inv_sc);
    return tr;
}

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

// Evaluate displaced 3D Moon surface point for any unit direction (shared by terrain mesh, borders & landmarks!)
Vec3 eval_lunar_surface_pos(const Vec3& unit_d, float extra_radius = 0.0f) {
    float mare = 0.0f, crater = 0.0f;
    const float h = sample_lunar_height_and_mare(unit_d, mare, crater);
    const float r = LunarCamera::kMoonRadius * (1.0f + (h - 0.35f) * 0.036f) + extra_radius;
    return unit_d * r;
}

struct MoonVertex {
    float pos[3];
    float normal[3];
    float dir[3];     // Exact unit sphere direction (seamless equirectangular lookup)
    float face_uv[2]; // Seamless [0..1]x[0..1] Cube-Sphere UV for zero-pinch 4x4 terrain tile atlas!
};

struct BorderVertex {
    float pos[3];
    float normal[3];
    float uv[2]; // x = across [0..1], y = arc length along border
};

// 6-Face Normalized Cube-Sphere with VERIFIED outward-facing DX11 Left-Handed CW winding
// (`dot(cross(pb - pa, pc - pa), outward_dir) > 0` on every single triangle across all 6 faces!).
void build_lunar_cube_sphere(int grid_n,
                             float base_radius,
                             std::vector<MoonVertex>& verts,
                             std::vector<uint32_t>& idx,
                             const LunarTopology* topo = nullptr) {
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
        const float h = topo ? topo->sample_height_at_dir(unit_d, mare, crater)
                             : sample_lunar_height_and_mare(unit_d, mare, crater);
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
            const float fy = static_cast<float>(j) / static_cast<float>(grid_n);
            const float ty = fy * 2.0f - 1.0f;
            for (int i = 0; i <= grid_n; ++i) {
                const float fx = static_cast<float>(i) / static_cast<float>(grid_n);
                const float tx = fx * 2.0f - 1.0f;
                const Vec3 cube_p = face_n + face_u * tx + face_v * ty;
                const Vec3 dir = normalize(cube_p);
                const Vec3 p0 = eval_surface(dir);

                Vec3 t1 = cross(Vec3{0.0f, 1.0f, 0.0f}, dir);
                if (length(t1) < 1e-3f) t1 = cross(Vec3{1.0f, 0.0f, 0.0f}, dir);
                t1 = normalize(t1);
                const Vec3 t2 = normalize(cross(dir, t1));
                const float eps = 0.008f;
                const Vec3 pu = eval_surface(normalize(dir + t1 * eps));
                const Vec3 pv = eval_surface(normalize(dir + t2 * eps));
                Vec3 nrm = cross(pu - p0, pv - p0);
                if (dot(nrm, dir) < 0.0f) nrm = -nrm;
                nrm = normalize(nrm);

                verts.push_back({{p0.x, p0.y, p0.z}, {nrm.x, nrm.y, nrm.z}, {dir.x, dir.y, dir.z}, {fx, fy}});
            }
        }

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

// -----------------------------------------------------------------------------
// Topological 3D Vector Border Chain Extractor (for HOI4 `border.shader` ribbons!)
// Extracts every shared (pA, pB) boundary from id_map(), traces connected chains,
// projects to unit sphere, and runs 2-pass endpoint-pinned Chaikin smoothing so
// triple junctions stay 100% watertight with zero dateline or polar seams!
// -----------------------------------------------------------------------------
struct BorderChain {
    uint16_t prov_a = 0;
    uint16_t prov_b = 0;
    std::vector<Vec3> dirs; // Smoothed unit-sphere directions along the boundary
    bool closed = false;
};

static inline uint32_t pack_grid_pt(int gx, int gy, int W, int H) {
    const int wx = ((gx % W) + W) % W;
    const int wy = std::clamp(gy, 0, H);
    return (static_cast<uint32_t>(wx) << 16) | static_cast<uint32_t>(wy);
}

static inline Vec3 grid_pt_to_dir(uint32_t packed, int W, int H) {
    const int gx = static_cast<int>(packed >> 16);
    const int gy = static_cast<int>(packed & 0xFFFFu);
    const float u = static_cast<float>(gx) / static_cast<float>(W);
    const float v = clampf(static_cast<float>(gy) / static_cast<float>(H), 0.002f, 0.998f);
    return equirect_uv_to_dir(u, v);
}

std::vector<BorderChain> extract_lunar_border_chains(const LunarTopology& topo) {
    const int W = topo.map_width();
    const int H = topo.map_height();
    const auto& id_map = topo.id_map();
    if (W <= 0 || H <= 0 || id_map.size() < static_cast<size_t>(W) * static_cast<size_t>(H)) return {};

    struct RawEdge {
        uint32_t u = 0;
        uint32_t v = 0;
    };
    std::unordered_map<uint32_t, std::vector<RawEdge>> pair_edges;
    pair_edges.reserve(1024);

    auto add_edge = [&](uint16_t a, uint16_t b, uint32_t u, uint32_t v) {
        if (a == 0 || b == 0 || a == b || u == v) return;
        const uint16_t lo = std::min(a, b);
        const uint16_t hi = std::max(a, b);
        const uint32_t key = (static_cast<uint32_t>(lo) << 16) | static_cast<uint32_t>(hi);
        pair_edges[key].push_back({u, v});
    };

    // Vertical pixel edges separating (x-1, y) and (x, y) (including x==0 dateline wrap!)
    for (int y = 0; y < H; ++y) {
        const size_t row = static_cast<size_t>(y) * static_cast<size_t>(W);
        for (int x = 0; x < W; ++x) {
            const int xl = (x == 0) ? (W - 1) : (x - 1);
            const uint16_t pa = id_map[row + static_cast<size_t>(xl)];
            const uint16_t pb = id_map[row + static_cast<size_t>(x)];
            if (pa != pb) {
                add_edge(pa, pb, pack_grid_pt(x, y, W, H), pack_grid_pt(x, y + 1, W, H));
            }
        }
    }
    // Horizontal pixel edges separating (x, y-1) and (x, y)
    for (int y = 1; y < H; ++y) {
        const size_t row_u = static_cast<size_t>(y - 1) * static_cast<size_t>(W);
        const size_t row_d = static_cast<size_t>(y) * static_cast<size_t>(W);
        for (int x = 0; x < W; ++x) {
            const uint16_t pa = id_map[row_u + static_cast<size_t>(x)];
            const uint16_t pb = id_map[row_d + static_cast<size_t>(x)];
            if (pa != pb) {
                add_edge(pa, pb, pack_grid_pt(x, y, W, H), pack_grid_pt(x + 1, y, W, H));
            }
        }
    }

    std::vector<BorderChain> chains;
    chains.reserve(pair_edges.size() + 64);

    for (const auto& kv : pair_edges) {
        const uint16_t pa = static_cast<uint16_t>(kv.first >> 16);
        const uint16_t pb = static_cast<uint16_t>(kv.first & 0xFFFFu);
        const auto& edges = kv.second;
        if (edges.empty()) continue;

        // Build adjacency map for this (pa, pb) pair
        std::unordered_map<uint32_t, std::vector<size_t>> adj;
        adj.reserve(edges.size() * 2);
        for (size_t i = 0; i < edges.size(); ++i) {
            adj[edges[i].u].push_back(i);
            adj[edges[i].v].push_back(i);
        }

        std::vector<uint8_t> used(edges.size(), 0);
        auto trace_from = [&](uint32_t start_v) {
            for (size_t e0 : adj[start_v]) {
                if (used[e0]) continue;
                std::vector<uint32_t> pts;
                pts.push_back(start_v);
                size_t cur_e = e0;
                uint32_t cur_v = start_v;
                while (true) {
                    used[cur_e] = 1;
                    const uint32_t nxt = (edges[cur_e].u == cur_v) ? edges[cur_e].v : edges[cur_e].u;
                    pts.push_back(nxt);
                    cur_v = nxt;
                    if (cur_v == start_v) break;
                    const auto& inc = adj[cur_v];
                    if (inc.size() != 2) break; // Stop at junction / endpoint!
                    size_t next_e = SIZE_MAX;
                    for (size_t cand : inc) {
                        if (!used[cand]) { next_e = cand; break; }
                    }
                    if (next_e == SIZE_MAX) break;
                    cur_e = next_e;
                }

                if (pts.size() < 2) continue;
                const bool is_closed = (pts.front() == pts.back() && pts.size() >= 4);

                // Convert to 3D unit sphere directions & decimate 1-px grid staircases cleanly before smoothing
                std::vector<Vec3> dpts;
                dpts.reserve(pts.size());
                const size_t step = (pts.size() > 14u) ? 3u : ((pts.size() > 6u) ? 2u : 1u);
                for (size_t k = 0; k < pts.size(); ++k) {
                    if (k == 0 || k + 1 == pts.size() || (k % step == 0)) {
                        dpts.push_back(grid_pt_to_dir(pts[k], W, H));
                    }
                }
                if (dpts.size() < 2) continue;

                // 4-pass Chaikin spherical corner-cutting (pins exact endpoints so triple junctions stay 100% watertight
                // while eliminating diagonal raster-grid staircasing at close tactical zoom!)
                for (int pass = 0; pass < 4; ++pass) {
                    if (dpts.size() < 3) break;
                    std::vector<Vec3> sm;
                    sm.reserve(dpts.size() * 2);
                    if (!is_closed) {
                        sm.push_back(dpts.front());
                        for (size_t k = 0; k + 1 < dpts.size(); ++k) {
                            const Vec3& a = dpts[k];
                            const Vec3& b = dpts[k + 1];
                            if (k > 0) sm.push_back(normalize(a * 0.75f + b * 0.25f));
                            if (k + 2 < dpts.size()) sm.push_back(normalize(a * 0.25f + b * 0.75f));
                        }
                        sm.push_back(dpts.back());
                    } else {
                        const size_t n = dpts.size() - 1;
                        for (size_t k = 0; k < n; ++k) {
                            const Vec3& a = dpts[k];
                            const Vec3& b = dpts[(k + 1) % n];
                            sm.push_back(normalize(a * 0.75f + b * 0.25f));
                            sm.push_back(normalize(a * 0.25f + b * 0.75f));
                        }
                        if (!sm.empty()) sm.push_back(sm.front());
                    }
                    dpts.swap(sm);
                }

                // Deduplicate ultra-short segments for clean ribbon miters
                std::vector<Vec3> clean;
                clean.reserve(dpts.size());
                clean.push_back(dpts.front());
                for (size_t k = 1; k + 1 < dpts.size(); ++k) {
                    if (length(dpts[k] - clean.back()) > 0.0042f) {
                        clean.push_back(dpts[k]);
                    }
                }
                clean.push_back(dpts.back());
                if (clean.size() >= 2) {
                    chains.push_back({pa, pb, std::move(clean), is_closed});
                }
            }
        };

        // Pass 1: start from endpoints & junctions (degree != 2)
        for (const auto& akv : adj) {
            if (akv.second.size() != 2) trace_from(akv.first);
        }
        // Pass 2: remaining closed loops (all vertices degree == 2)
        for (size_t i = 0; i < edges.size(); ++i) {
            if (!used[i]) trace_from(edges[i].u);
        }
    }

    return chains;
}

void append_chain_ribbon(const BorderChain& ch,
                         float half_width,
                         float surface_lift,
                         std::vector<BorderVertex>& out_verts) {
    const size_t n = ch.dirs.size();
    if (n < 2) return;

    std::vector<Vec3> pos(n);
    std::vector<Vec3> side(n);
    std::vector<float> arc(n, 0.0f);

    for (size_t k = 0; k < n; ++k) {
        pos[k] = eval_lunar_surface_pos(ch.dirs[k], surface_lift);
        if (k > 0) arc[k] = arc[k - 1] + length(pos[k] - pos[k - 1]);
    }

    auto seg_side_normal = [&](size_t a, size_t b, const Vec3& up) -> Vec3 {
        Vec3 tang = pos[b] - pos[a];
        if (length(tang) < 1e-6f) tang = cross(up, Vec3{0.0f, 1.0f, 0.0f});
        tang = normalize(tang);
        Vec3 s = cross(up, tang);
        if (length(s) < 1e-6f) s = Vec3{1.0f, 0.0f, 0.0f};
        return normalize(s);
    };

    for (size_t k = 0; k < n; ++k) {
        if (ch.closed && (k == 0 || k + 1 == n) && n >= 3) {
            const Vec3 s0 = seg_side_normal(n - 2, 0, ch.dirs[k]);
            const Vec3 s1 = seg_side_normal(0, 1, ch.dirs[k]);
            Vec3 m = s0 + s1;
            if (length(m) < 1e-4f) m = s1;
            else m = normalize(m);
            const float miter_scale = clampf(1.0f / std::max(0.55f, dot(m, s1)), 1.0f, 1.24f);
            side[k] = m * (half_width * miter_scale);
        } else if (k == 0) {
            side[k] = seg_side_normal(0, 1, ch.dirs[0]) * half_width;
        } else if (k + 1 == n) {
            side[k] = seg_side_normal(n - 2, n - 1, ch.dirs[n - 1]) * half_width;
        } else {
            const Vec3 s0 = seg_side_normal(k - 1, k, ch.dirs[k]);
            const Vec3 s1 = seg_side_normal(k, k + 1, ch.dirs[k]);
            Vec3 m = s0 + s1;
            if (length(m) < 1e-4f) m = s1;
            else m = normalize(m);
            const float miter_scale = clampf(1.0f / std::max(0.55f, dot(m, s1)), 1.0f, 1.24f);
            side[k] = m * (half_width * miter_scale);
        }
    }

    out_verts.reserve(out_verts.size() + (n - 1) * 6 + 36);
    for (size_t k = 0; k + 1 < n; ++k) {
        const Vec3 l0 = pos[k] - side[k];
        const Vec3 r0 = pos[k] + side[k];
        const Vec3 l1 = pos[k + 1] - side[k + 1];
        const Vec3 r1 = pos[k + 1] + side[k + 1];
        const Vec3& n0 = ch.dirs[k];
        const Vec3& n1 = ch.dirs[k + 1];
        const float v0 = arc[k];
        const float v1 = arc[k + 1];

        BorderVertex vl0{{l0.x, l0.y, l0.z}, {n0.x, n0.y, n0.z}, {0.0f, v0}};
        BorderVertex vr0{{r0.x, r0.y, r0.z}, {n0.x, n0.y, n0.z}, {1.0f, v0}};
        BorderVertex vl1{{l1.x, l1.y, l1.z}, {n1.x, n1.y, n1.z}, {0.0f, v1}};
        BorderVertex vr1{{r1.x, r1.y, r1.z}, {n1.x, n1.y, n1.z}, {1.0f, v1}};

        out_verts.push_back(vl0);
        out_verts.push_back(vr0);
        out_verts.push_back(vl1);
        out_verts.push_back(vr0);
        out_verts.push_back(vr1);
        out_verts.push_back(vl1);
    }

    // Seamless 6-slice round caps on open endpoints so triple junctions weld cleanly with ZERO square endcap notches!
    if (!ch.closed) {
        auto add_round_cap = [&](const Vec3& center_p, const Vec3& up_n, const Vec3& side_vec, const Vec3& out_tang, float v_arc) {
            constexpr int kSlices = 6;
            const Vec3 su = normalize(side_vec);
            const Vec3 tu = normalize(out_tang);
            BorderVertex vc{{center_p.x, center_p.y, center_p.z}, {up_n.x, up_n.y, up_n.z}, {0.5f, v_arc}};
            for (int s = 0; s < kSlices; ++s) {
                const float a0 = -0.5f * kPi + (static_cast<float>(s) / kSlices) * kPi;
                const float a1 = -0.5f * kPi + (static_cast<float>(s + 1) / kSlices) * kPi;
                const Vec3 p0 = center_p + (tu * std::cos(a0) + su * std::sin(a0)) * half_width;
                const Vec3 p1 = center_p + (tu * std::cos(a1) + su * std::sin(a1)) * half_width;
                BorderVertex va{{p0.x, p0.y, p0.z}, {up_n.x, up_n.y, up_n.z}, {0.02f, v_arc}};
                BorderVertex vb{{p1.x, p1.y, p1.z}, {up_n.x, up_n.y, up_n.z}, {0.02f, v_arc}};
                out_verts.push_back(vc);
                out_verts.push_back(va);
                out_verts.push_back(vb);
            }
        };
        add_round_cap(pos[0],     ch.dirs[0],     side[0],     pos[0] - pos[1],         arc[0]);
        add_round_cap(pos[n - 1], ch.dirs[n - 1], side[n - 1], pos[n - 1] - pos[n - 2], arc[n - 1]);
    }
}

#if defined(_WIN32)

struct ObjVertex {
    float pos[3];
    float normal[3];
    float color[3]; // Per-part architectural material RGB (pad / dome / gold foil / solar array / accent)
};

struct alignas(16) MoonCB {
    float view_proj[16];
    float sun_dir_time[4];   // xyz = HOI4 raking map relief key sun, w = time_sec
    float cam_pos_mode[4];   // xyz = cam_eye, w = map_mode (0=Pol, 1=Terr, 2=Res)
    float sel_ids[4];        // x = hovered_prov, y = selected_prov, z = selected_state, w = cam_distance
    float map_dims[4];       // x = map_w (1024), y = map_h (512), z = gb_w (2048), w = gb_h (1024)
    float night_sun_dir[4];  // xyz = true solar ephemeris dir for gentle HOI4 DayNightWithBlend & colony lights
};

struct alignas(16) BorderCB {
    float view_proj[16];
    float cam_pos_bias[4];   // xyz = cam_eye, w = camera_push_bias
    float sun_dir_time[4];   // xyz = sun_dir, w = time_sec
    float sel_color[4];      // rgb = selection pulse rgb, a = pulse strength (0..1)
    float style_params[4];   // x = tile_freq, y = transparency, z = strip_row (0=country,1=state,2=prov), w = border_tint
};

struct alignas(16) LandmarkCB {
    float world[16];
    float view_proj[16];
    float sun_dir[4];
    float color[4];   // Nation accent color for subtle beacon / trim
    float cam_pos[4]; // Camera eye position for crisp metallic Blinn-Phong highlights
};

// =============================================================================
// 1:1 PORT OF HEARTS OF IRON IV `pdxmap.shader` + `standardfuncsgfx.fxh` + `constants.fxh`
// Exact HOI4 rendering stages ported faithfully to the 3D Moon sphere:
//   1. 4x4 Terrain Tile Atlas (`TerrainDiffuse` + `TerrainNormal`) with 4-corner bilinear blending & mipmaps
//   2. Tangent-space `RotateVectorByVector(macro_normal, terrain_normal)` micro-relief perturbation
//   3. Gamma-space Photoshop `GetOverlay(diffuse, TerrainColorTint, 0.75)`
//   4. 9-tap `gradient_border_multisample_alpha` + exact `gradient_border_apply`
//      (vOutlineCutoff=0.973, vThick=5.25/255 dark outer border, GB_CAM_MAX_FILLING_CLAMP=0.8)
//   5. `ImprovedBlinnPhong` + `FresnelSchlick` + 6-axis `AmbientLight` + `ComposeLightSnow`
//   6. HOI4's magic `BORDER_LIGHT_REMOVAL_FACTOR = 0.80` (`vOut = lerp(vOut, diffuse, 0.8*(1-vBloomAlpha))`)
//   7. Lunar night-side Colony CityLights + `DayNightWithBlend` (`BORDER_NIGHT_DESATURATION_MAX = 0.20`)
//   8. `CalculateOccupationMask` diagonal tactical selection stripes
// =============================================================================
static const char* kMoonSurfaceHlslPart1 = R"HLSL(
// PL_NO_GLOBE_HOOK
cbuffer MoonCB : register(b0) {
    float4x4 gViewProj;
    float4   gSunDirTime;
    float4   gCamPosMode;
    float4   gSelIds;
    float4   gMapDims;
    float4   gNightSunDir;
};

Texture2D<float4> gTerrainColorTint    : register(t0); // RGB = macro albedo tint, A = base height/spec
Texture2D<float>  gTerrainIdMap        : register(t1); // R = terrain_id / 255.0
Texture2D<float4> gTerrainDiffuseAtlas : register(t2); // 4x4 mipmapped atlas: RGB = tile diffuse, A = glossiness
Texture2D<float4> gTerrainNormalAtlas  : register(t3); // 4x4 mipmapped atlas: RBG = tangent normal, A = spec
Texture2D<float4> gGradientBorderCh1   : register(t4); // 2048x1024 HOI4 GradientBorderChannel1 (RGB=color, A=dist)
Texture2D<float4> gGradientBorderCh2   : register(t5); // 2048x1024 HOI4 GradientBorderChannel2 (R=state, G=TranspA, B=FX, A=CityLights)
Texture2D<uint>   gProvIdTex           : register(t6); // WxH exact province ID (from provinces.bmp)
Texture2D<float4> gProvLut             : register(t7); // 256 x (2*rows) tiled province metadata (up to 65535 provinces)

SamplerState      gLinWrap             : register(s0);
SamplerState      gAtlasSamp           : register(s1);

struct VSIn {
    float3 pos     : POSITION;
    float3 nrm     : NORMAL;
    float3 dir     : TEXCOORD0;
    float2 face_uv : TEXCOORD1;
};

struct PSIn {
    float4 pos     : SV_POSITION;
    float3 wpos    : TEXCOORD0;
    float3 wnrm    : TEXCOORD1;
    float3 sdir    : TEXCOORD2;
    float2 face_uv : TEXCOORD3;
};

PSIn vs_main(VSIn i) {
    PSIn o;
    o.pos     = mul(float4(i.pos, 1.0), gViewProj);
    o.wpos    = i.pos;
    o.wnrm    = normalize(i.nrm);
    o.sdir    = i.dir;
    o.face_uv = i.face_uv;
    return o;
}

static const float PI     = 3.14159265359;
static const float TWO_PI = 6.28318530718;

// Exact HOI4 `constants.fxh` parameters!
static const float MAP_NUM_TILES                 = 4.0;
static const float TEXELS_PER_TILE               = 256.0;
static const float ATLAS_TEXEL_POW2_EXPONENT     = 10.0; // 1024x1024 atlas
static const float COLORMAP_OVERLAY_STRENGTH     = 0.75;
static const float GB_CAM_MAX_FILLING_CLAMP      = 0.80;
static const float GB_THRESHOLD                  = 0.05;
static const float GB_THRESHOLD2                 = 0.25;
static const float GB_OPACITY_NEAR               = 1.00;
static const float GB_OPACITY_FAR                = 0.85;
static const float GB_OUTLINE_CUTOFF             = 0.973;
static const float BORDER_LIGHT_REMOVAL_FACTOR   = 0.80;
static const float BORDER_NIGHT_DESATURATION_MAX = 0.20;
static const float NIGHT_OPACITY                 = 0.36;
static const float NIGHT_DARKNESS                = 0.72;

float2 dir_to_uv(float3 d) {
    float3 n = normalize(d);
    float lon = atan2(n.z, n.x);
    if (lon < 0.0) lon += TWO_PI;
    float u = lon / TWO_PI;
    float v = acos(clamp(n.y, -1.0, 1.0)) / PI;
    return float2(u, v);
}

float3 ToGamma(float3 lin) { return pow(max(lin, 0.0001), float3(0.45, 0.45, 0.45)); }
float3 ToLinear(float3 gam) { return pow(max(gam, 0.0001), float3(2.2, 2.2, 2.2)); }

// Exact HOI4 `GetOverlay` (standardfuncsgfx.fxh:159)
float3 GetOverlay(float3 vColor, float3 vOverlay, float vOverlayPercent) {
    float3 cG = ToGamma(vColor);
    float3 oG = ToGamma(vOverlay);
    float3 res;
    res.r = (oG.r < 0.5) ? (2.0 * oG.r * cG.r) : (1.0 - 2.0 * (1.0 - oG.r) * (1.0 - cG.r));
    res.g = (oG.g < 0.5) ? (2.0 * oG.g * cG.g) : (1.0 - 2.0 * (1.0 - oG.g) * (1.0 - cG.g));
    res.b = (oG.b < 0.5) ? (2.0 * oG.b * cG.b) : (1.0 - 2.0 * (1.0 - oG.b) * (1.0 - cG.b));
    return lerp(vColor, ToLinear(res), vOverlayPercent);
}

// Exact HOI4 `Levels` (standardfuncsgfx.fxh:179)
float Levels(float vIn, float vMin, float vMax) {
    return saturate((vIn - vMin) / max(vMax - vMin, 1e-5));
}

// Exact HOI4 `mipmapLevel` (standardfuncsgfx.fxh:1119)
float mipmapLevel(float2 uv) {
    float2 dx = ddx(uv * TEXELS_PER_TILE);
    float2 dy = ddy(uv * TEXELS_PER_TILE);
    float d = max(dot(dx, dx), dot(dy, dy));
    return 0.5 * log2(max(d, 1e-6));
}

// Exact HOI4 `sample_terrain` with strict half-texel interior clamping (zero cross-tile seam smudges!)
float2 sample_terrain_uv(float idxU, float idxV, float2 tileRepeat, float mipTexels) {
    float2 tr = frac(tileRepeat);
    float tpt = max(mipTexels / MAP_NUM_TILES, 4.0);
    float pad = 1.0 / tpt;
    tr = clamp(tr, pad, 1.0 - pad);
    return (float2(idxU, idxV) + tr) / MAP_NUM_TILES;
}

void terrain_id_to_tile(float id_norm, out float idxU, out float idxV) {
    float id = floor(id_norm * 255.0 + 0.5);
    idxV = floor(id / MAP_NUM_TILES);
    idxU = id - idxV * MAP_NUM_TILES;
}

// Exact HOI4 9-tap `gradient_border_multisample_alpha` (standardfuncsgfx.fxh:791)
float4 gradient_border_multisample(float2 uv) {
    float ox = 0.5 / gMapDims.z;
    float oy = 0.5 / gMapDims.w;
    float4 c = gGradientBorderCh1.Sample(gLinWrap, uv);
    float aSum = c.a;
    aSum += gGradientBorderCh1.Sample(gLinWrap, uv + float2(-ox,  0)).a;
    aSum += gGradientBorderCh1.Sample(gLinWrap, uv + float2( ox,  0)).a;
    aSum += gGradientBorderCh1.Sample(gLinWrap, uv + float2(  0, -oy)).a;
    aSum += gGradientBorderCh1.Sample(gLinWrap, uv + float2(  0,  oy)).a;
    aSum += gGradientBorderCh1.Sample(gLinWrap, uv + float2(-ox, -oy)).a;
    aSum += gGradientBorderCh1.Sample(gLinWrap, uv + float2( ox, -oy)).a;
    aSum += gGradientBorderCh1.Sample(gLinWrap, uv + float2( ox,  oy)).a;
    aSum += gGradientBorderCh1.Sample(gLinWrap, uv + float2(-ox,  oy)).a;
    return float4(c.rgb, aSum / 9.0);
}

// Exact HOI4 `gradient_border_distance_to_alpha` (standardfuncsgfx.fxh:818)
float gradient_border_distance_to_alpha(float vDist, float vCamDist) {
    vDist = 1.0 - vDist;
    vDist *= (vCamDist - GB_THRESHOLD) / GB_THRESHOLD2;
    return 1.0 - saturate(vDist);
}

// Exact HOI4 `gradient_border_process_channel` + `gradient_border_apply` (standardfuncsgfx.fxh:840-928)
// Preserves crisp translucent terrain/crater relief in the province interior while saturating the inward-fading frontier!
void gradient_border_apply(inout float3 vColor, float2 uv, float camDist01, float camDistOverride, inout float vBloomAlpha) {
    float vGBCamDist = 1.0 - clamp(camDist01, 0.0, GB_CAM_MAX_FILLING_CLAMP);
    float vCamDist = (camDistOverride > 0.001) ? camDistOverride : vGBCamDist;

    float4 ch2 = gGradientBorderCh2.Sample(gLinWrap, uv);
    float TranspA = ch2.g;
    if (TranspA < 0.004) {
        vBloomAlpha = 1.0;
        return;
    }

    float vFullWidth     = 5.25 / 255.0;
    float vGradientWidth = 0.50 / 255.0;

    float4 vGBDist = gradient_border_multisample(uv);
    float Alpha = vGBDist.a;

    float vColorOpacity = Levels(Alpha, 0.0, GB_OUTLINE_CUTOFF);
    float vOutline = 1.0 - Levels(Alpha, GB_OUTLINE_CUTOFF, 1.0);
    float vOldOutline = vOutline;
    vOutline *= floor(vColorOpacity);

    vColorOpacity = gradient_border_distance_to_alpha(vColorOpacity, vCamDist);
    vColorOpacity *= floor(vOldOutline);

    float vThick = smoothstep(0.0, 1.0, Levels(Alpha, GB_OUTLINE_CUTOFF - vFullWidth, GB_OUTLINE_CUTOFF - vFullWidth + vGradientWidth));
    vThick *= floor(vOldOutline);

    // HOI4 signature: crisp translucent country wash in interior (so craters shine through!) + lush inward-fading border ribbon!
    float interiorTint = lerp(0.32, 0.50, camDist01) * floor(vOldOutline);
    float borderBand   = max(vColorOpacity, vOutline) * 0.96;
    float vMaxGradient = max(interiorTint, borderBand);
    float3 vGradMix = lerp(vColor, vGBDist.rgb, saturate(max(vMaxGradient, vThick)));
    // Exact HOI4 signature darkened outer country frontier rim!
    vGradMix = lerp(vGradMix, vGradMix * 0.42, vThick);

    float vAlpha1 = max(borderBand, vThick) * TranspA;
    float op = (GB_OPACITY_NEAR + (1.0 - vCamDist) * (GB_OPACITY_FAR - GB_OPACITY_NEAR)) * TranspA;
    vColor = lerp(vColor, vGradMix, op);
    vBloomAlpha = 1.0 - saturate(vAlpha1 * 0.88);
}
)HLSL";

static const char* kMoonSurfaceHlslPart2 = R"HLSL(
// Exact HOI4 `ImprovedBlinnPhong` + `FresnelSchlick` (standardfuncsgfx.fxh:498-578)
float3 FresnelSchlick(float3 specCol, float3 E, float3 H) {
    return specCol + (1.0 - specCol) * pow(1.0 - saturate(dot(E, H)), 5.0);
}

void ImprovedBlinnPhong(float3 lightColor, float3 toLightDir, float3 toCamDir, float3 N,
                        float3 specCol, float nonLinGloss, out float3 diffOut, out float3 specOut) {
    float3 H = normalize(toCamDir + toLightDir);
    float NdotL = saturate(dot(N, toLightDir));
    float NdotH = saturate(dot(N, H));
    float normFactor = (nonLinGloss + 2.0) / 8.0;
    float3 specTerm = normFactor * pow(NdotH, nonLinGloss) * FresnelSchlick(specCol, toLightDir, H);
    diffOut = lightColor * NdotL;
    specOut = specTerm * lightColor * NdotL;
}

// Exact HOI4 `NightifyColor` + `DayNightWithBlend` (standardfuncsgfx.fxh:370-394)
float3 NightifyColor(float3 vDayColor, float vBlend) {
    float vDesat = lerp(0.0, 0.8, vBlend * vBlend * vBlend);
    float grey = dot(vDayColor, float3(0.4, 0.3, 0.05));
    float3 nightTint = saturate(lerp(float3(grey, grey, grey), grey * float3(0.2, 0.7, 1.2), 0.25));
    return lerp(vDayColor, nightTint, vDesat) * NIGHT_DARKNESS;
}

// Exact HOI4 `CalculateOccupationMask` (standardfuncsgfx.fxh:965)
float CalculateOccupationMask(float2 face_uv, float camDist01) {
    float t = 3.14159 / 8.0;
    float w = 220.0;
    float s = cos(face_uv.x * cos(t) * w + face_uv.y * sin(t) * w);
    s += camDist01 * 1.2;
    return smoothstep(0.0, 1.0, s * 1.7) * lerp(1.0, 0.35, camDist01);
}

uint sample_prov_id(int2 p, int w, int h) {
    int x = ((p.x % w) + w) % w;
    int y = clamp(p.y, 0, h - 1);
    return gProvIdTex.Load(int3(x, y, 0));
}

float4 ps_main(PSIn i) : SV_TARGET {
    float3 sdir = normalize(i.sdir);
    float2 uv = dir_to_uv(sdir);

    // -------------------------------------------------------------------------
    // 1. HOI4 4x4 Terrain Tile Atlas with 4-Neighbor Smooth Bilinear Blending (`pdxmap.shader:234-287`)
    // -------------------------------------------------------------------------
    float2 mapSz = gMapDims.xy;
    float2 vOffsets = float2(-0.5 / mapSz.x, -0.5 / mapSz.y);
    float2 idUV = uv + vOffsets;
    float2 texelPos = idUV * mapSz;
    int2 p00 = int2(floor(texelPos));
    float2 vFrac = frac(texelPos);

    int mw = max(1, (int)mapSz.x);
    int mh = max(1, (int)mapSz.y);
    int x0 = ((p00.x % mw) + mw) % mw;
    int x1 = (x0 + 1) % mw;
    int y0 = clamp(p00.y, 0, mh - 1);
    int y1 = clamp(p00.y + 1, 0, mh - 1);

    float id00 = gTerrainIdMap.Load(int3(x0, y0, 0));
    float id10 = gTerrainIdMap.Load(int3(x1, y0, 0));
    float id01 = gTerrainIdMap.Load(int3(x0, y1, 0));
    float id11 = gTerrainIdMap.Load(int3(x1, y1, 0));

    float2 vTileRepeat = i.face_uv * 20.0;
    float lod = clamp(mipmapLevel(vTileRepeat) - 0.35, 0.0, 4.0);
    float vMipTexels = pow(2.0, ATLAS_TEXEL_POW2_EXPONENT - lod);

    float u00, v00;
    terrain_id_to_tile(id00, u00, v00);
    float2 tuv00 = sample_terrain_uv(u00, v00, vTileRepeat, vMipTexels);
    float4 diffuse = gTerrainDiffuseAtlas.SampleLevel(gAtlasSamp, tuv00, lod);
    float4 nrmRaw  = gTerrainNormalAtlas.SampleLevel(gAtlasSamp, tuv00, lod);

    bool allSame = (abs(id00 - id10) < 0.002 && abs(id00 - id01) < 0.002 && abs(id00 - id11) < 0.002);
    if (!allSame) {
        float u10, v10, u01, v01, u11, v11;
        terrain_id_to_tile(id10, u10, v10);
        terrain_id_to_tile(id01, u01, v01);
        terrain_id_to_tile(id11, u11, v11);

        float2 tuv10 = sample_terrain_uv(u10, v10, vTileRepeat, vMipTexels);
        float2 tuv01 = sample_terrain_uv(u01, v01, vTileRepeat, vMipTexels);
        float2 tuv11 = sample_terrain_uv(u11, v11, vTileRepeat, vMipTexels);

        float4 c10 = gTerrainDiffuseAtlas.SampleLevel(gAtlasSamp, tuv10, lod);
        float4 c01 = gTerrainDiffuseAtlas.SampleLevel(gAtlasSamp, tuv01, lod);
        float4 c11 = gTerrainDiffuseAtlas.SampleLevel(gAtlasSamp, tuv11, lod);
        diffuse = lerp(lerp(diffuse, c10, vFrac.x), lerp(c01, c11, vFrac.x), vFrac.y);

        float4 n10 = gTerrainNormalAtlas.SampleLevel(gAtlasSamp, tuv10, lod);
        float4 n01 = gTerrainNormalAtlas.SampleLevel(gAtlasSamp, tuv01, lod);
        float4 n11 = gTerrainNormalAtlas.SampleLevel(gAtlasSamp, tuv11, lod);
        nrmRaw = lerp(lerp(nrmRaw, n10, vFrac.x), lerp(n01, n11, vFrac.x), vFrac.y);
    }

    // Seamless biome-continuous fine lunar regolith dust grain (ZERO harsh tile seams across province borders!)
    float closeFac = 1.0 - smoothstep(14.0, 23.0, gSelIds.w);
    float2 gUv1 = i.face_uv * 68.0;
    float2 gUv2 = i.face_uv * 135.0;
    float2 dUV1 = sample_terrain_uv(0.0, 0.0, gUv1, 128.0); // Smooth neutral tile 0 fine grain
    float2 dUV2 = sample_terrain_uv(1.0, 0.0, gUv2, 128.0);
    float4 detDiff = lerp(gTerrainDiffuseAtlas.SampleLevel(gAtlasSamp, dUV1, 1.0),
                          gTerrainDiffuseAtlas.SampleLevel(gAtlasSamp, dUV2, 1.0), 0.45);
    float4 detNrm  = lerp(gTerrainNormalAtlas.SampleLevel(gAtlasSamp, dUV1, 1.0),
                          gTerrainNormalAtlas.SampleLevel(gAtlasSamp, dUV2, 1.0), 0.45);
    diffuse.rgb = lerp(diffuse.rgb, diffuse.rgb * (0.82 + 0.38 * detDiff.rgb), 0.42 * closeFac);

    float vGlossiness = diffuse.a;
    float vSpec       = nrmRaw.a;

    // -------------------------------------------------------------------------
    // 2. HOI4 Tangent-Space Normal Composition (`RotateVectorByVector` style) + `GetOverlay`
    // -------------------------------------------------------------------------
    float3 tNrm = normalize(nrmRaw.rbg - 0.5);
    float3 dNrm = normalize(detNrm.rbg - 0.5);
    float3 N = normalize(i.wnrm);
    float3 tangent = cross(float3(0.0, 1.0, 0.0), sdir);
    if (dot(tangent, tangent) < 1e-4) tangent = cross(float3(1.0, 0.0, 0.0), sdir);
    tangent = normalize(tangent);
    float3 bitangent = normalize(cross(sdir, tangent));
    N = normalize(N
        + tangent   * (tNrm.x * 0.88 + dNrm.x * 0.34 * closeFac)
        + bitangent * (tNrm.z * 0.88 + dNrm.z * 0.34 * closeFac));

    float4 TerrainColor = gTerrainColorTint.Sample(gLinWrap, uv);
    // Exact HOI4 colormap overlay (`pdxmap.shader:317`)
    diffuse.rgb = GetOverlay(diffuse.rgb, TerrainColor.rgb, COLORMAP_OVERLAY_STRENGTH);

    // -------------------------------------------------------------------------
    // 3. Exact HOI4 `gradient_border_apply` (`pdxmap.shader:324-328`)
    // -------------------------------------------------------------------------
    float camDist01 = saturate((gSelIds.w - 13.5) / (30.0 - 13.5));
    float mapMode = gCamPosMode.w;
    float camOverride = (mapMode > 0.5) ? 0.39 : 0.0;

    float detailBlend = saturate(gNightSunDir.w);
    float3 rawDiffuse = diffuse.rgb;
    float vBloomAlpha = 1.0;
    gradient_border_apply(diffuse.rgb, uv, camDist01, camOverride, vBloomAlpha);
    diffuse.rgb = lerp(rawDiffuse, diffuse.rgb, detailBlend);
    vBloomAlpha = lerp(1.0, vBloomAlpha, detailBlend);

    // -------------------------------------------------------------------------
    // 4. Exact HOI4 `ImprovedBlinnPhong` + 6-Axis `AmbientLight` (`pdxmap.shader:330-377`)
    // Uses crisp HOI4-style 42-deg raking strategic key light (`gSunDirTime`) so craters & ridges pop everywhere!
    // -------------------------------------------------------------------------
    float3 L = normalize(gSunDirTime.xyz);
    float3 Lnight = normalize(gNightSunDir.xyz);
    float3 V = normalize(gCamPosMode.xyz - i.wpos);
    float ndlNight = dot(sdir, Lnight);
    float vNightFactor = smoothstep(0.10, -0.22, ndlNight);
    float vDayFactor = 1.0 - vNightFactor;

    float SpecRemapped = vSpec * vSpec * 0.38;
    float NonLinearGloss = exp2(9.2 * vGlossiness);

    float3 sunIntensity = float3(0.92, 0.90, 0.86);
    float3 diffuseLight, specularLight;
    ImprovedBlinnPhong(sunIntensity, L, V, N, float3(SpecRemapped, SpecRemapped, SpecRemapped), NonLinearGloss,
                       diffuseLight, specularLight);

    // HOI4 6-axis hemisphere ambient (balanced lunar daylight relief, zero #FFFFFF limb blowout!)
    float3 n2 = N * N;
    float3 vAmbient = n2.x * float3(0.22, 0.23, 0.26) +
                      n2.y * float3(0.25, 0.26, 0.30) +
                      n2.z * float3(0.21, 0.22, 0.25);

    float3 vOut = (vAmbient + diffuseLight * 0.88) * diffuse.rgb + specularLight * 0.36;
    // Soft filmic highlight compression so sunlit eastern highlands retain 100% crisp micro-crater relief!
    vOut = vOut / (1.0 + vOut * 0.24);

    // -------------------------------------------------------------------------
    // 5. HOI4's SIGNATURE LINE (`pdxmap.shader:378`): BORDER_LIGHT_REMOVAL_FACTOR = 0.80!
    // Keeps political border ribbons vivid while letting crisp sunlit craters show through the interior!
    // -------------------------------------------------------------------------
    vOut = lerp(vOut, diffuse.rgb * 0.94, BORDER_LIGHT_REMOVAL_FACTOR * (1.0 - vBloomAlpha));

    // -------------------------------------------------------------------------
    // 6. Organic Randomized Lunar Colony Night Lights (ZERO regular dot grids!) & Gentle `DayNightWithBlend`
    // -------------------------------------------------------------------------
    float4 ch2Sample = gGradientBorderCh2.Sample(gLinWrap, uv);
    float cityMask = ch2Sample.a;
    if (cityMask > 0.04 && vNightFactor > 0.08) {
        float2 pGrid = i.face_uv * 280.0;
        float2 cell  = floor(pGrid);
        float2 fracP = frac(pGrid);
        float h1 = frac(sin(dot(cell, float2(127.1, 311.7))) * 43758.5453);
        float h2 = frac(sin(dot(cell, float2(269.5, 183.3))) * 43758.5453);
        float h3 = frac(sin(dot(cell, float2(419.2, 371.9))) * 43758.5453);
        if (h1 > 0.78) {
            float2 jitter = float2(0.22 + 0.56 * h2, 0.22 + 0.56 * h3);
            float d = length(fracP - jitter);
            float pt = exp(-d * d * 55.0) * (0.45 + 0.55 * h3);
            float3 lampCol = lerp(float3(1.0, 0.82, 0.48), float3(0.92, 0.96, 1.0), h2 * 0.45);
            vOut += lampCol * pt * cityMask * vNightFactor * 0.72;
        }
    }

    float nightBlend = lerp(BORDER_NIGHT_DESATURATION_MAX, 1.0, vBloomAlpha);
    vOut = lerp(vOut, NightifyColor(vOut, nightBlend), vNightFactor * NIGHT_OPACITY);

    // -------------------------------------------------------------------------
    // 7. HOI4 Tactical Hover & Selected Province / State Diagonal Occupation Stripes (crisp & non-muddy!)
    // -------------------------------------------------------------------------
    int2 px = int2(clamp((int)(uv.x * mapSz.x), 0, mw - 1),
                   clamp((int)(uv.y * mapSz.y), 0, mh - 1));
    uint pid = sample_prov_id(px, mw, mh);
    int lut_x = (int)(pid & 255u);
    int lut_y = (int)((pid >> 8u) * 2u);
    int state_id = (int)(gProvLut.Load(int3(lut_x, lut_y + 1, 0)).x + 0.5);

    int hov    = (int)(gSelIds.x + 0.5);
    int sel    = (int)(gSelIds.y + 0.5);
    int sel_st = (int)(gSelIds.z + 0.5);
    float pulse = 0.55 + 0.45 * sin(gSunDirTime.w * 4.0);

    if (detailBlend > 0.01) {
        if (sel_st > 0 && state_id == sel_st) {
            vOut = lerp(vOut, float3(1.0, 0.74, 0.40), 0.045 * detailBlend);
        }
        if (hov > 0 && (int)pid == hov) {
            vOut = lerp(vOut, float3(0.45, 0.84, 0.96), 0.08 * detailBlend);
        }
        if (sel > 0 && (int)pid == sel) {
            float stripe = CalculateOccupationMask(i.face_uv, camDist01);
            vOut = lerp(vOut, float3(1.0, 0.84, 0.36), (0.05 + 0.11 * stripe * pulse) * detailBlend);
        }
    }

    // Subtle orbital limb Fresnel rim so the Moon reads cleanly against deep space
    float rim = pow(1.0 - saturate(dot(N, V)), 4.4);
    vOut += float3(0.14, 0.18, 0.25) * rim * (0.40 + 0.60 * vDayFactor);

    return float4(saturate(vOut), 1.0);
}
)HLSL";

// =============================================================================
// 1:1 PORT OF HEARTS OF IRON IV `border.shader` (3D Vector Border Ribbons on the Moon Sphere!)
// =============================================================================
static const char* kMoonBorderHlsl = R"HLSL(
// PL_NO_GLOBE_HOOK
cbuffer BorderCB : register(b0) {
    float4x4 gViewProj;
    float4   gCamPosBias;   // xyz = cam_eye, w = push_towards_camera
    float4   gSunDirTime;   // xyz = sun_dir, w = time_sec
    float4   gSelColor;     // rgb = selection color, a = pulse strength (0..1)
    float4   gStyleParams;  // x = tile_freq, y = transparency, z = strip_row (0/1/2), w = brightness_mult
};

Texture2D<float4> gBorderDiffuse : register(t0);
SamplerState      gBorderSamp    : register(s0);

struct VSIn {
    float3 pos : POSITION;
    float3 nrm : NORMAL;
    float2 uv  : TEXCOORD0;
};

struct PSIn {
    float4 pos  : SV_POSITION;
    float3 sdir : TEXCOORD0;
    float2 uv   : TEXCOORD1;
};

PSIn vs_main(VSIn i) {
    PSIn o;
    // Exact HOI4 `border.shader:95`: push slightly toward camera to avoid terrain Z-fighting!
    float3 toCam = normalize(gCamPosBias.xyz - i.pos);
    float3 p = i.pos + toCam * gCamPosBias.w;
    o.pos  = mul(float4(p, 1.0), gViewProj);
    o.sdir = normalize(i.nrm);
    o.uv   = i.uv;
    return o;
}

float4 ps_main(PSIn i) : SV_TARGET {
    // Strip texture contains 3 horizontal bands (country / dashed state / hairline province)
    float rowMin = gStyleParams.z / 3.0 + 0.015;
    float rowMax = (gStyleParams.z + 1.0) / 3.0 - 0.015;
    float vTex = lerp(rowMin, rowMax, saturate(i.uv.x));
    float uTex = i.uv.y * gStyleParams.x;

    float4 vColor = gBorderDiffuse.Sample(gBorderSamp, float2(uTex, vTex));
    vColor.rgb *= gStyleParams.w;

    // Exact HOI4 `border.shader:133-134` pulsing selection highlight!
    float vPulseFactor = saturate(smoothstep(0.0, 1.0, (0.8 - abs(i.uv.x - 0.5)) + sin(gSunDirTime.w * 3.0) * 0.15)) * gSelColor.a;
    vColor.rgb = saturate(vColor.rgb + gSelColor.rgb * saturate(vPulseFactor - vColor.a * 0.25));

    // Gentle day/night modulation (`border.shader:144`)
    float ndl = dot(normalize(i.sdir), normalize(gSunDirTime.xyz));
    float dayFac = smoothstep(-0.25, 0.25, ndl);
    vColor.rgb *= lerp(0.68, 1.0, dayFac);

    float outA = max(vColor.a, vPulseFactor * 0.92) * gStyleParams.y;
    if (outA < 0.01) discard;
    return float4(vColor.rgb, saturate(outA));
}
)HLSL";

static const char* kLandmarkHlsl = R"HLSL(
// PL_NO_GLOBE_HOOK
cbuffer LandmarkCB : register(b0) {
    float4x4 gWorld;
    float4x4 gViewProj;
    float4   gSunDir;
    float4   gColor;
    float4   gCamPos;
};

struct VSIn {
    float3 pos   : POSITION;
    float3 nrm   : NORMAL;
    float3 color : COLOR;
};

struct PSIn {
    float4 pos   : SV_POSITION;
    float3 wpos  : TEXCOORD0;
    float3 wnrm  : TEXCOORD1;
    float3 vcol  : TEXCOORD2;
};

PSIn vs_main(VSIn i) {
    PSIn o;
    float4 wp = mul(float4(i.pos, 1.0), gWorld);
    o.wpos = wp.xyz;
    o.pos = mul(wp, gViewProj);
    o.wnrm = normalize(mul(float4(i.nrm, 0.0), gWorld).xyz);
    o.vcol = i.color;
    return o;
}

float4 ps_main(PSIn i) : SV_TARGET {
    float3 N = normalize(i.wnrm);
    float3 L = normalize(gSunDir.xyz);
    float3 V = normalize(gCamPos.xyz - i.wpos);
    float3 H = normalize(L + V);
    float ndl = saturate(dot(N, L));
    float spec = pow(saturate(dot(N, H)), 28.0) * ndl;
    // Negative vcol.r sentinel (-1.0) marks nation-colored trim/beacon parts!
    float3 baseCol = (i.vcol.r < -0.5) ? gColor.rgb : i.vcol;
    float3 hemi = lerp(float3(0.24, 0.27, 0.34), float3(0.42, 0.44, 0.48), saturate(N.y * 0.5 + 0.5));
    float3 col = baseCol * (hemi + float3(0.95, 0.93, 0.88) * ndl) + float3(0.32, 0.34, 0.38) * spec;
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

// Seamless periodic 2D value noise on [0..period) x [0..period) for tileable 4x4 terrain atlas
float periodic_hash(int x, int y, int period, uint32_t seed) {
    const int px = ((x % period) + period) % period;
    const int py = ((y % period) + period) % period;
    uint32_t h = static_cast<uint32_t>(px * 374761393 + py * 668265263) ^ seed;
    h = (h ^ (h >> 13)) * 1274126177u;
    h ^= (h >> 16);
    return static_cast<float>(h & 0xFFFFu) / 65535.0f;
}

float periodic_noise(float u, float v, int period, uint32_t seed) {
    const float fx = u * static_cast<float>(period);
    const float fy = v * static_cast<float>(period);
    const int ix = static_cast<int>(std::floor(fx));
    const int iy = static_cast<int>(std::floor(fy));
    const float tx = fx - static_cast<float>(ix);
    const float ty = fy - static_cast<float>(iy);
    const float sx = tx * tx * (3.0f - 2.0f * tx);
    const float sy = ty * ty * (3.0f - 2.0f * ty);
    const float a = periodic_hash(ix,     iy,     period, seed);
    const float b = periodic_hash(ix + 1, iy,     period, seed);
    const float c = periodic_hash(ix,     iy + 1, period, seed);
    const float d = periodic_hash(ix + 1, iy + 1, period, seed);
    return lerpf(lerpf(a, b, sx), lerpf(c, d, sx), sy);
}

float periodic_fbm(float u, float v, int base_period, int octaves, uint32_t seed) {
    float sum = 0.0f, amp = 0.5f, norm = 0.0f;
    int p = base_period;
    for (int o = 0; o < octaves; ++o) {
        sum += periodic_noise(u, v, p, seed + static_cast<uint32_t>(o * 977)) * amp;
        norm += amp;
        amp *= 0.5f;
        p *= 2;
    }
    return sum / std::max(norm, 1e-5f);
}

// Build HOI4-compatible 1024x1024 4x4 Terrain Diffuse + Normal Atlas with 6 per-tile mip levels!
bool create_hoi4_lunar_terrain_atlases(ID3D11Device* dev,
                                       ID3D11ShaderResourceView*& out_diff_srv,
                                       ID3D11ShaderResourceView*& out_nrm_srv) {
    constexpr int kAtlasSize = 1024;
    constexpr int kTileSize  = 256;
    constexpr int kMips      = 6; // 1024 -> 512 -> 256 -> 128 -> 64 -> 32 (tile 256 -> 8, zero bleed!)

    std::vector<std::vector<uint8_t>> diff_mips(kMips);
    std::vector<std::vector<uint8_t>> nrm_mips(kMips);
    diff_mips[0].assign(static_cast<size_t>(kAtlasSize) * kAtlasSize * 4u, 255);
    nrm_mips[0].assign(static_cast<size_t>(kAtlasSize) * kAtlasSize * 4u, 128);

    std::vector<float> tile_h(static_cast<size_t>(kTileSize) * kTileSize, 0.5f);

    for (int tile_id = 0; tile_id < 16; ++tile_id) {
        const int logical = tile_id % 6;
        const int tx0 = (tile_id % 4) * kTileSize;
        const int ty0 = (tile_id / 4) * kTileSize;
        const uint32_t seed = 0x4C554E41u + static_cast<uint32_t>(logical * 7919);

        // Pre-seed ONLY 3-4 subtle varied weathered craters per tile (ZERO uniform polka-dot / bubble-wrap dimples!)
        struct MicroCrater { float cx, cy, r, depth; };
        std::vector<MicroCrater> craters;
        const int n_craters = (logical == 2) ? 5 : (logical == 1 ? 4 : 3);
        for (int c = 0; c < n_craters; ++c) {
            const float rx = periodic_hash(c, 1, 256, seed + 17);
            const float ry = periodic_hash(c, 2, 256, seed + 31);
            const float rr = (logical == 2) ? (0.07f + periodic_hash(c, 3, 256, seed + 53) * 0.14f)
                                            : (0.045f + periodic_hash(c, 3, 256, seed + 53) * 0.11f);
            craters.push_back({rx, ry, rr, (logical == 2) ? 0.24f : 0.13f});
        }

        for (int y = 0; y < kTileSize; ++y) {
            const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(kTileSize);
            for (int x = 0; x < kTileSize; ++x) {
                const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(kTileSize);
                const float n0 = periodic_fbm(u, v, 3, 4, seed + 7);
                const float n1 = periodic_fbm(u, v, 7, 4, seed);
                const float n2 = periodic_fbm(u, v, 19, 3, seed + 409);

                float h = 0.5f;
                if (logical == 0) {
                    // Mare Plains: smooth dark basaltic regolith with gentle Apollo mare undulations
                    h = 0.48f + (n0 - 0.5f) * 0.18f + (n1 - 0.5f) * 0.14f + (n2 - 0.5f) * 0.08f;
                } else if (logical == 1) {
                    // Lunar Highlands: organic rolling anorthosite regolith (ZERO bubble-wrap!)
                    h = 0.52f + (n0 - 0.5f) * 0.28f + (n1 - 0.5f) * 0.22f + (n2 - 0.5f) * 0.12f;
                } else if (logical == 2) {
                    // Impact Crater: broad terraced ejecta & dusty regolith
                    h = 0.50f + (n0 - 0.5f) * 0.24f + (n1 - 0.5f) * 0.20f + (n2 - 0.5f) * 0.11f;
                } else if (logical == 3) {
                    // Rille Canyon: smooth dark basaltic mare trough (ZERO crumpled-foil / Voronoi cracks!)
                    h = 0.46f + (n0 - 0.5f) * 0.22f + (n1 - 0.5f) * 0.16f + (n2 - 0.5f) * 0.09f;
                } else if (logical == 4) {
                    // Basalt Ridge: broad rolling highland massifs (ZERO scaly pebble noise!)
                    h = 0.50f + (n0 - 0.5f) * 0.34f + (n1 - 0.5f) * 0.20f + (n2 - 0.5f) * 0.10f;
                } else {
                    // Polar Ice: smooth frosted lunar regolith sheets
                    h = 0.50f + (n0 - 0.5f) * 0.20f + (n1 - 0.5f) * 0.14f + (n2 - 0.5f) * 0.08f;
                }

                // Stamp gentle weathered craters with smooth cosine bowls & soft rims
                for (const auto& cr : craters) {
                    float dx = u - cr.cx;
                    if (dx > 0.5f) dx -= 1.0f; else if (dx < -0.5f) dx += 1.0f;
                    float dy = v - cr.cy;
                    if (dy > 0.5f) dy -= 1.0f; else if (dy < -0.5f) dy += 1.0f;
                    const float d = std::hypot(dx, dy) / cr.r;
                    if (d < 1.35f) {
                        if (d < 0.85f) {
                            const float t = d / 0.85f;
                            h -= cr.depth * (1.0f - t * t) * (1.0f - t * t * 0.35f);
                        } else {
                            const float rim = 1.0f - std::fabs(d - 1.02f) / 0.33f;
                            h += cr.depth * 0.26f * std::max(0.0f, rim);
                        }
                    }
                }
                tile_h[static_cast<size_t>(y) * kTileSize + x] = clampf(h, 0.04f, 0.96f);
            }
        }

        // Write tile diffuse + normal into mip 0
        for (int y = 0; y < kTileSize; ++y) {
            const int ym = (y == 0) ? (kTileSize - 1) : (y - 1);
            const int yp = (y + 1 == kTileSize) ? 0 : (y + 1);
            for (int x = 0; x < kTileSize; ++x) {
                const int xm = (x == 0) ? (kTileSize - 1) : (x - 1);
                const int xp = (x + 1 == kTileSize) ? 0 : (x + 1);

                const float hc = tile_h[static_cast<size_t>(y) * kTileSize + x];
                const float hx = (tile_h[static_cast<size_t>(y) * kTileSize + xp] - tile_h[static_cast<size_t>(y) * kTileSize + xm]) * 3.0f;
                const float hy = (tile_h[static_cast<size_t>(yp) * kTileSize + x] - tile_h[static_cast<size_t>(ym) * kTileSize + x]) * 3.0f;
                const Vec3 nrm = normalize(Vec3{-hx, 1.0f, -hy});

                float r = hc, g = hc, b = hc, gloss = 0.22f, spec = 0.14f;
                if (logical == 0) {
                    // Mare Plains: smooth cool slate basalt
                    r = lerpf(0.30f, 0.48f, hc);
                    g = lerpf(0.31f, 0.49f, hc);
                    b = lerpf(0.34f, 0.53f, hc);
                    gloss = 0.28f; spec = 0.18f;
                } else if (logical == 1) {
                    // Highlands: warm silver-ash anorthosite
                    r = lerpf(0.42f, 0.68f, hc);
                    g = lerpf(0.41f, 0.67f, hc);
                    b = lerpf(0.41f, 0.66f, hc);
                    gloss = 0.15f; spec = 0.10f;
                } else if (logical == 2) {
                    // Impact Crater: natural dusty ejecta
                    r = lerpf(0.35f, 0.70f, hc);
                    g = lerpf(0.35f, 0.69f, hc);
                    b = lerpf(0.36f, 0.69f, hc);
                    gloss = 0.18f; spec = 0.14f;
                } else if (logical == 3) {
                    // Rille Canyon: smooth dark basaltic mare trough (harmonious with Mare Plains!)
                    r = lerpf(0.28f, 0.50f, hc);
                    g = lerpf(0.29f, 0.51f, hc);
                    b = lerpf(0.32f, 0.55f, hc);
                    gloss = 0.24f; spec = 0.16f;
                } else if (logical == 4) {
                    // Basalt Ridge: sculpted highland slopes
                    r = lerpf(0.36f, 0.66f, hc);
                    g = lerpf(0.36f, 0.65f, hc);
                    b = lerpf(0.37f, 0.65f, hc);
                    gloss = 0.17f; spec = 0.14f;
                } else {
                    // Polar Ice: HOI4 snow-like icy silver-cyan gloss
                    r = lerpf(0.50f, 0.76f, hc);
                    g = lerpf(0.58f, 0.80f, hc);
                    b = lerpf(0.68f, 0.86f, hc);
                    gloss = 0.56f; spec = 0.42f;
                }

                const size_t o = (static_cast<size_t>(ty0 + y) * kAtlasSize + static_cast<size_t>(tx0 + x)) * 4u;
                diff_mips[0][o + 0] = static_cast<uint8_t>(clampf(r, 0.0f, 1.0f) * 255.0f);
                diff_mips[0][o + 1] = static_cast<uint8_t>(clampf(g, 0.0f, 1.0f) * 255.0f);
                diff_mips[0][o + 2] = static_cast<uint8_t>(clampf(b, 0.0f, 1.0f) * 255.0f);
                diff_mips[0][o + 3] = static_cast<uint8_t>(clampf(gloss, 0.0f, 1.0f) * 255.0f);

                // HOI4 `pdxmap.shader` packs normal in `.rbg` = (x, z, y) * 0.5 + 0.5, `.a` = spec!
                nrm_mips[0][o + 0] = static_cast<uint8_t>(clampf(nrm.x * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f);
                nrm_mips[0][o + 1] = static_cast<uint8_t>(clampf(nrm.z * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f);
                nrm_mips[0][o + 2] = static_cast<uint8_t>(clampf(nrm.y * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f);
                nrm_mips[0][o + 3] = static_cast<uint8_t>(clampf(spec, 0.0f, 1.0f) * 255.0f);
            }
        }
    }

    // Build per-tile mip chain (downsamples strictly inside each tile boundary so ZERO seam bleed!)
    auto build_mips = [&](std::vector<std::vector<uint8_t>>& mips) {
        for (int m = 1; m < kMips; ++m) {
            const int prev_sz = kAtlasSize >> (m - 1);
            const int cur_sz  = kAtlasSize >> m;
            mips[m].resize(static_cast<size_t>(cur_sz) * cur_sz * 4u);
            for (int y = 0; y < cur_sz; ++y) {
                for (int x = 0; x < cur_sz; ++x) {
                    const int px = x * 2, py = y * 2;
                    for (int c = 0; c < 4; ++c) {
                        const uint32_t s =
                            mips[m - 1][(static_cast<size_t>(py) * prev_sz + px) * 4u + c] +
                            mips[m - 1][(static_cast<size_t>(py) * prev_sz + px + 1) * 4u + c] +
                            mips[m - 1][(static_cast<size_t>(py + 1) * prev_sz + px) * 4u + c] +
                            mips[m - 1][(static_cast<size_t>(py + 1) * prev_sz + px + 1) * 4u + c];
                        mips[m][(static_cast<size_t>(y) * cur_sz + x) * 4u + c] = static_cast<uint8_t>((s + 2u) >> 2);
                    }
                }
            }
        }
    };
    build_mips(diff_mips);
    build_mips(nrm_mips);

    auto upload_atlas = [&](const std::vector<std::vector<uint8_t>>& mips) -> ID3D11ShaderResourceView* {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = kAtlasSize;
        td.Height = kAtlasSize;
        td.MipLevels = kMips;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init[kMips]{};
        for (int m = 0; m < kMips; ++m) {
            init[m].pSysMem = mips[m].data();
            init[m].SysMemPitch = static_cast<UINT>((kAtlasSize >> m) * 4);
        }
        ID3D11Texture2D* tex = nullptr;
        if (FAILED(dev->CreateTexture2D(&td, init, &tex)) || !tex) return nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        dev->CreateShaderResourceView(tex, nullptr, &srv);
        tex->Release();
        return srv;
    };

    out_diff_srv = upload_atlas(diff_mips);
    out_nrm_srv  = upload_atlas(nrm_mips);
    return (out_diff_srv != nullptr && out_nrm_srv != nullptr);
}

// Create HOI4-style 3-band BorderDiffuse strip texture:
//   Row 0: Country Border (dark charcoal edges + crisp bright core, solid)
//   Row 1: State Border (HOI4 dashed semi-opaque border line)
//   Row 2: Province Border (delicate subtle hairline)
ID3D11ShaderResourceView* create_hoi4_border_strip_srv(ID3D11Device* dev) {
    constexpr int W = 128;
    constexpr int H = 96; // 3 rows of 32px each
    std::vector<uint8_t> rgba(static_cast<size_t>(W) * H * 4u, 0);

    for (int y = 0; y < H; ++y) {
        const int band = y / 32;
        const float v = (static_cast<float>(y % 32) + 0.5f) / 32.0f; // 0..1 across ribbon width
        const float dist_mid = std::fabs(v - 0.5f) * 2.0f;          // 0 at center, 1 at edge

        for (int x = 0; x < W; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(W);
            float r = 0.0f, g = 0.0f, b = 0.0f, a = 0.0f;

            if (band == 0) {
                // Country / Selection Border: sleek dark casing + bright metallic core (zero acute-corner dark pinch!)
                const float outer = 1.0f - smoothstep(0.56f, 0.88f, dist_mid);
                const float core  = 1.0f - smoothstep(0.14f, 0.44f, dist_mid);
                r = lerpf(0.05f, 0.42f, core);
                g = lerpf(0.05f, 0.41f, core);
                b = lerpf(0.07f, 0.40f, core);
                a = outer * 0.96f;
            } else if (band == 1) {
                // State Border: HOI4 high-contrast charcoal-black dashes with crisp pale rim (pops on BOTH highlands & maria!)
                const float dash_p = std::fmod(u * 2.0f, 1.0f);
                const float dash = smoothstep(0.06f, 0.14f, dash_p) * (1.0f - smoothstep(0.62f, 0.70f, dash_p));
                const float outer = 1.0f - smoothstep(0.52f, 0.88f, dist_mid);
                const float core  = 1.0f - smoothstep(0.18f, 0.50f, dist_mid);
                r = lerpf(0.74f, 0.06f, core);
                g = lerpf(0.77f, 0.07f, core);
                b = lerpf(0.82f, 0.09f, core);
                a = outer * dash * 0.95f;
            } else {
                // Province Border: delicate HOI4 subtle dark hairline (clearly subordinate to dashed state & bold country borders!)
                const float outer = 1.0f - smoothstep(0.18f, 0.58f, dist_mid);
                const float core  = 1.0f - smoothstep(0.04f, 0.24f, dist_mid);
                r = lerpf(0.16f, 0.08f, core);
                g = lerpf(0.18f, 0.09f, core);
                b = lerpf(0.22f, 0.11f, core);
                a = outer * 0.56f;
            }

            const size_t o = (static_cast<size_t>(y) * W + x) * 4u;
            rgba[o + 0] = static_cast<uint8_t>(clampf(r, 0.0f, 1.0f) * 255.0f);
            rgba[o + 1] = static_cast<uint8_t>(clampf(g, 0.0f, 1.0f) * 255.0f);
            rgba[o + 2] = static_cast<uint8_t>(clampf(b, 0.0f, 1.0f) * 255.0f);
            rgba[o + 3] = static_cast<uint8_t>(clampf(a, 0.0f, 1.0f) * 255.0f);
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
    D3D11_SUBRESOURCE_DATA init{rgba.data(), static_cast<UINT>(W * 4), 0};
    ID3D11Texture2D* tex = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, &init, &tex)) || !tex) return nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    dev->CreateShaderResourceView(tex, nullptr, &srv);
    tex->Release();
    return srv;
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
                float lum = lerpf(0.64f, 0.29f, mare) + (h - 0.35f) * 0.22f + (micro - 0.5f) * 0.14f + ejecta;
                lum = clampf(lum, 0.18f, 0.90f);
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
    D3D11_SUBRESOURCE_DATA init{rgba.data(), W * 4u, 0};

    ID3D11Texture2D* tex = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, &init, &tex)) || !tex) return nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    dev->CreateShaderResourceView(tex, nullptr, &srv);
    tex->Release();
    return srv;
}

ID3D11ShaderResourceView* create_terrain_id_map_srv(ID3D11Device* dev, const LunarTopology& topo) {
    const int W = topo.map_width();
    const int H = topo.map_height();
    if (W <= 0 || H <= 0) return nullptr;
    const size_t lut_sz = static_cast<size_t>(topo.max_province_id()) + 1u;
    std::vector<uint8_t> terr_of(lut_sz, 0u);
    for (const auto& pr : topo.provinces()) {
        if (pr.id < lut_sz) terr_of[pr.id] = static_cast<uint8_t>(pr.terrain);
    }
    std::vector<uint8_t> data(static_cast<size_t>(W) * static_cast<size_t>(H), 0u);
    const auto& id_map = topo.id_map();
    for (size_t i = 0; i < data.size() && i < id_map.size(); ++i) {
        const uint16_t pid = id_map[i];
        data[i] = (pid < lut_sz) ? terr_of[pid] : 0u;
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(W);
    td.Height = static_cast<UINT>(H);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{data.data(), static_cast<UINT>(W), 0};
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
    if (positions.empty()) return false;

    // Normalize OBJ base cleanly to y = 0 and verify outward DX11 LH clockwise winding!
    float min_y = 1e9f, max_y = -1e9f;
    for (const auto& p : positions) {
        min_y = std::min(min_y, p.y);
        max_y = std::max(max_y, p.y);
    }
    const float h_span = std::max(0.05f, max_y - min_y);
    const float norm_s = 1.0f / h_span;

    float signed_vol = 0.0f;
    for (size_t i = 0; i + 2 < out_verts.size(); i += 3) {
        Vec3 a{(out_verts[i + 0].pos[0]) * norm_s, (out_verts[i + 0].pos[1] - min_y) * norm_s, (out_verts[i + 0].pos[2]) * norm_s};
        Vec3 b{(out_verts[i + 1].pos[0]) * norm_s, (out_verts[i + 1].pos[1] - min_y) * norm_s, (out_verts[i + 1].pos[2]) * norm_s};
        Vec3 c{(out_verts[i + 2].pos[0]) * norm_s, (out_verts[i + 2].pos[1] - min_y) * norm_s, (out_verts[i + 2].pos[2]) * norm_s};
        out_verts[i + 0].pos[0] = a.x; out_verts[i + 0].pos[1] = a.y; out_verts[i + 0].pos[2] = a.z;
        out_verts[i + 1].pos[0] = b.x; out_verts[i + 1].pos[1] = b.y; out_verts[i + 1].pos[2] = b.z;
        out_verts[i + 2].pos[0] = c.x; out_verts[i + 2].pos[1] = c.y; out_verts[i + 2].pos[2] = c.z;
        signed_vol += dot(a, cross(b, c));
    }
    // Standard right-handed OBJ CCW faces have negative DX11 LH signed volume -> flip winding & outward normals!
    const bool flip_winding = (signed_vol < 0.0f);
    for (size_t i = 0; i + 2 < out_verts.size(); i += 3) {
        if (flip_winding) std::swap(out_verts[i + 1], out_verts[i + 2]);
        const Vec3 a{out_verts[i + 0].pos[0], out_verts[i + 0].pos[1], out_verts[i + 0].pos[2]};
        const Vec3 b{out_verts[i + 1].pos[0], out_verts[i + 1].pos[1], out_verts[i + 1].pos[2]};
        const Vec3 c{out_verts[i + 2].pos[0], out_verts[i + 2].pos[1], out_verts[i + 2].pos[2]};
        const Vec3 n = normalize(cross(b - a, c - a));
        for (size_t k = 0; k < 3; ++k) {
            out_verts[i + k].normal[0] = n.x;
            out_verts[i + k].normal[1] = n.y;
            out_verts[i + k].normal[2] = n.z;
        }
    }

    // Add a clean 12-sided metallic landing pad plinth anchoring the structure solidly into curved terrain!
    constexpr int kSides = 12;
    const float r_pad = 0.44f, y0 = -0.14f, y1 = 0.04f;
    for (int s = 0; s < kSides; ++s) {
        const float a0 = (static_cast<float>(s) / kSides) * kTwoPi;
        const float a1 = (static_cast<float>(s + 1) / kSides) * kTwoPi;
        const Vec3 p0{std::cos(a0) * r_pad, y0, std::sin(a0) * r_pad};
        const Vec3 p1{std::cos(a1) * r_pad, y0, std::sin(a1) * r_pad};
        const Vec3 p2{std::cos(a0) * r_pad, y1, std::sin(a0) * r_pad};
        const Vec3 p3{std::cos(a1) * r_pad, y1, std::sin(a1) * r_pad};
        auto emit_tri = [&](const Vec3& u, const Vec3& v, const Vec3& w) {
            const Vec3 n = normalize(cross(v - u, w - u));
            out_verts.push_back({{u.x, u.y, u.z}, {n.x, n.y, n.z}});
            out_verts.push_back({{v.x, v.y, v.z}, {n.x, n.y, n.z}});
            out_verts.push_back({{w.x, w.y, w.z}, {n.x, n.y, n.z}});
        };
        emit_tri(p0, p2, p1);
        emit_tri(p1, p2, p3);
        emit_tri({0.0f, y1, 0.0f}, p3, p2);
    }
    return !out_verts.empty();
}

// Build verified watertight, multi-material architectural 3D lunar installations with 100% outward CW LH winding!
void build_fallback_landmark_mesh(LunarLandmarkKind kind, std::vector<ObjVertex>& out_verts) {
    out_verts.clear();
    // In Direct3D LH (FrontCounterClockwise = FALSE), CLOCKWISE when viewed from outside = cross(b-a, c-a) points OUTWARD!
    auto add_tri = [&](const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& ref_out, const Vec3& col) {
        Vec3 n = cross(b - a, c - a);
        const float nl = length(n);
        if (nl < 1e-6f) return;
        n = n * (1.0f / nl);
        if (dot(n, ref_out) < 0.0f) {
            n = n * -1.0f;
            out_verts.push_back({{a.x, a.y, a.z}, {n.x, n.y, n.z}, {col.x, col.y, col.z}});
            out_verts.push_back({{c.x, c.y, c.z}, {n.x, n.y, n.z}, {col.x, col.y, col.z}});
            out_verts.push_back({{b.x, b.y, b.z}, {n.x, n.y, n.z}, {col.x, col.y, col.z}});
        } else {
            out_verts.push_back({{a.x, a.y, a.z}, {n.x, n.y, n.z}, {col.x, col.y, col.z}});
            out_verts.push_back({{b.x, b.y, b.z}, {n.x, n.y, n.z}, {col.x, col.y, col.z}});
            out_verts.push_back({{c.x, c.y, c.z}, {n.x, n.y, n.z}, {col.x, col.y, col.z}});
        }
    };
    auto add_frustum = [&](int sides, float r0, float r1, float y0, float y1, const Vec3& col,
                           float ox = 0.0f, float oz = 0.0f, bool cap_top = true) {
        for (int i = 0; i < sides; ++i) {
            const float a0 = (static_cast<float>(i) / sides) * kTwoPi;
            const float a1 = (static_cast<float>(i + 1) / sides) * kTwoPi;
            const float am = 0.5f * (a0 + a1);
            const Vec3 out_side = normalize(Vec3{std::cos(am), 0.12f, std::sin(am)});
            Vec3 p0{ox + std::cos(a0) * r0, y0, oz + std::sin(a0) * r0};
            Vec3 p1{ox + std::cos(a1) * r0, y0, oz + std::sin(a1) * r0};
            Vec3 p2{ox + std::cos(a0) * r1, y1, oz + std::sin(a0) * r1};
            Vec3 p3{ox + std::cos(a1) * r1, y1, oz + std::sin(a1) * r1};
            add_tri(p0, p2, p1, out_side, col);
            add_tri(p1, p2, p3, out_side, col);
            if (cap_top && r1 > 0.001f) {
                add_tri({ox, y1, oz}, p2, p3, {0.0f, 1.0f, 0.0f}, col);
            }
        }
    };
    auto add_dome = [&](int segs, int rings, float radius, float base_y, const Vec3& col,
                        float ox = 0.0f, float oz = 0.0f) {
        for (int r = 0; r < rings; ++r) {
            const float t0 = (static_cast<float>(r) / rings) * (0.5f * kPi);
            const float t1 = (static_cast<float>(r + 1) / rings) * (0.5f * kPi);
            const float y0 = base_y + std::sin(t0) * radius;
            const float y1 = base_y + std::sin(t1) * radius;
            const float r0 = std::cos(t0) * radius;
            const float r1 = std::cos(t1) * radius;
            for (int i = 0; i < segs; ++i) {
                const float a0 = (static_cast<float>(i) / segs) * kTwoPi;
                const float a1 = (static_cast<float>(i + 1) / segs) * kTwoPi;
                const float am = 0.5f * (a0 + a1);
                const float tm = 0.5f * (t0 + t1);
                const Vec3 out_d = normalize(Vec3{std::cos(tm) * std::cos(am), std::sin(tm), std::cos(tm) * std::sin(am)});
                Vec3 p0{ox + std::cos(a0) * r0, y0, oz + std::sin(a0) * r0};
                Vec3 p1{ox + std::cos(a1) * r0, y0, oz + std::sin(a1) * r0};
                if (r + 1 == rings) {
                    add_tri(p0, {ox, base_y + radius, oz}, p1, out_d, col);
                } else {
                    Vec3 p2{ox + std::cos(a0) * r1, y1, oz + std::sin(a0) * r1};
                    Vec3 p3{ox + std::cos(a1) * r1, y1, oz + std::sin(a1) * r1};
                    add_tri(p0, p2, p1, out_d, col);
                    add_tri(p1, p2, p3, out_d, col);
                }
            }
        }
    };
    auto add_box = [&](float cx, float cy, float cz, float hx, float hy, float hz, const Vec3& col) {
        Vec3 v[8] = {
            {cx - hx, cy - hy, cz - hz}, {cx + hx, cy - hy, cz - hz},
            {cx + hx, cy + hy, cz - hz}, {cx - hx, cy + hy, cz - hz},
            {cx - hx, cy - hy, cz + hz}, {cx + hx, cy - hy, cz + hz},
            {cx + hx, cy + hy, cz + hz}, {cx - hx, cy + hy, cz + hz}
        };
        auto quad = [&](int a, int b, int c, int d, const Vec3& out) {
            add_tri(v[a], v[b], v[c], out, col);
            add_tri(v[a], v[c], v[d], out, col);
        };
        quad(3, 2, 6, 7, {0, 1, 0});   // +Y top
        quad(0, 1, 2, 3, {0, 0, -1});  // -Z
        quad(5, 4, 7, 6, {0, 0, 1});   // +Z
        quad(1, 5, 6, 2, {1, 0, 0});   // +X
        quad(4, 0, 3, 7, {-1, 0, 0});  // -X
    };

    const Vec3 kShadowRim  = {0.11f, 0.12f, 0.14f}; // Subtle grounded contact shadow ring
    const Vec3 kPadSlate   = {0.28f, 0.30f, 0.34f}; // Reinforced dark concrete landing pad
    const Vec3 kHullWhite  = {0.84f, 0.86f, 0.90f}; // Titanium-white pressurized module / dome
    const Vec3 kGoldFoil   = {0.88f, 0.70f, 0.24f}; // Apollo Kapton gold thermal blanket
    const Vec3 kSteelGrey  = {0.54f, 0.57f, 0.62f}; // Brushed aerospace steel truss
    const Vec3 kSolarBlue  = {0.14f, 0.28f, 0.56f}; // Photovoltaic solar wing panels
    const Vec3 kNationTrim = {-1.0f, -1.0f, -1.0f}; // Sentinel -> uses owner's HOI4 country color!

    switch (kind) {
        case LunarLandmarkKind::Lander:
            // Ground contact shadow + dark octagonal pad + gold Kapton descent stage + white ascent cabin + 4 legs + nation beacon
            add_frustum(14, 0.56f, 0.54f, -0.02f, 0.015f, kShadowRim);
            add_frustum(12, 0.45f, 0.42f,  0.00f, 0.07f,  kPadSlate);
            add_frustum(8,  0.27f, 0.24f,  0.07f, 0.28f,  kGoldFoil);
            add_frustum(8,  0.20f, 0.16f,  0.28f, 0.50f,  kHullWhite);
            add_frustum(8,  0.16f, 0.12f,  0.50f, 0.57f,  kNationTrim);
            add_frustum(6,  0.03f, 0.015f, 0.57f, 0.74f,  kSteelGrey);
            for (int k = 0; k < 4; ++k) {
                const float ang = (static_cast<float>(k) + 0.5f) * 0.5f * kPi;
                add_frustum(6, 0.065f, 0.035f, 0.06f, 0.24f, kSteelGrey, std::cos(ang) * 0.31f, std::sin(ang) * 0.31f);
            }
            break;
        case LunarLandmarkKind::OutpostDome:
            // Ground shadow + dark pad + bright geodesic habitat dome + twin solar wings + nation collar + comms mast
            add_frustum(14, 0.60f, 0.58f, -0.02f, 0.015f, kShadowRim);
            add_frustum(12, 0.48f, 0.45f,  0.00f, 0.08f,  kPadSlate);
            add_frustum(12, 0.37f, 0.36f,  0.08f, 0.14f,  kNationTrim);
            add_dome(14, 5, 0.34f, 0.13f, kHullWhite);
            add_box( 0.42f, 0.14f, 0.0f, 0.16f, 0.02f, 0.10f, kSolarBlue);
            add_box(-0.42f, 0.14f, 0.0f, 0.16f, 0.02f, 0.10f, kSolarBlue);
            add_frustum(6, 0.03f, 0.015f, 0.08f, 0.64f, kSteelGrey, 0.26f, -0.22f);
            break;
        case LunarLandmarkKind::MassDriver:
            // Ground shadow + dark concrete plinth + twin steel rails + nation-colored capacitor core + launch tower
            add_frustum(12, 0.54f, 0.52f, -0.02f, 0.015f, kShadowRim);
            add_frustum(8,  0.43f, 0.39f,  0.00f, 0.08f,  kPadSlate);
            add_box(0.0f, 0.17f,  0.14f, 0.28f, 0.09f, 0.06f, kSteelGrey);
            add_box(0.0f, 0.17f, -0.14f, 0.28f, 0.09f, 0.06f, kSteelGrey);
            add_box(0.0f, 0.16f,  0.00f, 0.22f, 0.07f, 0.08f, kNationTrim);
            add_frustum(6, 0.10f, 0.06f, 0.08f, 0.80f, kHullWhite, 0.0f, 0.0f);
            add_box(0.18f, 0.44f, 0.0f, 0.20f, 0.05f, 0.06f, kSolarBlue);
            break;
        case LunarLandmarkKind::LunarRover:
        default:
            add_frustum(12, 0.48f, 0.46f, -0.02f, 0.015f, kShadowRim);
            add_frustum(10, 0.38f, 0.35f,  0.00f, 0.05f,  kPadSlate);
            add_box(0.0f, 0.15f, 0.0f, 0.24f, 0.09f, 0.15f, kHullWhite);
            add_box(0.13f, 0.25f, 0.0f, 0.10f, 0.06f, 0.11f, kNationTrim);
            add_frustum(6, 0.03f, 0.015f, 0.25f, 0.52f, kGoldFoil, -0.10f, 0.0f);
            break;
    }
}

Mat4 build_surface_frame_matrix(const Vec3& pos, const Vec3& up_unit, float scale) {
    Vec3 ref{0.0f, 1.0f, 0.0f};
    if (std::fabs(dot(up_unit, ref)) > 0.96f) ref = {1.0f, 0.0f, 0.0f};
    const Vec3 right = normalize(cross(ref, up_unit));
    // CRITICAL: cross(right, up_unit) preserves det = +1 (pure right-handed rotation, NEVER inside-out mirror!)
    const Vec3 fwd = normalize(cross(right, up_unit));
    Mat4 m = Mat4::identity();
    m.m[0]  = right.x * scale;   m.m[1]  = right.y * scale;   m.m[2]  = right.z * scale;
    m.m[4]  = up_unit.x * scale; m.m[5]  = up_unit.y * scale; m.m[6]  = up_unit.z * scale;
    m.m[8]  = fwd.x * scale;     m.m[9]  = fwd.y * scale;     m.m[10] = fwd.z * scale;
    m.m[12] = pos.x;             m.m[13] = pos.y;             m.m[14] = pos.z;
    return m;
}

#endif // _WIN32

void run_chamfer_34(std::vector<uint16_t>& d, int W, int H) {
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
}

} // namespace

// Legacy 1024x512 helper kept for API/test continuity
void LunarRenderer::bake_hoi4_gradient_border_field(const LunarTopology& topo,
                                                    std::vector<uint8_t>& out_rgba) {
    const int W = topo.map_width();
    const int H = topo.map_height();
    const size_t N = static_cast<size_t>(W) * static_cast<size_t>(H);
    const auto& id_map = topo.id_map();
    if (W <= 0 || H <= 0 || id_map.size() < N) {
        out_rgba.clear();
        return;
    }

    const size_t lut_sz = static_cast<size_t>(topo.max_province_id()) + 1u;
    std::vector<uint16_t> state_of(lut_sz, 0u);
    std::vector<uint32_t> owner_of(lut_sz, 0u);
    for (const auto& pr : topo.provinces()) {
        if (pr.id < lut_sz) {
            state_of[pr.id] = pr.state_id;
            owner_of[pr.id] = hash_owner_id(pr.owner_tag);
        }
    }

    constexpr uint16_t kInf = 6000;
    std::vector<uint16_t> c_dist(N, kInf);
    std::vector<uint16_t> s_dist(N, kInf);
    std::vector<uint8_t>  p_edge(N, 0);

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

    run_chamfer_34(c_dist, W, H);
    run_chamfer_34(s_dist, W, H);

    out_rgba.resize(N * 4u);
    constexpr float kCountrySpan = 16.0f * 3.0f;
    constexpr float kStateSpan   = 5.0f * 3.0f;
    for (size_t i = 0; i < N; ++i) {
        const float cd = clampf(static_cast<float>(c_dist[i]) / kCountrySpan, 0.0f, 1.0f);
        const float sd = clampf(static_cast<float>(s_dist[i]) / kStateSpan, 0.0f, 1.0f);
        out_rgba[i * 4u + 0] = static_cast<uint8_t>(cd * 255.0f);
        out_rgba[i * 4u + 1] = static_cast<uint8_t>(sd * 255.0f);
        out_rgba[i * 4u + 2] = p_edge[i];
        out_rgba[i * 4u + 3] = (owner_of[id_map[i]] != 0) ? 255u : 0u;
    }
}

// =============================================================================
// Exact 2048x1024 HOI4 Dual-Channel GradientBorderChannel1 & GradientBorderChannel2 Baker!
//   Channel 1 (RGBA8):
//     RGB = Country/Mode Color (with 3-texel exterior flood so 9-tap never bleeds black!)
//     A   = HOI4 Distance Field matching `standardfuncsgfx.fxh:840-928`:
//           0.000 = deep interior -> 0.952 = inner edge -> 0.968 = HOI4 `vThick` dark rim
//           -> 0.973 = `GB_OUTLINE_CUTOFF` -> 1.000 = outside/unclaimed!
//   Channel 2 (RGBA8):
//     R   = State frontier distance ramp
//     G   = `TranspA` (1.0 inside claimed territory / mode overlay, 0.0 unclaimed)
//     B   = FX Pulse channel (0.0 normal)
//     A   = Night-side Lunar Colony CityLights mask around claimed outposts!
// =============================================================================
void LunarRenderer::bake_hoi4_dual_gradient_borders(const LunarTopology& topo,
                                                    LunarMapMode map_mode,
                                                    std::vector<uint8_t>& out_ch1_rgba,
                                                    std::vector<uint8_t>& out_ch2_rgba) {
    constexpr int W  = kGBWidth;
    constexpr int H  = kGBHeight;
    const int SW = topo.map_width();
    const int SH = topo.map_height();
    constexpr size_t N = static_cast<size_t>(W) * static_cast<size_t>(H);
    const auto& id_map = topo.id_map();
    if (SW <= 0 || SH <= 0 || id_map.size() < static_cast<size_t>(SW) * static_cast<size_t>(SH)) {
        out_ch1_rgba.assign(N * 4u, 0u);
        out_ch2_rgba.assign(N * 4u, 0u);
        return;
    }

    const size_t lut_sz = static_cast<size_t>(topo.max_province_id()) + 1u;
    std::vector<uint32_t> group_of(lut_sz, 0u);
    std::vector<uint32_t> color_of(lut_sz, 0u);
    std::vector<float>    thick_of(lut_sz, 16.0f);
    std::unordered_map<uint32_t, uint32_t> group_area;

    for (const auto& pr : topo.provinces()) {
        if (pr.id >= lut_sz) continue;
        if (map_mode == LunarMapMode::Political) {
            const uint32_t ow = hash_owner_id(pr.owner_tag);
            group_of[pr.id] = ow;
            color_of[pr.id] = (ow != 0) ? pr.owner_color_abgr : 0u;
            if (ow != 0) group_area[ow] += pr.pixel_area;
        } else if (map_mode == LunarMapMode::Terrain) {
            const uint32_t tid = static_cast<uint32_t>(pr.terrain) + 1u;
            group_of[pr.id] = tid;
            color_of[pr.id] = lunar_terrain_color_abgr(pr.terrain);
            group_area[tid] += pr.pixel_area;
        } else {
            // Resource heatmap grouped by state for crisp HOI4 supply/resource style gradients
            const uint32_t sid = pr.state_id;
            group_of[pr.id] = sid;
            color_of[pr.id] = resource_heatmap_abgr(pr.resources);
            group_area[sid] += pr.pixel_area;
        }
    }

    // Exact HOI4 area-adaptive border thickness (normalized across arbitrary provinces.bmp dimensions!)
    const float area_norm = (1024.0f * 512.0f) / std::max(1.0f, static_cast<float>(SW) * static_cast<float>(SH));
    for (const auto& pr : topo.provinces()) {
        if (pr.id >= lut_sz) continue;
        const uint32_t g = group_of[pr.id];
        if (g == 0) {
            thick_of[pr.id] = 16.0f;
            continue;
        }
        const float area = static_cast<float>(group_area[g]) * area_norm;
        const float t = clampf((area - 350.0f) / (14000.0f - 350.0f), 0.0f, 1.0f);
        thick_of[pr.id] = lerpf(18.0f, 38.0f, t); // Lush, unmistakable HOI4 inward-fading political border ribbon!
    }

    // Supersampled / resampled group map with diagonal corner smoothing (works for ANY provinces.bmp resolution!)
    std::vector<uint16_t> pid_hi(N, 0);
    std::vector<uint32_t> grp_hi(N, 0);
    for (int y = 0; y < H; ++y) {
        const int sy = std::clamp((y * SH) / H, 0, SH - 1);
        const int sy2 = std::clamp(sy + ((y & 1) ? 1 : -1), 0, SH - 1);
        const size_t srow  = static_cast<size_t>(sy) * static_cast<size_t>(SW);
        const size_t srow2 = static_cast<size_t>(sy2) * static_cast<size_t>(SW);
        const size_t drow  = static_cast<size_t>(y) * static_cast<size_t>(W);
        for (int x = 0; x < W; ++x) {
            const int sx = std::clamp((x * SW) / W, 0, SW - 1);
            const int sx2 = ((sx + ((x & 1) ? 1 : -1)) + SW) % SW;
            const uint16_t c  = id_map[srow + static_cast<size_t>(sx)];
            const uint16_t h1 = id_map[srow + static_cast<size_t>(sx2)];
            const uint16_t v1 = id_map[srow2 + static_cast<size_t>(sx)];
            // Classic Scale2x / EPX corner rounding on group boundaries!
            const uint32_t gc = (c < lut_sz) ? group_of[c] : 0u;
            const uint32_t gh = (h1 < lut_sz) ? group_of[h1] : 0u;
            const uint32_t gv = (v1 < lut_sz) ? group_of[v1] : 0u;
            uint16_t pick = c;
            if (gh == gv && gh != gc) {
                pick = h1;
            }
            pid_hi[drow + static_cast<size_t>(x)] = pick;
            grp_hi[drow + static_cast<size_t>(x)] = (pick < lut_sz) ? group_of[pick] : 0u;
        }
    }

    // Seed country/group interior distance transform (distance in 2048x1024 texels from any different group)
    constexpr uint16_t kInf = 12000;
    std::vector<uint16_t> dist_in(N, kInf);
    for (int y = 0; y < H; ++y) {
        const size_t row   = static_cast<size_t>(y) * W;
        const size_t row_u = static_cast<size_t>(std::max(0, y - 1)) * W;
        const size_t row_d = static_cast<size_t>(std::min(H - 1, y + 1)) * W;
        for (int x = 0; x < W; ++x) {
            const uint32_t g = grp_hi[row + x];
            if (g == 0) {
                dist_in[row + x] = 0;
                continue;
            }
            const int xl = (x == 0) ? (W - 1) : (x - 1);
            const int xr = (x == W - 1) ? 0 : (x + 1);
            if (grp_hi[row + xl] != g || grp_hi[row + xr] != g ||
                grp_hi[row_u + x] != g || grp_hi[row_d + x] != g) {
                dist_in[row + x] = 0;
            }
        }
    }
    run_chamfer_34(dist_in, W, H);

    // Prepare Channel 1 & Channel 2
    out_ch1_rgba.assign(N * 4u, 0);
    out_ch2_rgba.assign(N * 4u, 0);

    // Encode HOI4 Alpha + Country Color + TranspA
    const uint8_t transp_val = (map_mode == LunarMapMode::Political) ? 255u : 158u;
    for (size_t i = 0; i < N; ++i) {
        const uint16_t pid = pid_hi[i];
        const uint32_t g = grp_hi[i];
        if (g == 0) {
            out_ch1_rgba[i * 4u + 3] = 255u; // Exact HOI4 outside = 1.0 (> GB_OUTLINE_CUTOFF 0.973)
            out_ch2_rgba[i * 4u + 1] = 0u;   // TranspA = 0.0
            continue;
        }

        float cr = 0, cg = 0, cb = 0, ca = 0;
        unpack_abgr(color_of[pid], cr, cg, cb, ca);
        // Slightly boost saturation to match HOI4's iconic rich political map tones
        if (map_mode == LunarMapMode::Political) {
            const float lum = cr * 0.299f + cg * 0.587f + cb * 0.114f;
            cr = clampf(lerpf(lum, cr, 1.24f), 0.0f, 1.0f);
            cg = clampf(lerpf(lum, cg, 1.24f), 0.0f, 1.0f);
            cb = clampf(lerpf(lum, cb, 1.24f), 0.0f, 1.0f);
        }

        const float d_px = static_cast<float>(dist_in[i]) / 3.0f;
        const float span = thick_of[pid];

        // Exact HOI4 `Alpha` encoding:
        //   d_px <= 2.6 -> 0.971..0.954 (inside [0.9524, 0.973] -> activates HOI4's `vThick` darkened outer frontier rim!)
        //   d_px > 2.6  -> smoothly decays 0.952 -> 0.0 over `span` texels for authentic lush HOI4 gradient borders!
        float alpha = 0.0f;
        if (d_px <= 2.6f) {
            alpha = lerpf(0.971f, 0.954f, d_px / 2.6f);
        } else {
            const float u = clampf((d_px - 2.6f) / std::max(6.0f, span), 0.0f, 1.0f);
            alpha = 0.952f * std::pow(1.0f - u, 0.85f);
        }

        out_ch1_rgba[i * 4u + 0] = static_cast<uint8_t>(cr * 255.0f);
        out_ch1_rgba[i * 4u + 1] = static_cast<uint8_t>(cg * 255.0f);
        out_ch1_rgba[i * 4u + 2] = static_cast<uint8_t>(cb * 255.0f);
        out_ch1_rgba[i * 4u + 3] = static_cast<uint8_t>(clampf(alpha, 0.0f, 1.0f) * 255.0f);

        out_ch2_rgba[i * 4u + 1] = transp_val; // TranspA
    }

    // 2-pixel exterior color dilation into unclaimed border pixels so bilinear / 9-tap filtering
    // right along coastlines & unclaimed borders NEVER averages country RGB with black (0,0,0)!
    for (int y = 0; y < H; ++y) {
        const size_t row   = static_cast<size_t>(y) * W;
        const size_t row_u = static_cast<size_t>(std::max(0, y - 1)) * W;
        const size_t row_d = static_cast<size_t>(std::min(H - 1, y + 1)) * W;
        for (int x = 0; x < W; ++x) {
            const size_t idx = row + x;
            if (grp_hi[idx] != 0) continue;
            const int xl = (x == 0) ? (W - 1) : (x - 1);
            const int xr = (x == W - 1) ? 0 : (x + 1);
            const size_t nb[4] = {row + xl, row + xr, row_u + x, row_d + x};
            for (size_t k : nb) {
                if (grp_hi[k] != 0) {
                    out_ch1_rgba[idx * 4u + 0] = out_ch1_rgba[k * 4u + 0];
                    out_ch1_rgba[idx * 4u + 1] = out_ch1_rgba[k * 4u + 1];
                    out_ch1_rgba[idx * 4u + 2] = out_ch1_rgba[k * 4u + 2];
                    out_ch1_rgba[idx * 4u + 3] = 252u; // ~0.988 for smooth outer AA feather
                    break;
                }
            }
        }
    }

    // Stamp soft Lunar Colony CityLights glow into Channel 2 Alpha around claimed outpost provinces!
    for (const auto& pr : topo.provinces()) {
        if (pr.owner_tag.empty()) continue;
        const bool major = (pr.landmark != LunarLandmarkKind::None) || (pr.resources.total_score() >= 55);
        const Vec2 uv = dir_to_equirect_uv(pr.center_dir);
        const int cx = static_cast<int>(uv.x * W) % W;
        const int cy = std::clamp(static_cast<int>(uv.y * H), 0, H - 1);
        const int rad = major ? 12 : 6;
        const float peak = major ? 0.92f : 0.45f;
        for (int dy = -rad; dy <= rad; ++dy) {
            const int py = cy + dy;
            if (py < 0 || py >= H) continue;
            for (int dx = -rad; dx <= rad; ++dx) {
                const int px = ((cx + dx) % W + W) % W;
                const float d = std::hypot(static_cast<float>(dx), static_cast<float>(dy)) / static_cast<float>(rad);
                if (d >= 1.0f) continue;
                const float g = peak * std::exp(-d * d * 4.5f);
                const size_t idx = (static_cast<size_t>(py) * W + px) * 4u + 3u;
                const uint8_t v = static_cast<uint8_t>(clampf(g, 0.0f, 1.0f) * 255.0f);
                if (v > out_ch2_rgba[idx]) out_ch2_rgba[idx] = v;
            }
        }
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

size_t LunarRenderer::count_extracted_border_chains(const LunarTopology& topo) {
    return extract_lunar_border_chains(topo).size();
}

#if defined(_WIN32)

struct MapNameVertex {
    float pos[3];
    float nrm[3];
    float uv[2];
};

struct alignas(16) MapNameCB {
    float view_proj[16];
    float sun_dir_alpha[4]; // xyz = map_sun_dir, w = opacity
    float cam_pos[4];       // xyz = local_eye, w = bias
};

// Authentic HOI4 `mapname.shader`-style 3D surface-draped country name renderer on the 3D Moon sphere!
// Curves directly over lunar craters & highlands, foreshortens naturally with 3D tilt, and fades over the horizon.
static const char* kMoonMapNameHlsl = R"HLSL(
// PL_NO_GLOBE_HOOK
cbuffer MapNameCB : register(b0) {
    float4x4 gViewProj;
    float4   gSunDirAlpha;
    float4   gCamPos;
};
Texture2D    gNameTex : register(t0);
SamplerState gSamp    : register(s0);

struct VSIn {
    float3 pos : POSITION;
    float3 nrm : NORMAL;
    float2 uv  : TEXCOORD0;
};
struct PSIn {
    float4 pos  : SV_POSITION;
    float3 wpos : TEXCOORD0;
    float3 wnrm : TEXCOORD1;
    float2 uv   : TEXCOORD2;
};

PSIn vs_main(VSIn i) {
    PSIn o;
    float3 toCam = normalize(gCamPos.xyz - i.pos);
    float lift = abs(gCamPos.w);
    float3 p = i.pos + toCam * lift;
    o.pos  = mul(float4(p, 1.0), gViewProj);
    o.wpos = i.pos;
    o.wnrm = normalize(i.nrm);
    // Negative gCamPos.w flips UV 180 deg in-place along the curved 3D ribbon so names NEVER read upside-down!
    o.uv   = (gCamPos.w < 0.0) ? (1.0 - i.uv) : i.uv;
    return o;
}

float4 ps_main(PSIn i) : SV_TARGET {
    float4 tex = gNameTex.Sample(gSamp, i.uv);
    if (tex.a < 0.02) discard;
    float3 n = normalize(i.wnrm);
    float3 v = normalize(gCamPos.xyz - i.wpos);
    float horizon = smoothstep(0.06, 0.26, dot(n, v));
    float ndl = saturate(dot(n, normalize(gSunDirAlpha.xyz)) * 0.5 + 0.5);
    float shade = lerp(0.70, 1.02, ndl);
    return float4(tex.rgb * shade, tex.a * gSunDirAlpha.w * horizon);
}
)HLSL";

struct CountryMapNameRibbon {
    ID3D11ShaderResourceView* tex_srv = nullptr;
    ID3D11Buffer*             vb = nullptr;
    ID3D11Buffer*             ib = nullptr;
    UINT                      index_count = 0;
    Vec3                      cdir{};
    Vec3                      right_ax{};
    Vec3                      up_ax{};
    LunarMapNamePlacement     pl{};

    void release() {
        if (tex_srv) { tex_srv->Release(); tex_srv = nullptr; }
        if (vb) { vb->Release(); vb = nullptr; }
        if (ib) { ib->Release(); ib = nullptr; }
        index_count = 0;
    }
};

// Forward-declared so both Win32 GDI rasterizer and cross-platform CPU placer share exact compact tracking rules
float estimate_mapname_aspect(const std::string& utf8_text);

// Rasterizes a crisp, tightly-cropped HOI4-style country name (CJK + Latin) with bold charcoal outline
// via native Win32 GDI into an RGBA DX11 texture so its aspect ratio matches the exact ink bounding box!
ID3D11ShaderResourceView* create_country_mapname_srv_gdi(ID3D11Device* dev,
                                                         const std::string& utf8_text,
                                                         float& out_aspect) {
    out_aspect = estimate_mapname_aspect(utf8_text);
    if (!dev || utf8_text.empty()) return nullptr;

    const int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8_text.c_str(), -1, nullptr, 0);
    if (wlen <= 1) return nullptr;
    std::wstring raw(static_cast<size_t>(wlen - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8_text.c_str(), -1, raw.data(), wlen);

    bool has_cjk = false;
    for (wchar_t ch : raw) {
        if (ch >= 0x2E80) { has_cjk = true; break; }
    }

    // Classic HOI4 tracking: wide spaced letters for short names ("德 意 志 国"), compact crisp lettering
    // for long names ("美利坚合众国") so they stay tall and readable when shrunk inside a single state!
    std::wstring display_w = raw;
    if (has_cjk && raw.size() <= 4u) {
        display_w.clear();
        display_w.reserve(raw.size() * 2u);
        for (size_t k = 0; k < raw.size(); ++k) {
            if (k > 0) display_w.push_back(L' ');
            display_w.push_back(raw[k]);
        }
    }

    constexpr int kTexW = 640;
    constexpr int kTexH = 144;

    HDC scr_dc = GetDC(nullptr);
    HDC mem_dc = CreateCompatibleDC(scr_dc);
    if (scr_dc) ReleaseDC(nullptr, scr_dc);
    if (!mem_dc) return nullptr;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = kTexW;
    bmi.bmiHeader.biHeight = -kTexH; // Top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(mem_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        DeleteDC(mem_dc);
        return nullptr;
    }
    HGDIOBJ old_bmp = SelectObject(mem_dc, bmp);
    std::memset(bits, 0, static_cast<size_t>(kTexW) * static_cast<size_t>(kTexH) * 4u);

    const wchar_t* face = has_cjk ? L"Microsoft YaHei" : L"Georgia";
    int font_h = 84;
    HFONT hfont = nullptr;
    SIZE ext{};
    for (; font_h >= 24; font_h -= 4) {
        if (hfont) DeleteObject(hfont);
        hfont = CreateFontW(-font_h, 0, 0, 0, FW_EXTRABOLD, FALSE, FALSE, FALSE,
                            DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                            ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face);
        HGDIOBJ prev_f = SelectObject(mem_dc, hfont);
        GetTextExtentPoint32W(mem_dc, display_w.c_str(), static_cast<int>(display_w.size()), &ext);
        SelectObject(mem_dc, prev_f);
        if (ext.cx <= kTexW - 36 && ext.cy <= kTexH - 28) break;
    }

    HGDIOBJ old_f = SelectObject(mem_dc, hfont);
    SetBkMode(mem_dc, TRANSPARENT);
    SetTextColor(mem_dc, RGB(255, 255, 255));
    RECT rc{0, 0, kTexW, kTexH};
    DrawTextW(mem_dc, display_w.c_str(), static_cast<int>(display_w.size()), &rc,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(mem_dc, old_f);
    GdiFlush();

    std::vector<uint8_t> fill(static_cast<size_t>(kTexW) * static_cast<size_t>(kTexH), 0u);
    const auto* src = static_cast<const uint8_t*>(bits);
    int min_x = kTexW, max_x = 0, min_y = kTexH, max_y = 0;
    for (int y = 0; y < kTexH; ++y) {
        for (int x = 0; x < kTexW; ++x) {
            const size_t idx = (static_cast<size_t>(y) * kTexW + x) * 4u;
            const uint8_t v = std::max({src[idx + 0], src[idx + 1], src[idx + 2]});
            fill[static_cast<size_t>(y) * kTexW + x] = v;
            if (v > 12u) {
                if (x < min_x) min_x = x;
                if (x > max_x) max_x = x;
                if (y < min_y) min_y = y;
                if (y > max_y) max_y = y;
            }
        }
    }

    SelectObject(mem_dc, old_bmp);
    DeleteObject(hfont);
    DeleteObject(bmp);
    DeleteDC(mem_dc);

    if (max_x <= min_x || max_y <= min_y) return nullptr;

    // Tight-crop to exact glyph + outline ink bounds so ribbon aspect ratio matches actual text proportions 1:1!
    constexpr int kR = 4;
    constexpr int kPad = kR + 3;
    const int cx0 = std::max(0, min_x - kPad);
    const int cx1 = std::min(kTexW - 1, max_x + kPad);
    const int cy0 = std::max(0, min_y - kPad);
    const int cy1 = std::min(kTexH - 1, max_y + kPad);
    const int cw = std::max(4, cx1 - cx0 + 1);
    const int ch = std::max(4, cy1 - cy0 + 1);
    out_aspect = static_cast<float>(cw) / static_cast<float>(ch);

    // Authentic HOI4 parchment-cream fill + bold charcoal mapname outline (r=4px circular kernel)
    std::vector<uint8_t> rgba(static_cast<size_t>(cw) * static_cast<size_t>(ch) * 4u, 0u);
    for (int dy_out = 0; dy_out < ch; ++dy_out) {
        const int y = cy0 + dy_out;
        for (int dx_out = 0; dx_out < cw; ++dx_out) {
            const int x = cx0 + dx_out;
            const uint8_t fa = fill[static_cast<size_t>(y) * kTexW + x];
            uint8_t oa = fa;
            if (oa < 255u) {
                const int y0 = std::max(0, y - kR);
                const int y1 = std::min(kTexH - 1, y + kR);
                const int x0 = std::max(0, x - kR);
                const int x1 = std::min(kTexW - 1, x + kR);
                for (int ny = y0; ny <= y1; ++ny) {
                    const int ddy = ny - y;
                    for (int nx = x0; nx <= x1; ++nx) {
                        const int ddx = nx - x;
                        if (ddx * ddx + ddy * ddy <= kR * kR + 2) {
                            const uint8_t nb = fill[static_cast<size_t>(ny) * kTexW + nx];
                            if (nb > oa) oa = nb;
                        }
                    }
                }
            }
            if (oa == 0u) continue;
            const float ft = static_cast<float>(fa) / 255.0f;
            const uint8_t cr = static_cast<uint8_t>(lerpf(14.0f, 248.0f, ft));
            const uint8_t cg = static_cast<uint8_t>(lerpf(16.0f, 242.0f, ft));
            const uint8_t cb = static_cast<uint8_t>(lerpf(22.0f, 222.0f, ft));
            const size_t o = (static_cast<size_t>(dy_out) * static_cast<size_t>(cw) + static_cast<size_t>(dx_out)) * 4u;
            rgba[o + 0] = cr;
            rgba[o + 1] = cg;
            rgba[o + 2] = cb;
            rgba[o + 3] = static_cast<uint8_t>(std::min(255, static_cast<int>(oa * 0.94f)));
        }
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(cw);
    td.Height = static_cast<UINT>(ch);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{rgba.data(), static_cast<UINT>(cw * 4), 0};
    ID3D11Texture2D* tex = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, &init, &tex)) || !tex) return nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    dev->CreateShaderResourceView(tex, nullptr, &srv);
    tex->Release();
    return srv;
}

struct LunarRenderer::GpuState {
    // HOI4 `pdxmap.shader` surface pipeline
    ID3D11VertexShader* moon_vs = nullptr;
    ID3D11PixelShader*  moon_ps = nullptr;
    ID3D11InputLayout*  moon_il = nullptr;
    ID3D11Buffer*       moon_cb = nullptr;
    ID3D11Buffer*       moon_vb = nullptr;
    ID3D11Buffer*       moon_ib = nullptr;
    UINT                moon_index_count = 0;

    // HOI4 `border.shader` 3D vector border ribbon pipeline
    ID3D11VertexShader* border_vs = nullptr;
    ID3D11PixelShader*  border_ps = nullptr;
    ID3D11InputLayout*  border_il = nullptr;
    ID3D11Buffer*       border_cb = nullptr;
    ID3D11ShaderResourceView* border_strip_srv = nullptr;
    std::vector<BorderChain>  border_chains;

    ID3D11Buffer* prov_border_vb = nullptr;
    UINT          prov_border_vcount = 0;
    ID3D11Buffer* state_border_vb = nullptr;
    UINT          state_border_vcount = 0;
    ID3D11Buffer* country_border_vb = nullptr;
    UINT          country_border_vcount = 0;
    UINT          country_border_cap = 0;
    ID3D11Buffer* sel_border_vb = nullptr;
    UINT          sel_border_vcount = 0;
    UINT          sel_border_cap = 0;
    ID3D11Buffer* sel_state_border_vb = nullptr;
    UINT          sel_state_border_vcount = 0;
    UINT          sel_state_border_cap = 0;
    ID3D11Buffer* hov_border_vb = nullptr;
    UINT          hov_border_vcount = 0;
    UINT          hov_border_cap = 0;

    uint16_t cached_sel_prov = 0xFFFFu;
    uint16_t cached_sel_state = 0xFFFFu;
    uint16_t cached_hov_prov = 0xFFFFu;

    // 3D Landmark pipeline
    ID3D11VertexShader* lm_vs = nullptr;
    ID3D11PixelShader*  lm_ps = nullptr;
    ID3D11InputLayout*  lm_il = nullptr;
    ID3D11Buffer*       lm_cb = nullptr;
    struct LandmarkMesh {
        ID3D11Buffer* vb = nullptr;
        UINT vertex_count = 0;
    };
    std::array<LandmarkMesh, 5> landmarks{};

    // HOI4 `mapname.shader`-style 3D surface-draped country name pipeline
    ID3D11VertexShader* mapname_vs = nullptr;
    ID3D11PixelShader*  mapname_ps = nullptr;
    ID3D11InputLayout*  mapname_il = nullptr;
    ID3D11Buffer*       mapname_cb = nullptr;
    std::vector<CountryMapNameRibbon> mapname_ribbons;
    uint64_t            mapname_dirty_gen = 0xFFFFFFFFFFFFFFFFULL;
    bool                mapname_is_zh = true;

    // Textures (matching HOI4 pdxmap slots!)
    ID3D11ShaderResourceView* albedo_srv = nullptr;
    ID3D11ShaderResourceView* terrain_id_srv = nullptr;
    ID3D11ShaderResourceView* terrain_diff_atlas_srv = nullptr;
    ID3D11ShaderResourceView* terrain_nrm_atlas_srv = nullptr;
    ID3D11ShaderResourceView* prov_id_srv = nullptr;

    ID3D11Texture2D*          lut_tex = nullptr;
    ID3D11ShaderResourceView* lut_srv = nullptr;
    UINT                      lut_rows = 2;

    ID3D11Texture2D*          gb_ch1_tex = nullptr;
    ID3D11ShaderResourceView* gb_ch1_srv = nullptr;
    ID3D11Texture2D*          gb_ch2_tex = nullptr;
    ID3D11ShaderResourceView* gb_ch2_srv = nullptr;

    ID3D11Texture2D*          minimap_tex = nullptr;
    ID3D11ShaderResourceView* minimap_srv = nullptr;

    // States
    ID3D11SamplerState*      linear_wrap = nullptr;
    ID3D11SamplerState*      atlas_clamp = nullptr;
    ID3D11SamplerState*      border_samp = nullptr;
    ID3D11RasterizerState*   rs_cull_back = nullptr;
    ID3D11RasterizerState*   rs_cull_none = nullptr;
    ID3D11DepthStencilState* dss_depth_rw = nullptr;
    ID3D11DepthStencilState* dss_depth_ro = nullptr;
    ID3D11BlendState*        bs_opaque = nullptr;
    ID3D11BlendState*        bs_alpha = nullptr;

    ID3D11Device* device = nullptr;
    uint64_t     uploaded_dirty_gen = 0;
    LunarMapMode uploaded_map_mode = LunarMapMode::Political;

    void clear_mapname_ribbons() {
        for (auto& r : mapname_ribbons) r.release();
        mapname_ribbons.clear();
    }

    void rebuild_country_mapnames(const LunarTopology& topo, bool is_zh) {
        if (!device) return;
        clear_mapname_ribbons();
        mapname_dirty_gen = topo.dirty_generation();
        mapname_is_zh = is_zh;

        // 1. Build 1 tightly-cropped GDI text texture per unique claimed country tag & record exact ink aspect ratio
        std::unordered_map<std::string, ID3D11ShaderResourceView*> tag_srvs;
        std::unordered_map<std::string, float> tag_aspects;
        for (const auto& pr : topo.provinces()) {
            if (pr.owner_tag.empty() || tag_srvs.count(pr.owner_tag)) continue;
            const std::string text = topo.resolve_country_display_name(pr.owner_tag, is_zh);
            if (text.empty()) continue;
            float asp = 3.5f;
            if (ID3D11ShaderResourceView* srv = create_country_mapname_srv_gdi(device, text, asp)) {
                tag_srvs[pr.owner_tag] = srv;
                tag_aspects[pr.owner_tag] = asp;
            }
        }
        if (tag_srvs.empty()) return;

        // 2. Run authentic HOI4 connected-component (mainland + every enclave!) curved interior placement
        const auto placements = LunarRenderer::compute_country_mapname_placements(topo, is_zh, &tag_aspects);

        constexpr int kSegU = 24;
        constexpr int kSegV = 4;

        for (const auto& pl : placements) {
            auto it = tag_srvs.find(pl.owner_tag);
            if (it == tag_srvs.end() || !it->second) continue;

            std::vector<MapNameVertex> verts;
            verts.reserve(static_cast<size_t>((kSegU + 1) * (kSegV + 1)));
            for (int iv = 0; iv <= kSegV; ++iv) {
                const float vf = static_cast<float>(iv) / static_cast<float>(kSegV); // 0=top, 1=bottom
                const float t  = 1.0f - 2.0f * vf;                                   // +1=top, -1=bottom
                for (int iu = 0; iu <= kSegU; ++iu) {
                    const float uf = static_cast<float>(iu) / static_cast<float>(kSegU); // 0=left, 1=right
                    const float s  = 2.0f * uf - 1.0f;                                   // -1=left, +1=right
                    const Vec3 dir = LunarRenderer::eval_mapname_ribbon_dir(pl, s, t);
                    const Vec3 pos = eval_lunar_surface_pos(dir, 0.014f);
                    verts.push_back({{pos.x, pos.y, pos.z}, {dir.x, dir.y, dir.z}, {uf, vf}});
                }
            }
            std::vector<uint32_t> idxs;
            idxs.reserve(static_cast<size_t>(kSegU * kSegV * 6));
            const uint32_t row_stride = static_cast<uint32_t>(kSegU + 1);
            for (int iv = 0; iv < kSegV; ++iv) {
                for (int iu = 0; iu < kSegU; ++iu) {
                    const uint32_t i00 = static_cast<uint32_t>(iv) * row_stride + static_cast<uint32_t>(iu);
                    const uint32_t i10 = i00 + 1u;
                    const uint32_t i01 = i00 + row_stride;
                    const uint32_t i11 = i01 + 1u;
                    idxs.push_back(i00); idxs.push_back(i10); idxs.push_back(i11);
                    idxs.push_back(i00); idxs.push_back(i11); idxs.push_back(i01);
                }
            }

            CountryMapNameRibbon rib{};
            rib.tex_srv = it->second;
            rib.tex_srv->AddRef();
            rib.index_count = static_cast<UINT>(idxs.size());
            rib.cdir = pl.cdir;
            rib.right_ax = pl.right_ax;
            rib.up_ax = pl.up_ax;
            rib.pl = pl;

            D3D11_BUFFER_DESC vbd{};
            vbd.ByteWidth = static_cast<UINT>(verts.size() * sizeof(MapNameVertex));
            vbd.Usage = D3D11_USAGE_IMMUTABLE;
            vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            D3D11_SUBRESOURCE_DATA vinit{verts.data(), 0, 0};
            D3D11_BUFFER_DESC ibd{};
            ibd.ByteWidth = static_cast<UINT>(idxs.size() * sizeof(uint32_t));
            ibd.Usage = D3D11_USAGE_IMMUTABLE;
            ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
            D3D11_SUBRESOURCE_DATA iinit{idxs.data(), 0, 0};
            if (SUCCEEDED(device->CreateBuffer(&vbd, &vinit, &rib.vb)) &&
                SUCCEEDED(device->CreateBuffer(&ibd, &iinit, &rib.ib)) &&
                rib.vb && rib.ib) {
                mapname_ribbons.push_back(rib);
            } else {
                rib.release();
            }
        }
        for (auto& kv : tag_srvs) {
            if (kv.second) kv.second->Release();
        }
    }

    void release() {
        auto rel = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
        clear_mapname_ribbons();
        rel(mapname_vs); rel(mapname_ps); rel(mapname_il); rel(mapname_cb);
        rel(moon_vs); rel(moon_ps); rel(moon_il); rel(moon_cb); rel(moon_vb); rel(moon_ib);
        rel(border_vs); rel(border_ps); rel(border_il); rel(border_cb); rel(border_strip_srv);
        rel(prov_border_vb); rel(state_border_vb); rel(country_border_vb);
        rel(sel_border_vb); rel(sel_state_border_vb); rel(hov_border_vb);
        rel(lm_vs); rel(lm_ps); rel(lm_il); rel(lm_cb);
        for (auto& lm : landmarks) rel(lm.vb);
        rel(albedo_srv); rel(terrain_id_srv); rel(terrain_diff_atlas_srv); rel(terrain_nrm_atlas_srv); rel(prov_id_srv);
        rel(lut_tex); rel(lut_srv);
        rel(gb_ch1_tex); rel(gb_ch1_srv); rel(gb_ch2_tex); rel(gb_ch2_srv);
        rel(minimap_tex); rel(minimap_srv);
        rel(linear_wrap); rel(atlas_clamp); rel(border_samp);
        rel(rs_cull_back); rel(rs_cull_none);
        rel(dss_depth_rw); rel(dss_depth_ro);
        rel(bs_opaque); rel(bs_alpha);
        border_chains.clear();
        device = nullptr;
    }

    void upload_dynamic_border_vb(ID3D11DeviceContext* ctx,
                                  const std::vector<BorderVertex>& verts,
                                  ID3D11Buffer*& vb,
                                  UINT& vcount,
                                  UINT& cap) {
        vcount = static_cast<UINT>(verts.size());
        if (vcount == 0 || !device || !ctx) return;
        if (!vb || vcount > cap) {
            if (vb) { vb->Release(); vb = nullptr; }
            cap = std::max<UINT>(vcount + 256u, cap * 2u);
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth = cap * sizeof(BorderVertex);
            bd.Usage = D3D11_USAGE_DYNAMIC;
            bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            if (FAILED(device->CreateBuffer(&bd, nullptr, &vb)) || !vb) {
                vcount = 0; cap = 0;
                return;
            }
        }
        D3D11_MAPPED_SUBRESOURCE ms{};
        if (SUCCEEDED(ctx->Map(vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms)) && ms.pData) {
            std::memcpy(ms.pData, verts.data(), verts.size() * sizeof(BorderVertex));
            ctx->Unmap(vb, 0);
        }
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
    g->device = device;
    auto fail = [&](const std::string& msg) -> bool {
        err = msg;
        g->release();
        delete g;
        return false;
    };

    ID3DBlob* vsb = nullptr;
    ID3DBlob* psb = nullptr;

    // 1. HOI4 `pdxmap.shader` Surface Shaders
    const std::string moon_hlsl = std::string(kMoonSurfaceHlslPart1) + kMoonSurfaceHlslPart2;
    if (!compile_hlsl(moon_hlsl.c_str(), "vs_main", "vs_5_0", &vsb, err)) return fail(err);
    if (FAILED(device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g->moon_vs))) {
        vsb->Release(); return fail("CreateVertexShader(moon) failed");
    }
    D3D11_INPUT_ELEMENT_DESC m_elems[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT,    0, 36, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (FAILED(device->CreateInputLayout(m_elems, 4, vsb->GetBufferPointer(), vsb->GetBufferSize(), &g->moon_il))) {
        vsb->Release(); return fail("CreateInputLayout(moon) failed");
    }
    vsb->Release(); vsb = nullptr;
    if (!compile_hlsl(moon_hlsl.c_str(), "ps_main", "ps_5_0", &psb, err)) return fail(err);
    if (FAILED(device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g->moon_ps))) {
        psb->Release(); return fail("CreatePixelShader(moon) failed");
    }
    psb->Release(); psb = nullptr;

    // 2. HOI4 `border.shader` 3D Vector Border Ribbon Shaders
    if (!compile_hlsl(kMoonBorderHlsl, "vs_main", "vs_5_0", &vsb, err)) return fail(err);
    if (FAILED(device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g->border_vs))) {
        vsb->Release(); return fail("CreateVertexShader(border) failed");
    }
    D3D11_INPUT_ELEMENT_DESC b_elems[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (FAILED(device->CreateInputLayout(b_elems, 3, vsb->GetBufferPointer(), vsb->GetBufferSize(), &g->border_il))) {
        vsb->Release(); return fail("CreateInputLayout(border) failed");
    }
    vsb->Release(); vsb = nullptr;
    if (!compile_hlsl(kMoonBorderHlsl, "ps_main", "ps_5_0", &psb, err)) return fail(err);
    if (FAILED(device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g->border_ps))) {
        psb->Release(); return fail("CreatePixelShader(border) failed");
    }
    psb->Release(); psb = nullptr;

    // 3. Landmark Shaders
    if (!compile_hlsl(kLandmarkHlsl, "vs_main", "vs_5_0", &vsb, err)) return fail(err);
    if (FAILED(device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g->lm_vs))) {
        vsb->Release(); return fail("CreateVertexShader(landmark) failed");
    }
    D3D11_INPUT_ELEMENT_DESC lm_elems[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR",    0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (FAILED(device->CreateInputLayout(lm_elems, 3, vsb->GetBufferPointer(), vsb->GetBufferSize(), &g->lm_il))) {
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
    if (!make_cb(sizeof(MoonCB), &g->moon_cb) ||
        !make_cb(sizeof(BorderCB), &g->border_cb) ||
        !make_cb(sizeof(LandmarkCB), &g->lm_cb)) {
        return fail("Failed creating Moon constant buffers");
    }

    // 4. High-Resolution Outward-Facing 6-Face Normalized Cube-Sphere (64x64 per face)
    std::vector<MoonVertex> verts;
    std::vector<uint32_t> idx;
    build_lunar_cube_sphere(64, LunarCamera::kMoonRadius, verts, idx, &topo);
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

    // 5. Extract Chaikin-Smoothed 3D Vector Border Chains & Build Static Province + State Ribbons
    g->border_chains = extract_lunar_border_chains(topo);
    {
        const size_t lut_sz = static_cast<size_t>(topo.max_province_id()) + 1u;
        std::vector<uint16_t> state_of(lut_sz, 0u);
        for (const auto& pr : topo.provinces()) {
            if (pr.id < lut_sz) state_of[pr.id] = pr.state_id;
        }
        std::vector<BorderVertex> prov_v, state_v;
        for (const auto& ch : g->border_chains) {
            append_chain_ribbon(ch, 0.015f, 0.012f, prov_v);
            const uint16_t sa = (ch.prov_a < lut_sz) ? state_of[ch.prov_a] : 0u;
            const uint16_t sb = (ch.prov_b < lut_sz) ? state_of[ch.prov_b] : 0u;
            if (sa != sb) {
                append_chain_ribbon(ch, 0.029f, 0.016f, state_v);
            }
        }
        auto make_static_vb = [&](const std::vector<BorderVertex>& bv, ID3D11Buffer*& out_vb, UINT& out_cnt) {
            out_cnt = static_cast<UINT>(bv.size());
            if (bv.empty()) return;
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth = static_cast<UINT>(bv.size() * sizeof(BorderVertex));
            bd.Usage = D3D11_USAGE_IMMUTABLE;
            bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            D3D11_SUBRESOURCE_DATA sd{bv.data(), 0, 0};
            device->CreateBuffer(&bd, &sd, &out_vb);
        };
        make_static_vb(prov_v, g->prov_border_vb, g->prov_border_vcount);
        make_static_vb(state_v, g->state_border_vb, g->state_border_vcount);
    }

    // 6. 4 Verified Watertight Architectural 3D Lunar Landmark Meshes (zero broken/hollow caps!)
    const std::array<LunarLandmarkKind, 4> kLandmarkKinds = {{
        LunarLandmarkKind::Lander,
        LunarLandmarkKind::OutpostDome,
        LunarLandmarkKind::MassDriver,
        LunarLandmarkKind::LunarRover
    }};
    for (LunarLandmarkKind kind : kLandmarkKinds) {
        std::vector<ObjVertex> ov;
        build_fallback_landmark_mesh(kind, ov);
        if (!ov.empty()) {
            D3D11_BUFFER_DESC lbd{};
            lbd.ByteWidth = static_cast<UINT>(ov.size() * sizeof(ObjVertex));
            lbd.Usage = D3D11_USAGE_IMMUTABLE;
            lbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            D3D11_SUBRESOURCE_DATA lsd{ov.data(), 0, 0};
            auto& slot = g->landmarks[static_cast<size_t>(kind)];
            if (SUCCEEDED(device->CreateBuffer(&lbd, &lsd, &slot.vb))) {
                slot.vertex_count = static_cast<UINT>(ov.size());
            }
        }
    }

    // 7. HOI4 Terrain & Border Textures
    g->albedo_srv = create_lunar_albedo_srv(device, assets_root);
    g->terrain_id_srv = create_terrain_id_map_srv(device, topo);
    g->border_strip_srv = create_hoi4_border_strip_srv(device);
    if (!g->albedo_srv || !g->terrain_id_srv || !g->border_strip_srv) {
        return fail("Failed creating Lunar base/terrain/border textures");
    }
    if (!create_hoi4_lunar_terrain_atlases(device, g->terrain_diff_atlas_srv, g->terrain_nrm_atlas_srv)) {
        return fail("Failed creating HOI4 4x4 Lunar terrain diffuse/normal atlases");
    }

    {
        const UINT mw = static_cast<UINT>(std::max(1, topo.map_width()));
        const UINT mh = static_cast<UINT>(std::max(1, topo.map_height()));
        D3D11_TEXTURE2D_DESC td{};
        td.Width = mw;
        td.Height = mh;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R16_UINT;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{topo.id_map().data(), mw * sizeof(uint16_t), 0};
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
        g->lut_rows = std::max<UINT>(2u, (static_cast<UINT>(topo.max_province_id()) >> 8u) + 1u);
        D3D11_TEXTURE2D_DESC td{};
        td.Width = 256;
        td.Height = g->lut_rows * 2u;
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
        std::vector<uint8_t> init_ch1, init_ch2;
        bake_hoi4_dual_gradient_borders(topo, LunarMapMode::Political, init_ch1, init_ch2);
        D3D11_TEXTURE2D_DESC td{};
        td.Width = kGBWidth;
        td.Height = kGBHeight;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DYNAMIC;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

        D3D11_SUBRESOURCE_DATA init1{init_ch1.data(), static_cast<UINT>(kGBWidth * 4), 0};
        if (FAILED(device->CreateTexture2D(&td, &init1, &g->gb_ch1_tex))) return fail("CreateTexture2D(gb_ch1) failed");
        if (FAILED(device->CreateShaderResourceView(g->gb_ch1_tex, nullptr, &g->gb_ch1_srv))) return fail("CreateSRV(gb_ch1) failed");

        D3D11_SUBRESOURCE_DATA init2{init_ch2.data(), static_cast<UINT>(kGBWidth * 4), 0};
        if (FAILED(device->CreateTexture2D(&td, &init2, &g->gb_ch2_tex))) return fail("CreateTexture2D(gb_ch2) failed");
        if (FAILED(device->CreateShaderResourceView(g->gb_ch2_tex, nullptr, &g->gb_ch2_srv))) return fail("CreateSRV(gb_ch2) failed");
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

    // 8. Samplers, Rasterizers, Depth & Blend States
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    device->CreateSamplerState(&sd, &g->linear_wrap);

    sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    device->CreateSamplerState(&sd, &g->atlas_clamp);

    sd.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MipLODBias = -0.5f;
    device->CreateSamplerState(&sd, &g->border_samp);

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_BACK;
    rd.DepthClipEnable = TRUE;
    device->CreateRasterizerState(&rd, &g->rs_cull_back);
    rd.CullMode = D3D11_CULL_NONE;
    device->CreateRasterizerState(&rd, &g->rs_cull_none);

    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable = TRUE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dsd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    device->CreateDepthStencilState(&dsd, &g->dss_depth_rw);
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    device->CreateDepthStencilState(&dsd, &g->dss_depth_ro);

    D3D11_BLEND_DESC bsd{};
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

    // 9. HOI4-style 3D surface-draped country name shader & constant buffer
    {
        ID3DBlob* mn_vsb = nullptr;
        ID3DBlob* mn_psb = nullptr;
        std::string mn_err;
        if (compile_hlsl(kMoonMapNameHlsl, "vs_main", "vs_5_0", &mn_vsb, mn_err) && mn_vsb) {
            device->CreateVertexShader(mn_vsb->GetBufferPointer(), mn_vsb->GetBufferSize(), nullptr, &g->mapname_vs);
            D3D11_INPUT_ELEMENT_DESC mn_elems[] = {
                {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0},
                {"NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
                {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
            };
            device->CreateInputLayout(mn_elems, 3, mn_vsb->GetBufferPointer(), mn_vsb->GetBufferSize(), &g->mapname_il);
            mn_vsb->Release();
        }
        if (compile_hlsl(kMoonMapNameHlsl, "ps_main", "ps_5_0", &mn_psb, mn_err) && mn_psb) {
            device->CreatePixelShader(mn_psb->GetBufferPointer(), mn_psb->GetBufferSize(), nullptr, &g->mapname_ps);
            mn_psb->Release();
        }
        D3D11_BUFFER_DESC mcbd{};
        mcbd.ByteWidth = sizeof(MapNameCB);
        mcbd.Usage = D3D11_USAGE_DYNAMIC;
        mcbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        mcbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        device->CreateBuffer(&mcbd, nullptr, &g->mapname_cb);
    }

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

void LunarRenderer::render_moon_passes_local(LunarRenderer::GpuState* gpu,
                                             ID3D11DeviceContext* ctx,
                                             const LunarTopology& topo,
                                             const Mat4& local_vp,
                                             const Vec3& local_eye,
                                             const Vec3& local_map_sun_dir,
                                             const Vec3& local_eph_sun_dir,
                                             float equiv_cam_dist,
                                             LunarMapMode map_mode,
                                             uint16_t hovered_prov,
                                             uint16_t selected_prov,
                                             uint16_t selected_state,
                                             bool is_zh,
                                             float time_sec,
                                             float landmark_max_dist,
                                             float detail_blend) {
    const float blend = clampf(detail_blend, 0.0f, 1.0f);
    // Refresh LUT, 2048x1024 HOI4 Dual-Channel Gradient Borders, Country Vector Ribbons & Minimap when dirty
    const bool topo_changed = (gpu->uploaded_dirty_gen != topo.dirty_generation());
    if (topo_changed || gpu->uploaded_map_mode != map_mode) {
        D3D11_MAPPED_SUBRESOURCE ms{};
        if (SUCCEEDED(ctx->Map(gpu->lut_tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            const UINT total_rows = gpu->lut_rows * 2u;
            for (UINT r_i = 0; r_i < total_rows; ++r_i) {
                std::memset(static_cast<uint8_t*>(ms.pData) + static_cast<size_t>(r_i) * ms.RowPitch,
                            0, 256u * 4u * sizeof(float));
            }
            for (const auto& pr : topo.provinces()) {
                const UINT row_grp = static_cast<UINT>(pr.id) >> 8u;
                if (row_grp >= gpu->lut_rows) continue;
                const size_t o = static_cast<size_t>(pr.id & 255u) * 4u;
                auto* row0 = reinterpret_cast<float*>(
                    static_cast<uint8_t*>(ms.pData) + static_cast<size_t>(row_grp * 2u) * ms.RowPitch);
                auto* row1 = reinterpret_cast<float*>(
                    static_cast<uint8_t*>(ms.pData) + static_cast<size_t>(row_grp * 2u + 1u) * ms.RowPitch);
                float r = 0.0f, g = 0.0f, b = 0.0f, a = 0.0f;
                if (!pr.owner_tag.empty()) {
                    unpack_abgr(pr.owner_color_abgr, r, g, b, a);
                    a = 1.0f;
                }
                row0[o + 0] = r; row0[o + 1] = g; row0[o + 2] = b; row0[o + 3] = a;
                row1[o + 0] = static_cast<float>(pr.state_id);
                row1[o + 1] = static_cast<float>(hash_owner_id(pr.owner_tag));
                row1[o + 2] = pr.owner_tag.empty() ? 0.0f : 1.0f;
                row1[o + 3] = static_cast<float>(pr.terrain);
            }
            ctx->Unmap(gpu->lut_tex, 0);
        }

        std::vector<uint8_t> ch1, ch2;
        LunarRenderer::bake_hoi4_dual_gradient_borders(topo, map_mode, ch1, ch2);
        if (SUCCEEDED(ctx->Map(gpu->gb_ch1_tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            for (int y = 0; y < LunarRenderer::kGBHeight; ++y) {
                std::memcpy(static_cast<uint8_t*>(ms.pData) + static_cast<size_t>(y) * ms.RowPitch,
                            ch1.data() + static_cast<size_t>(y) * static_cast<size_t>(LunarRenderer::kGBWidth * 4),
                            static_cast<size_t>(LunarRenderer::kGBWidth * 4));
            }
            ctx->Unmap(gpu->gb_ch1_tex, 0);
        }
        if (SUCCEEDED(ctx->Map(gpu->gb_ch2_tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            for (int y = 0; y < LunarRenderer::kGBHeight; ++y) {
                std::memcpy(static_cast<uint8_t*>(ms.pData) + static_cast<size_t>(y) * ms.RowPitch,
                            ch2.data() + static_cast<size_t>(y) * static_cast<size_t>(LunarRenderer::kGBWidth * 4),
                            static_cast<size_t>(LunarRenderer::kGBWidth * 4));
            }
            ctx->Unmap(gpu->gb_ch2_tex, 0);
        }

        if (topo_changed) {
            const size_t lut_sz = static_cast<size_t>(topo.max_province_id()) + 1u;
            std::vector<uint32_t> owner_of(lut_sz, 0u);
            for (const auto& pr : topo.provinces()) {
                if (pr.id < lut_sz) owner_of[pr.id] = hash_owner_id(pr.owner_tag);
            }
            std::vector<BorderVertex> country_v;
            for (const auto& ch : gpu->border_chains) {
                const uint32_t oa = (ch.prov_a < lut_sz) ? owner_of[ch.prov_a] : 0u;
                const uint32_t ob = (ch.prov_b < lut_sz) ? owner_of[ch.prov_b] : 0u;
                if (oa != ob && (oa != 0 || ob != 0)) {
                    append_chain_ribbon(ch, 0.046f, 0.022f, country_v);
                }
            }
            gpu->upload_dynamic_border_vb(ctx, country_v, gpu->country_border_vb, gpu->country_border_vcount, gpu->country_border_cap);
        }

        std::vector<uint8_t> mm;
        LunarRenderer::rasterize_minimap_rgba(topo, map_mode, mm);
        if (SUCCEEDED(ctx->Map(gpu->minimap_tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            for (int y = 0; y < LunarRenderer::kMinimapH; ++y) {
                std::memcpy(static_cast<uint8_t*>(ms.pData) + static_cast<size_t>(y) * ms.RowPitch,
                            mm.data() + static_cast<size_t>(y) * static_cast<size_t>(LunarRenderer::kMinimapW * 4),
                            static_cast<size_t>(LunarRenderer::kMinimapW * 4));
            }
            ctx->Unmap(gpu->minimap_tex, 0);
        }

        gpu->uploaded_dirty_gen = topo.dirty_generation();
        gpu->uploaded_map_mode = map_mode;
    }

    if (gpu->mapname_dirty_gen != topo.dirty_generation() || gpu->mapname_is_zh != is_zh) {
        gpu->rebuild_country_mapnames(topo, is_zh);
    }

    // Update dynamic selection / hover 3D vector borders ONLY when selection/hover actually changed!
    if (gpu->cached_sel_prov != selected_prov) {
        std::vector<BorderVertex> sv;
        if (selected_prov != 0) {
            for (const auto& ch : gpu->border_chains) {
                if (ch.prov_a == selected_prov || ch.prov_b == selected_prov) {
                    append_chain_ribbon(ch, 0.020f, 0.028f, sv);
                }
            }
        }
        gpu->upload_dynamic_border_vb(ctx, sv, gpu->sel_border_vb, gpu->sel_border_vcount, gpu->sel_border_cap);
        gpu->cached_sel_prov = selected_prov;
    }
    if (gpu->cached_sel_state != selected_state) {
        std::vector<BorderVertex> ssv;
        if (selected_state != 0) {
            const size_t lut_sz = static_cast<size_t>(topo.max_province_id()) + 1u;
            std::vector<uint16_t> state_of(lut_sz, 0u);
            for (const auto& pr : topo.provinces()) {
                if (pr.id < lut_sz) state_of[pr.id] = pr.state_id;
            }
            for (const auto& ch : gpu->border_chains) {
                const bool a_in = (ch.prov_a < lut_sz && state_of[ch.prov_a] == selected_state);
                const bool b_in = (ch.prov_b < lut_sz && state_of[ch.prov_b] == selected_state);
                if (a_in != b_in) {
                    append_chain_ribbon(ch, 0.040f, 0.025f, ssv);
                }
            }
        }
        gpu->upload_dynamic_border_vb(ctx, ssv, gpu->sel_state_border_vb, gpu->sel_state_border_vcount, gpu->sel_state_border_cap);
        gpu->cached_sel_state = selected_state;
    }
    if (gpu->cached_hov_prov != hovered_prov) {
        std::vector<BorderVertex> hv;
        if (hovered_prov != 0 && hovered_prov != selected_prov) {
            for (const auto& ch : gpu->border_chains) {
                if (ch.prov_a == hovered_prov || ch.prov_b == hovered_prov) {
                    append_chain_ribbon(ch, 0.034f, 0.026f, hv);
                }
            }
        }
        gpu->upload_dynamic_border_vb(ctx, hv, gpu->hov_border_vb, gpu->hov_border_vcount, gpu->hov_border_cap);
        gpu->cached_hov_prov = hovered_prov;
    }

    const Mat4 vp_t = Mat4::transpose(local_vp);

    // PASS 1: HOI4 `pdxmap.shader` Displaced 3D Moon Surface
    {
        D3D11_MAPPED_SUBRESOURCE ms{};
        if (SUCCEEDED(ctx->Map(gpu->moon_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            MoonCB cb{};
            std::memcpy(cb.view_proj, vp_t.m, sizeof(cb.view_proj));
            cb.sun_dir_time[0] = local_map_sun_dir.x; cb.sun_dir_time[1] = local_map_sun_dir.y;
            cb.sun_dir_time[2] = local_map_sun_dir.z; cb.sun_dir_time[3] = time_sec;
            cb.cam_pos_mode[0] = local_eye.x; cb.cam_pos_mode[1] = local_eye.y;
            cb.cam_pos_mode[2] = local_eye.z; cb.cam_pos_mode[3] = static_cast<float>(map_mode);
            cb.sel_ids[0] = static_cast<float>(hovered_prov);
            cb.sel_ids[1] = static_cast<float>(selected_prov);
            cb.sel_ids[2] = static_cast<float>(selected_state);
            cb.sel_ids[3] = equiv_cam_dist;
            cb.map_dims[0] = static_cast<float>(topo.map_width());
            cb.map_dims[1] = static_cast<float>(topo.map_height());
            cb.map_dims[2] = static_cast<float>(LunarRenderer::kGBWidth);
            cb.map_dims[3] = static_cast<float>(LunarRenderer::kGBHeight);
            cb.night_sun_dir[0] = local_eph_sun_dir.x; cb.night_sun_dir[1] = local_eph_sun_dir.y;
            cb.night_sun_dir[2] = local_eph_sun_dir.z; cb.night_sun_dir[3] = blend;
            std::memcpy(ms.pData, &cb, sizeof(cb));
            ctx->Unmap(gpu->moon_cb, 0);
        }

        const float bf[4] = {0, 0, 0, 0};
        ctx->OMSetBlendState(gpu->bs_opaque, bf, 0xFFFFFFFFu);
        ctx->OMSetDepthStencilState(gpu->dss_depth_rw, 0);
        ctx->RSSetState(gpu->rs_cull_back);
        ctx->IASetInputLayout(gpu->moon_il);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        const UINT stride = sizeof(MoonVertex), offset = 0;
        ctx->IASetVertexBuffers(0, 1, &gpu->moon_vb, &stride, &offset);
        ctx->IASetIndexBuffer(gpu->moon_ib, DXGI_FORMAT_R32_UINT, 0);
        ctx->VSSetShader(gpu->moon_vs, nullptr, 0);
        ctx->PSSetShader(gpu->moon_ps, nullptr, 0);
        ctx->VSSetConstantBuffers(0, 1, &gpu->moon_cb);
        ctx->PSSetConstantBuffers(0, 1, &gpu->moon_cb);
        ID3D11ShaderResourceView* srvs[8] = {
            gpu->albedo_srv,
            gpu->terrain_id_srv,
            gpu->terrain_diff_atlas_srv,
            gpu->terrain_nrm_atlas_srv,
            gpu->gb_ch1_srv,
            gpu->gb_ch2_srv,
            gpu->prov_id_srv,
            gpu->lut_srv
        };
        ctx->PSSetShaderResources(0, 8, srvs);
        ID3D11SamplerState* samps[2] = {gpu->linear_wrap, gpu->atlas_clamp};
        ctx->PSSetSamplers(0, 2, samps);
        ctx->DrawIndexed(gpu->moon_index_count, 0, 0);
    }

    // PASS 2: HOI4 `border.shader` 3D Vector Border Ribbons (fades smoothly with `detail_blend`!)
    if (blend > 0.01f) {
        const float border_fade = smoothstep(0.01f, 0.82f, blend);
        const float alt = std::max(2.5f, equiv_cam_dist - LunarCamera::kMoonRadius);
        const float prov_fade  = (1.0f - smoothstep(24.0f, 52.0f, alt)) * border_fade;
        const float state_fade = lerpf(0.75f, 1.0f, 1.0f - smoothstep(26.0f, 56.0f, alt)) * border_fade;

        const float bf[4] = {0, 0, 0, 0};
        ctx->OMSetBlendState(gpu->bs_alpha, bf, 0xFFFFFFFFu);
        ctx->OMSetDepthStencilState(gpu->dss_depth_ro, 0);
        ctx->RSSetState(gpu->rs_cull_none);
        ctx->IASetInputLayout(gpu->border_il);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(gpu->border_vs, nullptr, 0);
        ctx->PSSetShader(gpu->border_ps, nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &gpu->border_strip_srv);
        ctx->PSSetSamplers(0, 1, &gpu->border_samp);

        auto draw_ribbon = [&](ID3D11Buffer* vb, UINT vcnt, float strip_row, float tile_freq,
                               float alpha, float cam_bias,
                               float sel_r, float sel_g, float sel_b, float sel_a) {
            if (!vb || vcnt == 0 || alpha <= 0.01f) return;
            D3D11_MAPPED_SUBRESOURCE ms{};
            if (SUCCEEDED(ctx->Map(gpu->border_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms)) && ms.pData) {
                BorderCB cb{};
                std::memcpy(cb.view_proj, vp_t.m, sizeof(cb.view_proj));
                cb.cam_pos_bias[0] = local_eye.x; cb.cam_pos_bias[1] = local_eye.y;
                cb.cam_pos_bias[2] = local_eye.z; cb.cam_pos_bias[3] = cam_bias;
                cb.sun_dir_time[0] = local_map_sun_dir.x; cb.sun_dir_time[1] = local_map_sun_dir.y;
                cb.sun_dir_time[2] = local_map_sun_dir.z; cb.sun_dir_time[3] = time_sec;
                cb.sel_color[0] = sel_r; cb.sel_color[1] = sel_g;
                cb.sel_color[2] = sel_b; cb.sel_color[3] = sel_a;
                cb.style_params[0] = tile_freq;
                cb.style_params[1] = alpha;
                cb.style_params[2] = strip_row;
                cb.style_params[3] = 1.0f;
                std::memcpy(ms.pData, &cb, sizeof(cb));
                ctx->Unmap(gpu->border_cb, 0);
            }
            ctx->VSSetConstantBuffers(0, 1, &gpu->border_cb);
            ctx->PSSetConstantBuffers(0, 1, &gpu->border_cb);
            const UINT stride = sizeof(BorderVertex), off = 0;
            ctx->IASetVertexBuffers(0, 1, &vb, &stride, &off);
            ctx->Draw(vcnt, 0);
        };

        draw_ribbon(gpu->prov_border_vb, gpu->prov_border_vcount, 2.0f, 1.5f,
                    0.62f * prov_fade, 0.030f, 0, 0, 0, 0);
        draw_ribbon(gpu->state_border_vb, gpu->state_border_vcount, 1.0f, 1.75f,
                    0.95f * state_fade, 0.045f, 0, 0, 0, 0);
        draw_ribbon(gpu->country_border_vb, gpu->country_border_vcount, 0.0f, 0.85f,
                    0.98f * border_fade, 0.060f, 0, 0, 0, 0);
        draw_ribbon(gpu->sel_state_border_vb, gpu->sel_state_border_vcount, 0.0f, 0.85f,
                    0.86f * border_fade, 0.072f, 1.0f, 0.62f, 0.33f, 0.78f);
        draw_ribbon(gpu->hov_border_vb, gpu->hov_border_vcount, 0.0f, 0.85f,
                    0.90f * border_fade, 0.078f, 0.0f, 0.72f, 0.90f, 0.82f);
        draw_ribbon(gpu->sel_border_vb, gpu->sel_border_vcount, 0.0f, 0.85f,
                    0.98f * border_fade, 0.084f, 1.0f, 0.82f, 0.08f, 0.95f);
    }

    // PASS 3: Watertight 3D Lunar Installations (scales smoothly out of lunar surface during detail transition!)
    if (blend > 0.05f && equiv_cam_dist <= landmark_max_dist) {
        const float bf[4] = {0, 0, 0, 0};
        ctx->OMSetBlendState(gpu->bs_opaque, bf, 0xFFFFFFFFu);
        ctx->OMSetDepthStencilState(gpu->dss_depth_rw, 0);
        ctx->RSSetState(gpu->rs_cull_back);
        ctx->IASetInputLayout(gpu->lm_il);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(gpu->lm_vs, nullptr, 0);
        ctx->PSSetShader(gpu->lm_ps, nullptr, 0);
        ctx->VSSetConstantBuffers(0, 1, &gpu->lm_cb);
        ctx->PSSetConstantBuffers(0, 1, &gpu->lm_cb);

        const UINT stride = sizeof(ObjVertex), offset = 0;
        const float base_appear = smoothstep(0.05f, 0.75f, blend);
        const float model_scale = clampf(0.68f + (equiv_cam_dist - LunarCamera::kMinDistance) * 0.016f, 0.68f, 0.98f) * base_appear;
        const Vec3 eye_n = normalize(local_eye);

        // Exact full-ribbon capsule check + clearance metric so 3D lunar bases (including long MassDriver booms
        // and limb-height projection!) NEVER collide with or visually graze ANY letter of ANY country name!
        auto min_ribbon_clearance = [&](const Vec3& d) -> float {
            constexpr float kBasePadU = 0.145f;
            constexpr float kBasePadV = 0.135f;
            float worst = 1e6f;
            for (const auto& rib : gpu->mapname_ribbons) {
                const auto& pl = rib.pl;
                const float cd = dot(d, pl.cdir);
                if (cd <= 0.25f) continue;
                const float inv_cd = 1.0f / cd;
                const float u = dot(d, pl.right_ax) * inv_cd;
                const float v = dot(d, pl.up_ax) * inv_cd;
                const float du = std::fabs(u - pl.u_mid) - (pl.half_w + kBasePadU);
                const float s = clampf((u - pl.u_mid) / std::max(0.005f, pl.half_w), -1.0f, 1.0f);
                const float vc = pl.v_mid + pl.curve_v * (1.0f - s * s);
                const float dv = std::fabs(v - vc) - (pl.half_h + kBasePadV);
                // Signed clearance outside expanded ribbon box: negative = inside exclusion zone, positive = clear!
                const float margin = std::max(du, dv);
                if (margin < worst) worst = margin;
            }
            return worst;
        };

        for (const auto& pr : topo.provinces()) {
            if (pr.landmark == LunarLandmarkKind::None) continue;
            const auto& mesh = gpu->landmarks[static_cast<size_t>(pr.landmark)];
            if (!mesh.vb || mesh.vertex_count == 0) continue;

            Vec3 ref{0.0f, 1.0f, 0.0f};
            if (std::fabs(dot(pr.center_dir, ref)) > 0.96f) ref = {1.0f, 0.0f, 0.0f};
            const Vec3 east_l  = normalize(cross(ref, pr.center_dir));
            const Vec3 north_l = normalize(cross(pr.center_dir, east_l));
            Vec3 base_dir = normalize(pr.center_dir + east_l * 0.025f - north_l * 0.032f);
            const auto* bpr = topo.province(topo.lookup_province_dir(base_dir));
            if (!bpr || bpr->state_id != pr.state_id) {
                base_dir = pr.center_dir;
            }

            // If a country-name ribbon overlaps this base's full boom footprint, deterministically relocate it to the
            // clearest unobstructed interior spot inside the SAME lunar state (never jumping while orbiting, zero overlap!)
            if (min_ribbon_clearance(base_dir) < 0.0f) {
                bool found_clear = false;
                float best_score = -1e6f;
                Vec3 best_dir = base_dir;
                auto try_cand = [&](const Vec3& cand) {
                    const uint16_t cpid = topo.lookup_province_dir(cand);
                    const auto* cpr = topo.province(cpid);
                    if (!cpr || cpr->state_id != pr.state_id) return;
                    const float clr = min_ribbon_clearance(cand);
                    if (clr < 0.0f) return;
                    // Maximize clearance away from letters (capped at 0.14 rad) while staying near natural state center
                    const float score = std::min(clr, 0.14f) * 4.0f + dot(cand, pr.center_dir);
                    if (score > best_score) {
                        best_score = score;
                        best_dir = cand;
                        found_clear = true;
                    }
                };
                static constexpr float kRadii[] = {0.115f, 0.185f, 0.255f};
                for (float r : kRadii) {
                    for (int k = 0; k < 8; ++k) {
                        const float ang = static_cast<float>(k) * (kPi * 0.25f);
                        const Vec3 cand = normalize(pr.center_dir + (east_l * std::cos(ang) + north_l * std::sin(ang)) * r);
                        try_cand(cand);
                    }
                }
                if (const auto* st = topo.state(pr.state_id)) {
                    for (uint16_t spid : st->province_ids) {
                        const auto* spr = topo.province(spid);
                        if (!spr) continue;
                        try_cand(spr->center_dir);
                        Vec3 sref{0.0f, 1.0f, 0.0f};
                        if (std::fabs(dot(spr->center_dir, sref)) > 0.96f) sref = {1.0f, 0.0f, 0.0f};
                        const Vec3 se = normalize(cross(sref, spr->center_dir));
                        const Vec3 sn = normalize(cross(spr->center_dir, se));
                        try_cand(normalize(spr->center_dir + sn * 0.065f));
                        try_cand(normalize(spr->center_dir - sn * 0.065f));
                        try_cand(normalize(spr->center_dir + se * 0.065f));
                        try_cand(normalize(spr->center_dir - se * 0.065f));
                    }
                }
                if (!found_clear) continue;
                base_dir = best_dir;
            }

            if (dot(base_dir, eye_n) < 0.14f) continue;

            const Vec3 pos = eval_lunar_surface_pos(base_dir, 0.016f);
            const Mat4 world = build_surface_frame_matrix(pos, base_dir, model_scale);
            const Mat4 wt = Mat4::transpose(world);

            float cr = 0.84f, cg = 0.72f, cb_col = 0.34f, ca = 1.0f;
            if (!pr.owner_tag.empty()) {
                unpack_abgr(pr.owner_color_abgr, cr, cg, cb_col, ca);
                cr = lerpf(cr, 0.96f, 0.22f);
                cg = lerpf(cg, 0.96f, 0.22f);
                cb_col = lerpf(cb_col, 0.96f, 0.22f);
            }

            D3D11_MAPPED_SUBRESOURCE ms{};
            if (SUCCEEDED(ctx->Map(gpu->lm_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
                LandmarkCB cb{};
                std::memcpy(cb.world, wt.m, sizeof(cb.world));
                std::memcpy(cb.view_proj, vp_t.m, sizeof(cb.view_proj));
                cb.sun_dir[0] = local_map_sun_dir.x; cb.sun_dir[1] = local_map_sun_dir.y;
                cb.sun_dir[2] = local_map_sun_dir.z; cb.sun_dir[3] = 0.0f;
                cb.color[0] = cr; cb.color[1] = cg; cb.color[2] = cb_col; cb.color[3] = 1.0f;
                cb.cam_pos[0] = local_eye.x; cb.cam_pos[1] = local_eye.y; cb.cam_pos[2] = local_eye.z; cb.cam_pos[3] = 1.0f;
                std::memcpy(ms.pData, &cb, sizeof(cb));
                ctx->Unmap(gpu->lm_cb, 0);
            }
            ctx->IASetVertexBuffers(0, 1, &mesh.vb, &stride, &offset);
            ctx->Draw(mesh.vertex_count, 0);
        }
    }

    // PASS 4: HOI4 `mapname.shader`-style 3D Surface-Draped Country Names (fades smoothly with `detail_blend`!)
    if (blend > 0.04f && gpu->mapname_vs && gpu->mapname_ps && gpu->mapname_il && gpu->mapname_cb && !gpu->mapname_ribbons.empty()) {
        const float name_alpha = 0.92f * smoothstep(0.04f, 0.85f, blend);
        const float bf[4] = {0, 0, 0, 0};
        ctx->OMSetBlendState(gpu->bs_alpha, bf, 0xFFFFFFFFu);
        ctx->OMSetDepthStencilState(gpu->dss_depth_ro, 0);
        ctx->RSSetState(gpu->rs_cull_none);
        ctx->IASetInputLayout(gpu->mapname_il);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(gpu->mapname_vs, nullptr, 0);
        ctx->PSSetShader(gpu->mapname_ps, nullptr, 0);
        ctx->VSSetConstantBuffers(0, 1, &gpu->mapname_cb);
        ctx->PSSetConstantBuffers(0, 1, &gpu->mapname_cb);
        ctx->PSSetSamplers(0, 1, &gpu->atlas_clamp);

        const Vec3 eye_n = normalize(local_eye);
        Vec3 cam_up_ref{0.0f, 1.0f, 0.0f};
        if (std::fabs(dot(eye_n, cam_up_ref)) > 0.96f) cam_up_ref = {0.0f, 0.0f, -1.0f};
        const Vec3 cam_right_l = normalize(cross(eye_n, cam_up_ref));
        const Vec3 cam_up_l    = normalize(cross(cam_right_l, eye_n));

        const UINT mstride = sizeof(MapNameVertex), moff = 0;
        for (const auto& rib : gpu->mapname_ribbons) {
            if (!rib.tex_srv || !rib.vb || !rib.ib || rib.index_count == 0) continue;
            const bool upside_down = (dot(rib.up_ax, cam_up_l) < -0.10f);
            D3D11_MAPPED_SUBRESOURCE ms{};
            if (SUCCEEDED(ctx->Map(gpu->mapname_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms)) && ms.pData) {
                MapNameCB cb{};
                std::memcpy(cb.view_proj, vp_t.m, sizeof(cb.view_proj));
                cb.sun_dir_alpha[0] = local_map_sun_dir.x;
                cb.sun_dir_alpha[1] = local_map_sun_dir.y;
                cb.sun_dir_alpha[2] = local_map_sun_dir.z;
                cb.sun_dir_alpha[3] = name_alpha;
                cb.cam_pos[0] = local_eye.x;
                cb.cam_pos[1] = local_eye.y;
                cb.cam_pos[2] = local_eye.z;
                cb.cam_pos[3] = upside_down ? -0.048f : 0.048f;
                std::memcpy(ms.pData, &cb, sizeof(cb));
                ctx->Unmap(gpu->mapname_cb, 0);
            }
            ctx->IASetVertexBuffers(0, 1, &rib.vb, &mstride, &moff);
            ctx->IASetIndexBuffer(rib.ib, DXGI_FORMAT_R32_UINT, 0);
            ctx->PSSetShaderResources(0, 1, &rib.tex_srv);
            ctx->DrawIndexed(rib.index_count, 0, 0);
        }
    }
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
                                      float time_sec,
                                      bool is_zh) {
    if (!ready_ || !gpu_ || !ctx || !rtv || !dsv || vp_w == 0 || vp_h == 0) return;

    const float clear_col[4] = {0.005f, 0.008f, 0.017f, 1.0f};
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
        sky_renderer->render_planet_sky(ctx, vp_w, vp_h, eph, BodyId::Moon, eye, view_proj, time_sec, /*depth_test_existing_world=*/false);
    }

    const Vec3 eph_sun_dir = normalize(eph.state(BodyId::Sun).position - eph.state(BodyId::Moon).position);
    const Vec3 map_sun_dir = normalize(cam.surface_east() * 0.56f + cam.surface_north() * 0.36f + cam.surface_focus_dir() * 0.74f);

    render_moon_passes_local(gpu_, ctx, topo, view_proj, eye, map_sun_dir, eph_sun_dir,
                             cam.distance, map_mode, hovered_prov, selected_prov, selected_state,
                             is_zh, time_sec, /*landmark_max_dist=*/17.5f, /*detail_blend=*/1.0f);
}

void LunarRenderer::render_moon_in_solar(ID3D11DeviceContext* ctx,
                                         uint32_t vp_w,
                                         uint32_t vp_h,
                                         const LunarTopology& topo,
                                         const SolarCamera& solar_cam,
                                         const SolarEphemeris& eph,
                                         LunarMapMode map_mode,
                                         uint16_t hovered_prov,
                                         uint16_t selected_prov,
                                         uint16_t selected_state,
                                         bool is_zh,
                                         float time_sec,
                                         float detail_blend) {
    if (!ready_ || !gpu_ || !ctx || vp_w == 0 || vp_h == 0) return;

    const float aspect = static_cast<float>(vp_w) / std::max(1.0f, static_cast<float>(vp_h));
    const Vec3 eye_w = solar_cam.eye_position();
    const Mat4 view = Mat4::look_at_lh(eye_w, solar_cam.target, {0.0f, 1.0f, 0.0f});
    const Mat4 proj = Mat4::perspective_fov_lh(solar_cam.fov_y, aspect, 0.06f, 1600.0f);
    const Mat4 solar_vp = view * proj;

    const MoonSolarTransform tr = build_moon_solar_transform(eph);
    const Mat4 local_vp = tr.moon_world * solar_vp;
    const Vec3 local_eye = xform_point(tr.inv_moon_world, eye_w);
    const Vec3 focus_n = normalize(local_eye);

    Vec3 up_ref{0.0f, 1.0f, 0.0f};
    if (std::fabs(dot(focus_n, up_ref)) > 0.95f) up_ref = {1.0f, 0.0f, 0.0f};
    const Vec3 east_n  = normalize(cross(focus_n, up_ref));
    const Vec3 north_n = normalize(cross(east_n, focus_n));
    const Vec3 local_map_sun = normalize(east_n * 0.52f + north_n * 0.34f + focus_n * 0.78f);
    const Vec3 world_sun_dir = normalize(eph.state(BodyId::Sun).position - tr.center);
    const Vec3 local_eph_sun = normalize(xform_dir(tr.inv_rot, world_sun_dir));

    const float equiv_dist = length(local_eye);
    render_moon_passes_local(gpu_, ctx, topo, local_vp, local_eye, local_map_sun, local_eph_sun,
                             equiv_dist, map_mode, hovered_prov, selected_prov, selected_state,
                             is_zh, time_sec, /*landmark_max_dist=*/58.0f, detail_blend);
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

bool LunarRenderer::pick_lunar_province_in_solar(const LunarTopology& topo,
                                                 const SolarCamera& solar_cam,
                                                 const SolarEphemeris& eph,
                                                 float vp_w,
                                                 float vp_h,
                                                 float mouse_x,
                                                 float mouse_y,
                                                 uint16_t& out_prov_id,
                                                 Vec3* out_unit_dir) const {
    out_prov_id = 0;
    Vec3 ray_o_w{}, ray_d_w{};
    build_camera_ray_lh(solar_cam.eye_position(), solar_cam.target, {0.0f, 1.0f, 0.0f},
                        solar_cam.fov_y, vp_w, vp_h, mouse_x, mouse_y, ray_o_w, ray_d_w);
    const MoonSolarTransform tr = build_moon_solar_transform(eph);
    const Vec3 ray_o = xform_point(tr.inv_moon_world, ray_o_w);
    const Vec3 ray_d = normalize(xform_dir(tr.inv_rot, ray_d_w));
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

    for (const auto& st : topo.states()) {
        if (dot(st.center_dir, eye_dir) < 0.28f) continue;
        const Vec3 p = eval_lunar_surface_pos(st.center_dir, 0.05f);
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
        lbl.font_scale = 0.96f;
        lbl.visible = true;
        out.push_back(std::move(lbl));
    }
    return out;
}

std::vector<ProjectedLunarLabel> LunarRenderer::project_state_labels_in_solar(const LunarTopology& topo,
                                                                              const SolarCamera& solar_cam,
                                                                              const SolarEphemeris& eph,
                                                                              float vp_w,
                                                                              float vp_h,
                                                                              bool is_zh) const {
    std::vector<ProjectedLunarLabel> out;
    const float aspect = std::max(0.01f, vp_w / std::max(1.0f, vp_h));
    const Vec3 eye_w = solar_cam.eye_position();
    const Mat4 solar_vp = Mat4::look_at_lh(eye_w, solar_cam.target, {0.0f, 1.0f, 0.0f}) *
                          Mat4::perspective_fov_lh(solar_cam.fov_y, aspect, 0.06f, 1600.0f);
    const MoonSolarTransform tr = build_moon_solar_transform(eph);
    const Mat4 local_vp = tr.moon_world * solar_vp;
    const Vec3 local_eye = xform_point(tr.inv_moon_world, eye_w);
    const Vec3 eye_dir = normalize(local_eye);

    for (const auto& st : topo.states()) {
        if (dot(st.center_dir, eye_dir) < 0.30f) continue;
        const Vec3 p = eval_lunar_surface_pos(st.center_dir, 0.05f);
        Vec2 scr{};
        float depth = 0.0f;
        if (!project_point_lh(local_vp, p, vp_w, vp_h, scr, depth)) continue;
        if (scr.x < 40.0f || scr.x > vp_w - 40.0f || scr.y < 90.0f || scr.y > vp_h - 40.0f) continue;

        ProjectedLunarLabel lbl{};
        lbl.state_id = st.id;
        lbl.screen = scr;
        lbl.text = topo.display_state_name(st.id, is_zh);
        lbl.owner_tag = topo.dominant_state_owner(st.id);
        lbl.is_country_name = false;
        lbl.font_scale = 0.96f;
        lbl.visible = true;
        out.push_back(std::move(lbl));
    }
    return out;
}

void LunarRenderer::solar_minimap_view_box(const SolarCamera& solar_cam,
                                           const SolarEphemeris& eph,
                                           float& out_u_center,
                                           float& out_v_center,
                                           float& out_half_u,
                                           float& out_half_v) {
    const MoonSolarTransform tr = build_moon_solar_transform(eph);
    const Vec3 local_eye = xform_point(tr.inv_moon_world, solar_cam.eye_position());
    const Vec2 uv = dir_to_equirect_uv(normalize(local_eye));
    float u_disp = uv.x + 0.5f;
    if (u_disp >= 1.0f) u_disp -= 1.0f;
    out_u_center = u_disp;
    out_v_center = uv.y;
    const float equiv_dist = length(local_eye);
    const float span = clampf((equiv_dist - LunarCamera::kMoonRadius) / 48.0f, 0.06f, 0.44f);
    out_half_u = clampf(span * 0.60f, 0.05f, 0.28f);
    out_half_v = clampf(span * 0.42f, 0.05f, 0.22f);
}

void LunarRenderer::focus_solar_cam_on_lunar_dir(SolarCamera& solar_cam,
                                                 const SolarEphemeris& eph,
                                                 const Vec3& local_unit_dir) {
    const MoonSolarTransform tr = build_moon_solar_transform(eph);
    const Vec3 world_dir = normalize(xform_dir(tr.rot, normalize(local_unit_dir)));
    solar_cam.pitch_goal = clampf(std::asin(clampf(world_dir.y, -1.0f, 1.0f)), -1.42f, 1.42f);
    solar_cam.yaw_goal = std::atan2(world_dir.z, world_dir.x);
}

void LunarRenderer::rasterize_minimap_rgba(const LunarTopology& topo,
                                           LunarMapMode map_mode,
                                           std::vector<uint8_t>& out_rgba) {
    out_rgba.resize(static_cast<size_t>(kMinimapW) * static_cast<size_t>(kMinimapH) * 4u);
    const int mw = topo.map_width();
    const int mh = topo.map_height();
    const bool has_map = (mw > 0 && mh > 0 && topo.id_map().size() >= static_cast<size_t>(mw) * static_cast<size_t>(mh));

    for (int y = 0; y < kMinimapH; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(kMinimapH);
        const int sy = has_map ? std::clamp(static_cast<int>(v * mh), 0, mh - 1) : 0;
        for (int x = 0; x < kMinimapW; ++x) {
            // Center prime meridian (0 deg, Mare Tranquillitatis nearside) in the middle of the Lunar Minimap!
            float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(kMinimapW) - 0.5f;
            if (u < 0.0f) u += 1.0f;
            const int sx = has_map ? std::clamp(static_cast<int>(u * mw), 0, mw - 1) : 0;
            const Vec3 d = equirect_uv_to_dir(u, v);

            float mare = 0.0f, crater = 0.0f;
            const float h = topo.sample_height_at_dir(d, mare, crater);
            float base = clampf(lerpf(0.52f, 0.24f, mare) + (h - 0.35f) * 0.16f + crater * 0.10f, 0.16f, 0.78f);

            float r = base * 0.94f, g = base * 0.96f, b = base * 1.01f;
            const uint16_t pid = has_map ? topo.id_map()[static_cast<size_t>(sy) * static_cast<size_t>(mw) + static_cast<size_t>(sx)] : 0u;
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

                const int step_px = std::max(1, (mw * 3) / 1024);
                const uint16_t pid_r = topo.id_map()[static_cast<size_t>(sy) * static_cast<size_t>(mw) +
                                                     static_cast<size_t>((sx + step_px) % mw)];
                const uint16_t pid_d = topo.id_map()[static_cast<size_t>(std::min(mh - 1, sy + step_px)) *
                                                     static_cast<size_t>(mw) + static_cast<size_t>(sx)];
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

float estimate_mapname_aspect(const std::string& utf8_text) {
    if (utf8_text.empty()) return 3.0f;
    int chars = 0;
    bool has_cjk = false;
    for (size_t i = 0; i < utf8_text.size();) {
        const unsigned char c = static_cast<unsigned char>(utf8_text[i]);
        if (c < 0x80u) { ++i; ++chars; }
        else if ((c & 0xE0u) == 0xC0u) { i += 2u; ++chars; }
        else if ((c & 0xF0u) == 0xE0u) { i += 3u; ++chars; has_cjk = true; }
        else { i += 4u; ++chars; has_cjk = true; }
    }
    if (chars <= 1) return 1.4f;
    if (has_cjk) {
        const float per_char = (chars <= 4) ? 1.32f : 0.96f;
        return clampf(static_cast<float>(chars) * per_char, 1.5f, 7.2f);
    }
    return clampf(static_cast<float>(chars) * 0.62f, 1.8f, 7.5f);
}

Vec3 LunarRenderer::eval_mapname_ribbon_dir(const LunarMapNamePlacement& pl, float s, float t) {
    const float u = pl.u_mid + s * pl.half_w;
    const float v = pl.v_mid + pl.curve_v * (1.0f - s * s) + t * pl.half_h;
    return normalize(pl.cdir + pl.right_ax * u + pl.up_ax * v);
}

std::vector<LunarMapNamePlacement> LunarRenderer::compute_country_mapname_placements(
    const LunarTopology& topo,
    bool is_zh,
    const std::unordered_map<std::string, float>* aspect_overrides) {
    std::vector<LunarMapNamePlacement> out;
    const auto& provs = topo.provinces();
    if (provs.empty()) return out;

    const size_t max_pid = static_cast<size_t>(topo.max_province_id()) + 1u;
    std::vector<uint8_t> visited(max_pid, 0u);

    struct CompInfo {
        std::string owner_tag;
        std::vector<uint16_t> pids;
        uint64_t pixel_area = 0;
    };
    std::unordered_map<std::string, std::vector<CompInfo>> by_tag;

    // 1. BFS Connected-Component Territory Splitting (Mainland + EVERY disconnected Enclave/Exclave!)
    for (const auto& pr0 : provs) {
        if (pr0.id == 0 || pr0.id >= max_pid || visited[pr0.id] || pr0.owner_tag.empty()) continue;
        const std::string& tag = pr0.owner_tag;
        CompInfo comp{};
        comp.owner_tag = tag;
        std::vector<uint16_t> q;
        q.push_back(pr0.id);
        visited[pr0.id] = 1u;
        size_t head = 0;
        while (head < q.size()) {
            const uint16_t cur_id = q[head++];
            const LunarProvince* cp = topo.province(cur_id);
            if (!cp) continue;
            comp.pids.push_back(cur_id);
            comp.pixel_area += static_cast<uint64_t>(std::max<uint32_t>(1u, cp->pixel_area));
            for (uint16_t nb_id : cp->neighbors) {
                if (nb_id == 0 || nb_id >= max_pid) continue;
                if (visited[nb_id]) continue;
                const LunarProvince* np = topo.province(nb_id);
                if (np && np->owner_tag == tag) {
                    visited[nb_id] = 1u;
                    q.push_back(nb_id);
                }
            }
        }
        if (!comp.pids.empty()) {
            by_tag[tag].push_back(std::move(comp));
        }
    }

    auto owns_dir = [&](const std::string& tag, const Vec3& d) -> bool {
        const uint16_t pid = topo.lookup_province_dir(d);
        const LunarProvince* pr = topo.province(pid);
        return pr && pr->owner_tag == tag;
    };

    // 2. For every country's mainland AND every enclave: compute interior pole-of-inaccessibility anchor,
    //    multi-angle curved Bezier spine, and binary-searched 100% strictly-inscribed scale (ZERO border overflow!)
    for (auto& kv : by_tag) {
        const std::string& tag = kv.first;
        auto& comps = kv.second;
        std::sort(comps.begin(), comps.end(), [](const CompInfo& a, const CompInfo& b) {
            return a.pixel_area > b.pixel_area;
        });

        const std::string display_text = topo.resolve_country_display_name(tag, is_zh);
        if (display_text.empty()) continue;

        float aspect = estimate_mapname_aspect(display_text);
        if (aspect_overrides) {
            auto ait = aspect_overrides->find(tag);
            if (ait != aspect_overrides->end() && ait->second > 0.5f) {
                aspect = ait->second;
            }
        }
        aspect = clampf(aspect, 1.15f, 8.5f);

        for (size_t ci = 0; ci < comps.size(); ++ci) {
            const CompInfo& comp = comps[ci];

            // Multi-source BFS from border provinces to compute interior depth (HOI4 pole of inaccessibility!)
            std::unordered_map<uint16_t, int> depth;
            depth.reserve(comp.pids.size() * 2u);
            std::vector<uint16_t> dq;
            for (uint16_t pid : comp.pids) {
                const LunarProvince* pr = topo.province(pid);
                if (!pr) continue;
                bool touches_foreign = false;
                for (uint16_t nb : pr->neighbors) {
                    const LunarProvince* np = topo.province(nb);
                    if (!np || np->owner_tag != tag) { touches_foreign = true; break; }
                }
                if (touches_foreign) {
                    depth[pid] = 0;
                    dq.push_back(pid);
                } else {
                    depth[pid] = 9999;
                }
            }
            for (size_t h = 0; h < dq.size(); ++h) {
                const uint16_t cid = dq[h];
                const int cd = depth[cid];
                const LunarProvince* pr = topo.province(cid);
                if (!pr) continue;
                for (uint16_t nb : pr->neighbors) {
                    auto dit = depth.find(nb);
                    if (dit != depth.end() && dit->second > cd + 1) {
                        dit->second = cd + 1;
                        dq.push_back(nb);
                    }
                }
            }

            Vec3 weighted_sum{};
            uint16_t best_pid = comp.pids[0];
            double best_anchor_score = -1.0;
            for (uint16_t pid : comp.pids) {
                const LunarProvince* pr = topo.province(pid);
                if (!pr) continue;
                const int d = (depth[pid] < 9999) ? depth[pid] : 1;
                const double w = static_cast<double>((d + 1) * (d + 1)) * static_cast<double>(std::max<uint32_t>(1u, pr->pixel_area));
                weighted_sum += pr->center_dir * static_cast<float>(w);
                if (w > best_anchor_score) {
                    best_anchor_score = w;
                    best_pid = pid;
                }
            }
            Vec3 cdir = (length(weighted_sum) > 1e-4f) ? normalize(weighted_sum) : topo.province(best_pid)->center_dir;
            if (!owns_dir(tag, cdir)) {
                cdir = topo.province(best_pid)->center_dir;
            }

            const bool is_polar = (std::fabs(cdir.y) > 0.78f);
            const Vec3 up_ref = is_polar
                ? Vec3{0.0f, 0.0f, (cdir.y < 0.0f) ? -1.0f : 1.0f}
                : Vec3{0.0f, 1.0f, 0.0f};
            const Vec3 base_right = normalize(cross(cdir, up_ref));
            const Vec3 base_up    = normalize(cross(base_right, cdir));

            static constexpr float kTiltDegs[] = {-28.0f, -18.0f, -9.0f, 0.0f, 9.0f, 18.0f, 28.0f};
            const int tilt_cnt = is_polar ? 1 : 7;

            LunarMapNamePlacement best_pl{};
            best_pl.owner_tag = tag;
            best_pl.display_text = display_text;
            best_pl.cdir = cdir;
            best_pl.right_ax = base_right;
            best_pl.up_ax = base_up;
            best_pl.province_count = static_cast<uint32_t>(comp.pids.size());
            best_pl.pixel_area = comp.pixel_area;
            best_pl.is_enclave = (ci > 0u);
            float best_score = -1.0f;

            for (int ti = 0; ti < tilt_cnt; ++ti) {
                const float tilt = is_polar ? 0.0f : (kTiltDegs[ti] * kDeg2Rad);
                const Vec3 rax = normalize(base_right * std::cos(tilt) + base_up * std::sin(tilt));
                const Vec3 uax = normalize(cross(rax, cdir));

                auto walk_ray = [&](float u0, float v0, float du, float dv, float max_dist) -> float {
                    float dist = 0.0f;
                    constexpr float kStep = 0.008f;
                    while (dist + kStep <= max_dist) {
                        const float nxt = dist + kStep;
                        const Vec3 d = normalize(cdir + rax * (u0 + du * nxt) + uax * (v0 + dv * nxt));
                        if (!owns_dir(tag, d)) break;
                        dist = nxt;
                    }
                    return dist;
                };

                const float v_pos0 = walk_ray(0.0f, 0.0f, 0.0f,  1.0f, 0.70f);
                const float v_neg0 = walk_ray(0.0f, 0.0f, 0.0f, -1.0f, 0.70f);
                const float v_mid0 = 0.5f * (v_pos0 - v_neg0);
                const float u_pos  = walk_ray(0.0f, v_mid0,  1.0f, 0.0f, 0.95f);
                const float u_neg  = walk_ray(0.0f, v_mid0, -1.0f, 0.0f, 0.95f);
                const float u_mid  = 0.5f * (u_pos - u_neg);

                const float v_posC = walk_ray(u_mid, v_mid0, 0.0f,  1.0f, 0.65f);
                const float v_negC = walk_ray(u_mid, v_mid0, 0.0f, -1.0f, 0.65f);
                const float v_mid  = v_mid0 + 0.5f * (v_posC - v_negC);

                // Re-center u_mid at the refined vertical centerline v_mid so diagonal/curved limb enclaves
                // stay symmetrically buffered from BOTH left and right national borders!
                const float u_pos2 = walk_ray(u_mid, v_mid,  1.0f, 0.0f, 0.95f);
                const float u_neg2 = walk_ray(u_mid, v_mid, -1.0f, 0.0f, 0.95f);
                const float u_mid2 = u_mid + 0.5f * (u_pos2 - u_neg2);
                const float span_h2 = std::max(0.010f, 0.5f * (u_pos2 + u_neg2));

                float curve_v = 0.0f;
                const float u_L = u_mid2 - 0.54f * span_h2;
                const float u_R = u_mid2 + 0.54f * span_h2;
                if (owns_dir(tag, normalize(cdir + rax * u_L + uax * v_mid)) &&
                    owns_dir(tag, normalize(cdir + rax * u_R + uax * v_mid))) {
                    const float vL = v_mid + 0.5f * (walk_ray(u_L, v_mid, 0.0f, 1.0f, 0.45f) - walk_ray(u_L, v_mid, 0.0f, -1.0f, 0.45f));
                    const float vR = v_mid + 0.5f * (walk_ray(u_R, v_mid, 0.0f, 1.0f, 0.45f) - walk_ray(u_R, v_mid, 0.0f, -1.0f, 0.45f));
                    const float raw_camber = v_mid - 0.5f * (vL + vR);
                    curve_v = clampf(raw_camber * 0.56f, -0.11f * span_h2, 0.11f * span_h2);
                }

                auto ribbon_fits = [&](float hw, float& out_hh) -> bool {
                    float hh = hw / aspect;
                    if (hh > 0.130f) {
                        hh = 0.130f;
                        hw = hh * aspect;
                    }
                    out_hh = hh;
                    // Generous fixed angular border-clearance margin (covers border ribbon + outline + limb foreshortening!)
                    // so even narrow single-state enclaves near the lunar limb keep crisp breathing room on ALL 4 sides!
                    constexpr float kBorderPadU = 0.050f;
                    constexpr float kBorderPadV = 0.032f;
                    LunarMapNamePlacement tmp{};
                    tmp.cdir = cdir; tmp.right_ax = rax; tmp.up_ax = uax;
                    tmp.u_mid = u_mid2; tmp.v_mid = v_mid; tmp.curve_v = curve_v;
                    tmp.half_w = hw + kBorderPadU;
                    tmp.half_h = hh + kBorderPadV;
                    for (int iu = 0; iu <= 20; ++iu) {
                        const float s = -1.03f + 2.06f * (static_cast<float>(iu) / 20.0f);
                        for (int iv = 0; iv <= 4; ++iv) {
                            const float t = -1.05f + 2.10f * (static_cast<float>(iv) / 4.0f);
                            if (!owns_dir(tag, eval_mapname_ribbon_dir(tmp, s, t))) {
                                return false;
                            }
                        }
                    }
                    return true;
                };

                float lo = 0.004f;
                float hi = std::min(0.60f, span_h2);
                float hh_dummy = 0.01f;
                if (!ribbon_fits(lo, hh_dummy)) {
                    curve_v = 0.0f;
                }
                for (int it = 0; it < 14; ++it) {
                    const float mid = 0.5f * (lo + hi);
                    if (ribbon_fits(mid, hh_dummy)) lo = mid;
                    else hi = mid;
                }

                float final_hw = lo * 0.80f;
                float final_hh = final_hw / aspect;
                if (final_hh > 0.120f) {
                    final_hh = 0.120f;
                    final_hw = final_hh * aspect;
                }
                for (int shrink = 0; shrink < 5; ++shrink) {
                    float chk_hh = 0.0f;
                    if (ribbon_fits(final_hw, chk_hh)) break;
                    final_hw *= 0.80f;
                    final_hh = final_hw / aspect;
                }

                const float area_score = final_hw * final_hh * (0.86f + 0.14f * std::cos(tilt));
                if (area_score > best_score) {
                    best_score = area_score;
                    best_pl.right_ax = rax;
                    best_pl.up_ax    = uax;
                    best_pl.u_mid    = u_mid2;
                    best_pl.v_mid    = v_mid;
                    best_pl.curve_v  = curve_v;
                    best_pl.half_w   = final_hw;
                    best_pl.half_h   = final_hh;
                }
            }

            if (best_pl.half_w >= 0.005f) {
                out.push_back(std::move(best_pl));
            }
        }
    }

    return out;
}

} // namespace pp
