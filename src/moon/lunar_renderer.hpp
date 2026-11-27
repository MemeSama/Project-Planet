#pragma once

#include "math3d.hpp"
#include "moon/lunar_topology.hpp"
#include "solar/ephemeris.hpp"

#include <cstdint>
#include <string>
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

struct LunarCamera {
    static constexpr float kMoonRadius   = 10.0f;
    static constexpr float kMinDistance  = 12.8f; // Close HOI4 tactical surface zoom
    static constexpr float kMaxDistance  = 46.0f; // High orbital view
    static constexpr float kSpaceTrigger = 43.0f; // Zooming past this seamlessly enters Solar System view

    float lat = 0.16f;        // rad, [-1.48, +1.48]
    float lon = 0.52f;        // rad (facing Mare Tranquillitatis by default!)
    float distance = 22.0f;   // distance from Moon center
    float lat_goal = 0.16f;
    float lon_goal = 0.52f;
    float distance_goal = 22.0f;
    float fov_y = 44.0f * kDeg2Rad;

    Vec3 surface_focus_dir() const {
        const float cl = std::cos(lat);
        return normalize(Vec3{cl * std::cos(lon), std::sin(lat), cl * std::sin(lon)});
    }

    // Subtle HOI4-like tilt when zoomed in close to the lunar surface; levels out in high orbit.
    float tilt_angle() const {
        const float t = clampf((distance - kMinDistance) / (26.0f - kMinDistance), 0.0f, 1.0f);
        return lerpf(0.30f, 0.0f, t);
    }

    Vec3 eye_position() const {
        const Vec3 radial = surface_focus_dir();
        Vec3 world_up{0.0f, 1.0f, 0.0f};
        Vec3 east = cross(world_up, radial);
        if (length(east) < 1e-4f) east = {0.0f, 0.0f, 1.0f};
        east = normalize(east);
        const Vec3 north = normalize(cross(radial, east));

        const float tilt = tilt_angle();
        // Pull camera slightly south of focus point so close-up view looks forward across the lunar horizon
        // (and lets Earth/Space shine over the lunar limb!).
        const float alt = std::max(1.8f, distance - kMoonRadius);
        const Vec3 anchor = radial * kMoonRadius;
        return anchor + radial * (alt * std::cos(tilt)) - north * (alt * std::sin(tilt) * 0.92f);
    }

    Vec3 look_target() const {
        const float t = clampf((distance - kMinDistance) / (28.0f - kMinDistance), 0.0f, 1.0f);
        return surface_focus_dir() * lerpf(kMoonRadius, 0.0f, t);
    }

    Vec3 camera_up() const {
        const Vec3 radial = surface_focus_dir();
        Vec3 world_up{0.0f, 1.0f, 0.0f};
        Vec3 east = cross(world_up, radial);
        if (length(east) < 1e-4f) east = {0.0f, 0.0f, 1.0f};
        east = normalize(east);
        return normalize(cross(radial, east));
    }

    void focus_dir(const Vec3& unit_dir) {
        const Vec3 n = normalize(unit_dir);
        lat_goal = clampf(std::asin(clampf(n.y, -1.0f, 1.0f)), -1.46f, 1.46f);
        lon_goal = std::atan2(n.z, n.x);
    }

    void pan_by_screen_delta(float dx_px, float dy_px, float vp_h) {
        const float scale = (distance / kMoonRadius) * (1.85f / std::max(240.0f, vp_h));
        lon_goal -= dx_px * scale / std::max(0.25f, std::cos(lat_goal));
        lat_goal = clampf(lat_goal + dy_px * scale, -1.46f, 1.46f);
    }

    void tick(float dt) {
        const float k = 1.0f - std::exp(-clampf(dt, 0.001f, 0.1f) * 10.0f);
        // Shortest-angle wrap for longitude smoothing
        float dlon = lon_goal - lon;
        while (dlon > kPi) dlon -= kTwoPi;
        while (dlon < -kPi) dlon += kTwoPi;
        lon += dlon * k;
        lat = lerpf(lat, lat_goal, k);
        distance = lerpf(distance, distance_goal, k);
    }

    // Current minimap UV center & half-extents for drawing the live camera box on the Lunar Minimap
    void minimap_view_box(float& out_u_center, float& out_v_center, float& out_half_u, float& out_half_v) const {
        const Vec2 uv = dir_to_equirect_uv(surface_focus_dir());
        out_u_center = uv.x;
        out_v_center = uv.y;
        const float span = clampf((distance - kMoonRadius) / (kMaxDistance - kMoonRadius), 0.06f, 0.45f);
        out_half_u = clampf(span * 0.65f, 0.04f, 0.30f);
        out_half_v = clampf(span * 0.45f, 0.04f, 0.24f);
    }
};

struct ProjectedLunarLabel {
    uint16_t    state_id = 0;
    Vec2        screen{};
    std::string text;
    std::string owner_tag;
    bool        visible = false;
};

// Native DX11 3D Spherical Moon Renderer (Normalized Cube-Sphere + GPU borders + .obj landmarks + live Minimap SRV).
class LunarRenderer {
public:
    static constexpr int kMinimapW = 320;
    static constexpr int kMinimapH = 160;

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
                           float time_sec);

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

    // Project visible Strategic State name labels onto screen for HUD overlay rendering
    std::vector<ProjectedLunarLabel> project_state_labels(const LunarTopology& topo,
                                                          const LunarCamera& cam,
                                                          float vp_w,
                                                          float vp_h,
                                                          bool is_zh) const;

    // CPU-side minimap RGBA rasterizer (also testable without GPU)
    static void rasterize_minimap_rgba(const LunarTopology& topo,
                                       LunarMapMode map_mode,
                                       std::vector<uint8_t>& out_rgba);

    bool is_ready() const { return ready_; }

private:
    bool ready_ = false;
    struct GpuState;
    GpuState* gpu_ = nullptr;
};

} // namespace pp
