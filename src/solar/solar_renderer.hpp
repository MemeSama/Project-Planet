#pragma once

#include "math3d.hpp"
#include "solar/ephemeris.hpp"

#include <cstdint>
#include <string>
#include <vector>

#if defined(_WIN32)
struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11RenderTargetView;
struct ID3D11DepthStencilView;
#endif

namespace pp {

struct SolarCamera {
    Vec3  target{42.0f, 0.0f, 0.0f};
    Vec3  target_goal{42.0f, 0.0f, 0.0f};
    float yaw = 0.65f;
    float pitch = 0.52f;
    float distance = 68.0f;
    float yaw_goal = 0.65f;
    float pitch_goal = 0.52f;
    float distance_goal = 68.0f;
    float fov_y = 48.0f * kDeg2Rad;

    Vec3 eye_position() const {
        const float cp = std::cos(pitch);
        const float sp = std::sin(pitch);
        return target + Vec3{
            std::cos(yaw) * cp * distance,
            sp * distance,
            std::sin(yaw) * cp * distance
        };
    }

    void tick(float dt) {
        const float k = 1.0f - std::exp(-std::clamp(dt, 0.001f, 0.1f) * 9.0f);
        target = lerp3(target, target_goal, k);
        yaw = lerpf(yaw, yaw_goal, k);
        pitch = lerpf(pitch, pitch_goal, k);
        distance = lerpf(distance, distance_goal, k);
    }
};

struct ProjectedBodyMarker {
    BodyId id = BodyId::Earth;
    Vec2   screen{};
    float  screen_radius_px = 12.0f;
    bool   visible = false;
    bool   playable = false;
};

// Native DX11 3D Stellaris-style Solar System & Cross-Planet Skybox Renderer.
class SolarRenderer {
public:
    SolarRenderer() = default;
    ~SolarRenderer();

    SolarRenderer(const SolarRenderer&) = delete;
    SolarRenderer& operator=(const SolarRenderer&) = delete;

#if defined(_WIN32)
    bool init_dx11(ID3D11Device* device, const std::string& assets_root, std::string& err);
    void shutdown_dx11();

    // Renders the full Stellaris-style Solar System scene (deep-space starfield, Sun + corona,
    // natural cloud/atmosphere Earth with no HOI4 borders, orbiting Moon, 7 placeholder planets,
    // Saturn/Uranus rings, and interactive orbital rings).
    void render_solar_system(ID3D11DeviceContext* ctx,
                             ID3D11RenderTargetView* rtv,
                             ID3D11DepthStencilView* dsv,
                             uint32_t vp_w,
                             uint32_t vp_h,
                             const SolarEphemeris& eph,
                             const SolarCamera& cam,
                             BodyId hovered_body,
                             BodyId selected_body,
                             float time_sec,
                             BodyId skip_body = BodyId::Count);

    // Renders the unified deep-space skybox + visible other celestial bodies (Earth from Moon,
    // Moon/Sun/planets from Earth!) using the active view-projection matrix & observer body.
    // When depth_test_existing_world=true (Earth SKY_BACKDROP drawn AFTER 3D Earth terrain),
    // starfield & sky bodies render strictly at far plane z=1.0 with read-only depth test so Earth
    // terrain/water is NEVER overwritten!
    void render_planet_sky(ID3D11DeviceContext* ctx,
                           uint32_t vp_w,
                           uint32_t vp_h,
                           const SolarEphemeris& eph,
                           BodyId observer_body,
                           const Vec3& cam_eye,
                           const Mat4& view_proj_lh,
                           float time_sec,
                           bool depth_test_existing_world,
                           float earth_map_w = 5632.0f,
                           float earth_map_h = 2048.0f,
                           float earth_water_height = 9.5f,
                           float earth_equator_ratio = 672.0f / 2048.0f,
                           const Vec3& cam_look_dir = {0.0f, -0.85f, 0.52f});

    // Renders the geographic Earth polar core (Arctic sea ice cap + Southern Ocean & procedural Antarctica)
    // directly into HOI4's MainScene RTV+DSV during Earth SKY_BACKDROP, seamlessly completing a 1:1 round sphere!
    void render_earth_polar_caps(ID3D11DeviceContext* ctx,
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
                                 float time_sec);
#endif

    // Pure CPU picking & screen-label projection (testable without GPU!)
    bool pick_body_screen(const SolarEphemeris& eph,
                          const SolarCamera& cam,
                          float vp_w,
                          float vp_h,
                          float mouse_x,
                          float mouse_y,
                          BodyId& out_body) const;

    std::vector<ProjectedBodyMarker> project_body_markers(const SolarEphemeris& eph,
                                                          const SolarCamera& cam,
                                                          float vp_w,
                                                          float vp_h) const;

    bool is_ready() const { return ready_; }

private:
    bool ready_ = false;
    struct GpuState;
    GpuState* gpu_ = nullptr;
};

} // namespace pp
