#pragma once

#include "math3d.hpp"
#include "moon/lunar_topology.hpp"
#include "solar/ephemeris.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11RenderTargetView;
struct ID3D11DepthStencilView;
struct ID3D11ShaderResourceView;
#endif

namespace pp {

class SolarRenderer;
struct SolarCamera;

// Smooth, gimbal-free spherical orbital camera for the 3D Moon.
// Uses exact analytic (radial, east, north) spherical basis so `camera_up` NEVER flips or inverts!
struct LunarCamera {
    static constexpr float kMoonRadius   = 10.0f;
    static constexpr float kMinDistance  = 13.0f; // Close HOI4 tactical surface zoom (alt = 3.0)
    static constexpr float kMaxDistance  = 44.0f; // High orbital view (alt = 34.0)
    static constexpr float kSpaceTrigger = 43.2f; // Ceiling for wheel-out Space transition

    float lat = 0.16f;        // rad, clamped [-1.35, +1.35] (~ +/- 77 deg, zero pole flip)
    float lon = 0.52f;        // rad (facing Mare Tranquillitatis by default)
    float distance = 22.0f;   // distance from Moon center
    float lat_goal = 0.16f;
    float lon_goal = 0.52f;
    float distance_goal = 22.0f;
    float fov_y = 44.0f * kDeg2Rad;

    Vec3 surface_focus_dir() const {
        const float cl = std::cos(lat);
        return normalize(Vec3{cl * std::cos(lon), std::sin(lat), cl * std::sin(lon)});
    }

    // Exact analytic unit East vector (d(radial)/d(lon) normalized) — always orthogonal to radial & +Y.
    Vec3 surface_east() const {
        return normalize(Vec3{-std::sin(lon), 0.0f, std::cos(lon)});
    }

    // Exact analytic unit North vector (d(radial)/d(lat)) — ALWAYS points toward +Y North Pole, never flips!
    Vec3 surface_north() const {
        const float sl = std::sin(lat), cl = std::cos(lat);
        return normalize(Vec3{-sl * std::cos(lon), cl, -sl * std::sin(lon)});
    }

    // Gentle HOI4-like horizon tilt close to the lunar surface; smoothly levels to pure orbital view as you zoom out.
    float tilt_angle() const {
        const float alt = std::max(2.5f, distance - kMoonRadius);
        const float t = smoothstep(3.0f, 19.0f, alt);
        return lerpf(0.32f, 0.0f, t);
    }

    Vec3 eye_position() const {
        const Vec3 radial = surface_focus_dir();
        const Vec3 north  = surface_north();
        const float alt   = std::max(2.6f, distance - kMoonRadius);
        const float tilt  = tilt_angle();
        // Orbit around surface focus anchor along tilted south-radial arc (always cleanly above surface!)
        const Vec3 anchor = radial * kMoonRadius;
        return anchor + radial * (alt * std::cos(tilt)) - north * (alt * std::sin(tilt));
    }

    Vec3 look_target() const {
        const float alt = std::max(2.6f, distance - kMoonRadius);
        const float t = smoothstep(8.0f, 26.0f, alt);
        return surface_focus_dir() * lerpf(kMoonRadius, 0.0f, t);
    }

    Vec3 camera_up() const {
        return surface_north();
    }

    void focus_dir(const Vec3& unit_dir) {
        const Vec3 n = normalize(unit_dir);
        lat_goal = clampf(std::asin(clampf(n.y, -1.0f, 1.0f)), -1.35f, 1.35f);
        lon_goal = std::atan2(n.z, n.x);
    }

    // Dragging RIGHT moves the Moon RIGHT (camera pans West = -lon);
    // Dragging DOWN moves the Moon DOWN (camera pans North = +lat).
    // Sensitivity scales proportionally to altitude above the surface & clamps sudden mouse jumps!
    void pan_by_screen_delta(float dx_px, float dy_px, float vp_h) {
        const float cdx = clampf(dx_px, -80.0f, 80.0f);
        const float cdy = clampf(dy_px, -80.0f, 80.0f);
        const float alt = std::max(2.6f, distance - kMoonRadius);
        const float ang_scale = clampf(alt / kMoonRadius, 0.22f, 2.8f) * (1.45f / std::max(360.0f, vp_h));
        lon_goal -= cdx * ang_scale / std::max(0.30f, std::cos(lat_goal));
        lat_goal = clampf(lat_goal + cdy * ang_scale, -1.35f, 1.35f);
    }

    void pan_continuous(float right_input, float up_input, float dt) {
        const float alt = std::max(2.6f, distance - kMoonRadius);
        const float rad_per_sec = clampf(alt / kMoonRadius, 0.22f, 2.4f) * 0.72f;
        lon_goal += right_input * rad_per_sec * dt / std::max(0.30f, std::cos(lat_goal));
        lat_goal = clampf(lat_goal + up_input * rad_per_sec * dt, -1.35f, 1.35f);
    }

    void tick(float dt) {
        const float k = 1.0f - std::exp(-clampf(dt, 0.001f, 0.06f) * 12.0f);
        float dlon = lon_goal - lon;
        while (dlon > kPi) dlon -= kTwoPi;
        while (dlon < -kPi) dlon += kTwoPi;
        lon += dlon * k;
        while (lon > kPi) lon -= kTwoPi;
        while (lon < -kPi) lon += kTwoPi;
        while (lon_goal > kPi) lon_goal -= kTwoPi;
        while (lon_goal < -kPi) lon_goal += kTwoPi;
        lat = lerpf(lat, lat_goal, k);
        distance = lerpf(distance, distance_goal, k);
    }

    void minimap_view_box(float& out_u_center, float& out_v_center, float& out_half_u, float& out_half_v) const {
        const Vec2 uv = dir_to_equirect_uv(surface_focus_dir());
        // Center prime meridian (0 deg, Mare Tranquillitatis nearside) in the middle of the minimap so box never splits!
        float u_disp = uv.x + 0.5f;
        if (u_disp >= 1.0f) u_disp -= 1.0f;
        out_u_center = u_disp;
        out_v_center = uv.y;
        const float span = clampf((distance - kMoonRadius) / (kMaxDistance - kMoonRadius), 0.05f, 0.44f);
        out_half_u = clampf(span * 0.62f, 0.04f, 0.28f);
        out_half_v = clampf(span * 0.42f, 0.04f, 0.22f);
    }
};

struct ProjectedLunarLabel {
    uint16_t    state_id = 0;
    Vec2        screen{};
    std::string text;
    std::string owner_tag;
    bool        is_country_name = false;
    float       font_scale = 1.0f;
    bool        visible = false;
};

// HOI4-faithful 3D spherical country-name ribbon placement (1 per connected territory component: mainland + every enclave!).
// Guaranteed to shrink & curve strictly inside owned borders with zero overflow into neighboring states.
struct LunarMapNamePlacement {
    std::string owner_tag;
    std::string display_text;
    Vec3        cdir{};      // Interior anchor normal (pole of inaccessibility)
    Vec3        right_ax{};  // Fitted spine right tangent
    Vec3        up_ax{};     // Fitted spine up tangent
    float       u_mid = 0.0f;
    float       v_mid = 0.0f;
    float       curve_v = 0.0f; // Gentle HOI4-style quadratic Bezier camber along territory arc
    float       half_w = 0.08f;
    float       half_h = 0.025f;
    uint32_t    province_count = 0;
    uint64_t    pixel_area = 0;
    bool        is_enclave = false;
};

// Native DX11 3D Spherical Moon Renderer with 1:1 Hearts of Iron IV `pdxmap.shader`
// + `gradient_border_apply` (2048x1024 dual-channel 9-tap distance field + 4x4 mipmapped
// terrain diffuse/normal atlas + ImprovedBlinnPhong + BORDER_LIGHT_REMOVAL_FACTOR)
// + 3D Chaikin-smoothed vector border ribbons (`border.shader`), .obj landmarks, and live Minimap SRV.
class LunarRenderer {
public:
    static constexpr int kMinimapW = 320;
    static constexpr int kMinimapH = 160;
    static constexpr int kGBWidth  = 2048;
    static constexpr int kGBHeight = 1024;

    LunarRenderer() = default;
    ~LunarRenderer();

    LunarRenderer(const LunarRenderer&) = delete;
    LunarRenderer& operator=(const LunarRenderer&) = delete;

#if defined(_WIN32)
    bool init_dx11(ID3D11Device* device,
                   const LunarTopology& topo,
                   const std::string& assets_root,
                   std::string& err);
    void shutdown_dx11();

    void render_moon_world(ID3D11DeviceContext* ctx,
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
                           bool is_zh = true);

    // Renders the full HOI4 interactive 3D Moon (4x4 regolith, dual gradient borders, 3D vector ribbons,
    // 3D lunar bases & 3D surface-draped HOI4 country names) DIRECTLY inside the live Solar System scene
    // with a silky-smooth `detail_blend` (0=pure orbital Moon -> 1=full HOI4 tactical provinces & borders)!
    void render_moon_in_solar(ID3D11DeviceContext* ctx,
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
                              float detail_blend = 1.0f);

    ID3D11ShaderResourceView* minimap_srv() const;
#endif

    // Pure CPU spherical picking (unit-testable without GPU!)
    bool pick_lunar_province(const LunarTopology& topo,
                             const LunarCamera& cam,
                             float vp_w,
                             float vp_h,
                             float mouse_x,
                             float mouse_y,
                             uint16_t& out_prov_id,
                             Vec3* out_unit_dir = nullptr) const;

    bool pick_lunar_province_in_solar(const LunarTopology& topo,
                                      const SolarCamera& solar_cam,
                                      const SolarEphemeris& eph,
                                      float vp_w,
                                      float vp_h,
                                      float mouse_x,
                                      float mouse_y,
                                      uint16_t& out_prov_id,
                                      Vec3* out_unit_dir = nullptr) const;

    // Project HOI4-style on-map strategic state labels (country names are rendered 3D draped directly on the Moon!)
    std::vector<ProjectedLunarLabel> project_state_labels(const LunarTopology& topo,
                                                          const LunarCamera& cam,
                                                          float vp_w,
                                                          float vp_h,
                                                          bool is_zh) const;

    std::vector<ProjectedLunarLabel> project_state_labels_in_solar(const LunarTopology& topo,
                                                                   const SolarCamera& solar_cam,
                                                                   const SolarEphemeris& eph,
                                                                   float vp_w,
                                                                   float vp_h,
                                                                   bool is_zh) const;

    static void solar_minimap_view_box(const SolarCamera& solar_cam,
                                       const SolarEphemeris& eph,
                                       float& out_u_center,
                                       float& out_v_center,
                                       float& out_half_u,
                                       float& out_half_v);

    static void focus_solar_cam_on_lunar_dir(SolarCamera& solar_cam,
                                             const SolarEphemeris& eph,
                                             const Vec3& local_unit_dir);

    // CPU-side minimap RGBA, HOI4 dual-channel gradient-border baker & vector border diagnostics
    static void rasterize_minimap_rgba(const LunarTopology& topo,
                                       LunarMapMode map_mode,
                                       std::vector<uint8_t>& out_rgba);
    static void bake_hoi4_gradient_border_field(const LunarTopology& topo,
                                                std::vector<uint8_t>& out_rgba);
    static void bake_hoi4_dual_gradient_borders(const LunarTopology& topo,
                                                LunarMapMode map_mode,
                                                std::vector<uint8_t>& out_ch1_rgba,
                                                std::vector<uint8_t>& out_ch2_rgba);

    // Exposed for unit testing outward-facing LH winding, border ribbon extraction,
    // and HOI4-faithful connected-component country-name + enclave placement!
    static bool verify_cubesphere_outward_winding();
    static size_t count_extracted_border_chains(const LunarTopology& topo);
    static std::vector<LunarMapNamePlacement> compute_country_mapname_placements(const LunarTopology& topo,
                                                                                 bool is_zh,
                                                                                 const std::unordered_map<std::string, float>* aspect_overrides = nullptr);
    static Vec3 eval_mapname_ribbon_dir(const LunarMapNamePlacement& pl, float s, float t);

    bool is_ready() const { return ready_; }

private:
    bool ready_ = false;
    struct GpuState;
    GpuState* gpu_ = nullptr;
#if defined(_WIN32)
    static void render_moon_passes_local(GpuState* gpu,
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
                                         float detail_blend = 1.0f);
#endif
};

} // namespace pp
