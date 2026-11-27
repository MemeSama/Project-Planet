#include <hoi4ml/api.h>

#include "math3d.hpp"
#include "moon/lunar_name_gen.hpp"
#include "moon/lunar_renderer.hpp"
#include "moon/lunar_topology.hpp"
#include "solar/ephemeris.hpp"
#include "solar/solar_renderer.hpp"
#include "ui/planet_hud.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>

#if defined(_WIN32)
#include <windows.h>
#include <windowsx.h>
#include <d3d11.h>
#endif

namespace {

using namespace pp;

static const hoi4ml_plugin_meta_t kMeta = {
    HOI4ML_ABI_VERSION,
    "project.planet",
    "星球计划 · Project Planet",
    "0.1.0",
    "MemeSama & Project Planet Contributors",
    "Permanent 3D spherical Earth, Stellaris-style Solar System view, cross-planet sky visibility, adaptive minimap, and playable 3D spherical Moon."
};

struct PlanetApp {
    const hoi4ml_host_api_t* api = nullptr;
    std::string plugin_root;
    std::string data_dir;
    std::string save_path;

    std::mutex mtx;
    ViewMode view_mode = ViewMode::EarthSurface;
    float    transition_t = 0.0f;
    Vec3     trans_start_target{};
    float    trans_start_dist = 65.0f;
    float    earth_space_reentry_cooldown = 0.0f;
    bool     earth_zoom_space_armed = false;
    int      earth_ceiling_wheel_out_ticks = 0;
    bool     moon_zoom_space_armed = true;
    double   elapsed_sec = 0.0;
    bool     has_day_phase = false;
    float    last_day_phase = 0.0f;
    bool     key_w = false, key_s = false, key_a = false, key_d = false;

    // World engines
    SolarEphemeris     ephemeris;
    SolarCamera        solar_cam;
    SolarRenderer      solar_renderer;
    LunarTopology      moon_topology;
    LunarNameGenerator moon_name_gen;
    LunarCamera        moon_camera;
    LunarRenderer      moon_renderer;
    PlanetHud          hud;

    // Selection & UI state
    BodyId       hovered_body  = BodyId::Count;
    BodyId       selected_body = BodyId::Earth;
    LunarMapMode moon_map_mode = LunarMapMode::Political;
    uint16_t     hovered_prov  = 0;
    uint16_t     selected_prov = 1; // Default Mare Tranquillitatis Sector I

    // Pointer / drag state
    float mouse_x = 0.0f;
    float mouse_y = 0.0f;
    float last_drag_x = 0.0f;
    float last_drag_y = 0.0f;
    bool  lmb_down = false;
    bool  orbit_dragging = false;
    uint32_t last_vp_w = 1920;
    uint32_t last_vp_h = 1080;
    std::chrono::steady_clock::time_point last_click_tp{};
    BodyId last_click_body = BodyId::Count;

    bool dx11_inited = false;
    bool last_minimap_visible = true;
    int  last_globe_mode_applied = -1;
    bool pre_gui_hud_ran_this_frame = false;

    // Seamless in-place Moon province gameplay directly inside Solar System view!
    // Smooth zoom-in & damped crossfade band: starts fading lunar provinces/borders/names in at 7.8 * r_moon,
    // reaches 100% crisp HOI4 tactical fidelity at 4.8 * r_moon (zero abrupt 1-frame snap!).
    static constexpr float kMoonBlendFarRatio  = 7.8f;
    static constexpr float kMoonBlendNearRatio = 4.8f;
    float moon_detail_blend = 0.0f;

    bool is_moon_gameplay_active() const {
        return view_mode == ViewMode::SolarSystem &&
               selected_body == BodyId::Moon &&
               moon_detail_blend >= 0.42f;
    }

    void log(hoi4ml_log_level_t lvl, const std::string& msg) const {
        if (api && api->log) api->log(lvl, kMeta.id, msg.c_str());
    }

    void save_moon_state() {
        // Campaign lunar state is now persisted strictly inside HOI4 .hoi4 save files via `on_save_event`!
        // Never write to a global cross-campaign / cross-mod file.
    }

    void sync_host_globe_and_minimap(bool force = false) {
        if (!api) return;
        const bool is_earth = (view_mode == ViewMode::EarthSurface);
        const int mode_key = is_earth ? 0 : 1;
        if (force || last_globe_mode_applied != mode_key) {
            if (api->set_earth_globe_config) {
                hoi4ml_globe_config_t cfg{};
                cfg.struct_size = sizeof(cfg);
                cfg.enabled = 1;
                cfg.always_spherical = 1; // Permanent 3D sphere, NO flat map unwrap!
                cfg.sphere_radius = 0.0f; // Auto map_width / (2*PI)
                cfg.equator_ratio = 672.0f / 2048.0f;
                cfg.water_height = 9.5f;
                cfg.hide_earth_political = is_earth ? 0 : 1;
                cfg.hide_earth_icons = is_earth ? 0 : 1;
                cfg.suppress_earth_picking = is_earth ? 0 : 1;
                cfg.desired_max_camera_height = 3600.0f;
                cfg.enable_sky_backdrop_hook = is_earth ? 1 : 0;
                api->set_earth_globe_config(&cfg);
            }
            last_globe_mode_applied = mode_key;
        }
        if (force || last_minimap_visible != is_earth) {
            if (api->set_vanilla_minimap_visible) {
                api->set_vanilla_minimap_visible(is_earth ? 1 : 0);
            }
            last_minimap_visible = is_earth;
        }
    }

    void enter_solar_system(BodyId focus_body) {
        if (view_mode == ViewMode::SolarSystem) {
            selected_body = focus_body;
            solar_cam.target_goal = ephemeris.state(focus_body).position;
            solar_cam.distance_goal = 64.0f;
            solar_cam.pitch_goal = 0.50f;
            return;
        }
        view_mode = ViewMode::TransitionToSpace;
        transition_t = 0.0f;
        selected_body = focus_body;
        const Vec3 bp = ephemeris.state(focus_body).position;
        solar_cam.target = bp;
        solar_cam.target_goal = bp;
        solar_cam.distance = (focus_body == BodyId::Moon) ? 5.5f : 11.0f;
        solar_cam.distance_goal = 68.0f;
        solar_cam.pitch_goal = 0.50f;
        sync_host_globe_and_minimap(true);
        log(HOI4ML_LOG_INFO, "View transition -> SolarSystem (focus=" + std::string(ephemeris.def(focus_body).key) + ")");
    }

    void fly_to_earth() {
        if (view_mode == ViewMode::EarthSurface) return;
        view_mode = ViewMode::TransitionToEarth;
        transition_t = 0.0f;
        selected_body = BodyId::Earth;
        trans_start_target = solar_cam.target;
        trans_start_dist = solar_cam.distance;
        solar_cam.target_goal = ephemeris.state(BodyId::Earth).position;
        solar_cam.distance_goal = 5.5f;
        sync_host_globe_and_minimap(true);
        log(HOI4ML_LOG_INFO, "View transition -> EarthSurface");
    }

    // Zooms smoothly onto the Moon right inside Solar System view (activating HOI4 lunar provinces in-place!).
    void focus_moon_gameplay() {
        selected_body = BodyId::Moon;
        const Vec3 mp = ephemeris.state(BodyId::Moon).position;
        const float r_moon = ephemeris.def(BodyId::Moon).visual_radius;
        if (view_mode == ViewMode::EarthSurface) {
            view_mode = ViewMode::SolarSystem;
            solar_cam.target = mp;
            solar_cam.distance = r_moon * 14.0f;
            sync_host_globe_and_minimap(true);
        } else {
            view_mode = ViewMode::SolarSystem;
        }
        solar_cam.target_goal = mp;
        solar_cam.distance_goal = r_moon * 4.2f; // ~45% screen height -> provinces & 3D Moon immediately playable!
        // Frame the scenic sunlit Mare Tranquillitatis / Tycho nearside (with 3D lunar bases!) when entering
        // from extreme polar Solar pitch, while still letting the player freely drag to +/-81 deg North/South Poles!
        if (std::fabs(solar_cam.pitch_goal) > 0.65f) {
            solar_cam.pitch_goal = 0.22f;
        }
        const Vec3 earth_dir = normalize(ephemeris.state(BodyId::Earth).position - mp);
        solar_cam.yaw_goal = std::atan2(earth_dir.z, earth_dir.x);
        log(HOI4ML_LOG_INFO, "Focused Moon in-place inside SolarSystem (seamless lunar gameplay active)");
    }

    void ensure_dx11_ready(const hoi4ml_dx11_pass_ctx_t* ctx) {
#if defined(_WIN32)
        if (dx11_inited || !ctx || !ctx->d3d11_device) return;
        auto* dev = static_cast<ID3D11Device*>(ctx->d3d11_device);
        const std::string assets = plugin_root.empty() ? "" : (plugin_root + "/assets");
        std::string err;
        if (!solar_renderer.init_dx11(dev, assets, err)) {
            log(HOI4ML_LOG_ERROR, "SolarRenderer DX11 init failed: " + err);
            return;
        }
        if (!moon_renderer.init_dx11(dev, moon_topology, assets, err)) {
            log(HOI4ML_LOG_ERROR, "LunarRenderer DX11 init failed: " + err);
            return;
        }
        dx11_inited = true;
        log(HOI4ML_LOG_INFO, "DX11 Solar + 3D Moon renderers initialized cleanly.");
#else
        (void)ctx;
#endif
    }

    void tick_simulation(float dt, const hoi4ml_world_info_t& world) {
        dt = clampf(dt, 0.001f, 0.06f);
        const bool modal_pause =
            (world.struct_size >= offsetof(hoi4ml_world_info_t, hoi4_popup_open) + sizeof(int)) &&
            (world.hoi4_popup_open >= 2);

        // When HOI4's ESC Pause Menu (`ingamemenu`) or a modal save/load/settings/quit confirmation dialog is open,
        // FREEZE the entire 3D universe completely (ephemeris, solar shaders, clouds, camera damping & WASD)!
        if (modal_pause) {
            hovered_body = BodyId::Count;
            hovered_prov = 0;
            orbit_dragging = false;
            lmb_down = false;
            key_w = key_s = key_a = key_d = false;
            if (world.in_game && !world.is_title_menu && world.has_live_camera &&
                std::isfinite(world.day_night_sun_dir[0])) {
                last_day_phase = world.day_night_sun_dir[0];
                has_day_phase = true;
            }
            return;
        }

        elapsed_sec += dt;

        // Synchronize Solar System ephemeris 1:1 with HOI4's live calendar days (`DayNight_Hour_SunDir.x` cycles [0..1) per HOI4 day)!
        // Result: Earth completes 1 orbit in 365.256 HOI4 days (1 exact year), Moon orbits Earth in 27.322 days (1 sidereal month),
        // and Space-pausing HOI4 freezes all orbital & rotational motion immediately!
        if (world.in_game && !world.is_title_menu && world.has_live_camera) {
            const float cur_phase = world.day_night_sun_dir[0];
            if (std::isfinite(cur_phase)) {
                if (has_day_phase) {
                    float dp = cur_phase - last_day_phase;
                    if (dp < -0.5f) dp += 1.0f; // wrapped past midnight
                    if (dp > 1e-6f && dp < 0.35f) {
                        ephemeris.advance(static_cast<double>(dp));
                    }
                }
                last_day_phase = cur_phase;
                has_day_phase = true;
            }
        } else {
            has_day_phase = false;
        }

        if (earth_space_reentry_cooldown > 0.0f) {
            earth_space_reentry_cooldown = std::max(0.0f, earth_space_reentry_cooldown - dt);
        }

        // Only run Space/Moon logic while inside an active HOI4 campaign (never hijack Title Menu!)
        if (!world.in_game || world.is_title_menu) {
            if (view_mode != ViewMode::EarthSurface) {
                view_mode = ViewMode::EarthSurface;
                sync_host_globe_and_minimap(true);
            }
            return;
        }

        if (view_mode == ViewMode::EarthSurface) {
            sync_host_globe_and_minimap(false);
            if (world.has_live_camera) {
                const float max_h = (world.camera_max_height >= 1800.0f) ? world.camera_max_height : 3000.0f;
                const float rearm_h = max_h * 0.84f;
                if (world.cam_pos[1] < rearm_h) {
                    earth_zoom_space_armed = true;
                    earth_ceiling_wheel_out_ticks = 0;
                }
            }
            return;
        }

        if (view_mode == ViewMode::TransitionToSpace) {
            transition_t = std::min(1.0f, transition_t + dt * 1.65f);
            solar_cam.target_goal = ephemeris.state(selected_body).position;
            solar_cam.tick(dt);
            if (transition_t >= 1.0f) {
                view_mode = ViewMode::SolarSystem;
            }
        } else if (view_mode == ViewMode::SolarSystem) {
            if (selected_body != BodyId::Count) {
                const Vec3 bp = ephemeris.state(selected_body).position;
                solar_cam.target_goal = bp;
                // Continuous WASD/Arrow spherical orbiting across both North & South Poles while zoomed on Moon!
                if (is_moon_gameplay_active()) {
                    const float rx = (key_d ? 1.0f : 0.0f) - (key_a ? 1.0f : 0.0f);
                    const float ry = (key_w ? 1.0f : 0.0f) - (key_s ? 1.0f : 0.0f);
                    if (rx != 0.0f || ry != 0.0f) {
                        const float r_moon = ephemeris.def(BodyId::Moon).visual_radius;
                        const float speed = clampf((solar_cam.distance / std::max(0.1f, r_moon)) * 0.24f, 0.35f, 1.35f);
                        solar_cam.yaw_goal += rx * speed * dt / std::max(0.32f, std::cos(solar_cam.pitch_goal));
                        solar_cam.pitch_goal = clampf(solar_cam.pitch_goal + ry * speed * dt, -1.42f, 1.42f);
                    }
                }
                solar_cam.tick(dt);
                // Tightly lock camera target to Moon center once close so Moon never drifts while orbiting Earth!
                if (selected_body == BodyId::Moon &&
                    solar_cam.distance <= ephemeris.def(BodyId::Moon).visual_radius * 8.5f) {
                    solar_cam.target = bp;
                }
            } else {
                solar_cam.tick(dt);
            }
            // Smooth temporally damped zoom crossfade for lunar provinces, borders, 3D bases & draped country names!
            float target_blend = 0.0f;
            if (selected_body == BodyId::Moon) {
                const float r_moon = std::max(0.05f, ephemeris.def(BodyId::Moon).visual_radius);
                const float ratio = solar_cam.distance / r_moon;
                target_blend = 1.0f - smoothstep(kMoonBlendNearRatio, kMoonBlendFarRatio, ratio);
            }
            const float bk = 1.0f - std::exp(-dt * 8.0f);
            moon_detail_blend = lerpf(moon_detail_blend, target_blend, bk);
            if (moon_detail_blend < 0.002f && target_blend <= 0.0f) moon_detail_blend = 0.0f;
        } else if (view_mode == ViewMode::TransitionToEarth) {
            moon_detail_blend = lerpf(moon_detail_blend, 0.0f, 1.0f - std::exp(-dt * 12.0f));
            transition_t = std::min(1.0f, transition_t + dt * 1.85f);
            const float ease = smoothstep(0.0f, 1.0f, transition_t);
            const Vec3 ep = ephemeris.state(BodyId::Earth).position;
            solar_cam.target = lerp3(trans_start_target, ep, ease);
            solar_cam.distance = lerpf(trans_start_dist, 4.2f, ease);
            if (transition_t >= 1.0f) {
                view_mode = ViewMode::EarthSurface;
                earth_space_reentry_cooldown = 1.8f;
                earth_zoom_space_armed = false;
                earth_ceiling_wheel_out_ticks = 0;
                sync_host_globe_and_minimap(true);
            }
        } else {
            view_mode = ViewMode::SolarSystem;
        }
    }
};

PlanetApp g_app;

hoi4ml_world_info_t fetch_world_info() {
    hoi4ml_world_info_t info{};
    info.struct_size = sizeof(info);
    if (g_app.api && g_app.api->get_game_world_info) {
        g_app.api->get_game_world_info(&info);
    }
    return info;
}

// -----------------------------------------------------------------------------
// DX11 Pass 1: SKY_BACKDROP (visible deep-space stars, Moon, Sun & planets from Earth!)
// -----------------------------------------------------------------------------
void on_sky_backdrop_pass(const hoi4ml_dx11_pass_ctx_t* ctx, void* /*ud*/) {
#if defined(_WIN32)
    if (!ctx || !ctx->d3d11_context) return;
    std::lock_guard<std::mutex> lk(g_app.mtx);
    const auto world = fetch_world_info();
    // Render Earth's polar ice caps, blue atmosphere & celestial bodies WHENEVER HOI4's 3D globe map
    // is actively rendering (BOTH in-game AND on the Country Select / Lobby screen!).
    if (!world.has_live_camera || g_app.view_mode != ViewMode::EarthSurface) return;
    if (!world.in_game) {
        g_app.elapsed_sec += clampf(ctx->delta_time, 0.001f, 0.06f);
    }
    g_app.ensure_dx11_ready(ctx);
    if (!g_app.dx11_inited) return;

    const Vec3 eye{world.cam_pos[0], world.cam_pos[1], world.cam_pos[2]};
    const Vec3 look = normalize(Vec3{world.cam_look_dir[0], world.cam_look_dir[1], world.cam_look_dir[2]});
    // Use altitude-adaptive forward probe (70% of cam_y) so HOI4's dynamic high-orbit near clip plane
    // NEVER clips p_ahead at cam_y=1300..2800 (previously fixed 200u aborted polar caps & blue atmosphere in orbit!).
    const Vec3 p_ahead = eye + look * std::max(200.0f, eye.y * 0.70f);

    Mat4 vp_raw{}, vp_tr{};
    std::memcpy(vp_raw.m, world.view_proj, sizeof(vp_raw.m));
    vp_tr = Mat4::transpose(vp_raw);

    auto center_err = [&](const Mat4& m) -> float {
        Vec2 s{};
        float d = 0.0f;
        if (!project_point_lh(m, p_ahead, 2.0f, 2.0f, s, d)) return 1e9f;
        return std::fabs(s.x - 1.0f) + std::fabs(s.y - 1.0f);
    };
    const float e_raw = center_err(vp_raw);
    const float e_tr  = center_err(vp_tr);
    // NEVER drop frames when CPU snapshot momentarily trails GPU: kEarthPolarCapHlsl & kEarthAtmoHaloHlsl
    // read HOI4's live GPU MainScene b0 directly on register(b1) for 0-lag, 0-stutter, 0-flicker rendering!
    const Mat4 vp = (e_raw <= e_tr) ? vp_raw : vp_tr;

    auto* d3d_ctx = static_cast<ID3D11DeviceContext*>(ctx->d3d11_context);
    // 1. Complete Earth's 1:1 conformal sphere (full-globe HOI4 colormap backing + organic Arctic ice + Antarctica + blue atmo)!
    g_app.solar_renderer.render_earth_polar_caps(
        d3d_ctx, ctx->width, ctx->height,
        world.map_width, world.map_height, 9.5f, 672.0f / 2048.0f,
        eye, look, vp, world.day_night_sun_dir, static_cast<float>(g_app.elapsed_sec));

    // 2. Render cross-planet celestial bodies (Moon, Sun, Mars, Jupiter, Saturn) rigidly locked to Earth's 3D celestial sphere!
    g_app.solar_renderer.render_planet_sky(
        d3d_ctx, ctx->width, ctx->height,
        g_app.ephemeris, BodyId::Earth,
        eye, vp, static_cast<float>(g_app.elapsed_sec), /*depth_test_existing_world=*/true,
        world.map_width, world.map_height, 9.5f, 672.0f / 2048.0f, look);
    static bool s_logged_live_sky = false;
    if (!s_logged_live_sky) {
        s_logged_live_sky = true;
        g_app.log(HOI4ML_LOG_INFO, "Rendered live GPU-locked Earth SKY_BACKDROP (HOI4 colormap backing, organic Arctic ice, Antarctica, blue atmo & visible planets)");
    }
    static bool s_logged_high_orbit_cap = false;
    if (!s_logged_high_orbit_cap && eye.y > 1050.0f) {
        s_logged_high_orbit_cap = true;
        Vec2 sc{}; float sd = 0.0f;
        const bool ok = project_point_lh(vp, p_ahead, static_cast<float>(ctx->width), static_cast<float>(ctx->height), sc, sd);
        char buf[160]{};
        std::snprintf(buf, sizeof(buf),
                      "High-orbit GPU-live polar cap & blue atmo rendered (cam_y=%.1f, probe_ok=%d, probe_z=%.4f, e_min=%.3f)",
                      eye.y, ok ? 1 : 0, sd, std::min(e_raw, e_tr));
        g_app.log(HOI4ML_LOG_INFO, buf);
    }
#else
    (void)ctx;
#endif
}

// -----------------------------------------------------------------------------
// DX11 Pass 2: WORLD_OVERRIDE (Unified Stellaris Solar System + In-Place Zoom-In Playable 3D Moon!)
// -----------------------------------------------------------------------------
void on_world_override_pass(const hoi4ml_dx11_pass_ctx_t* ctx, void* /*ud*/) {
#if defined(_WIN32)
    if (!ctx || !ctx->d3d11_context || !ctx->backbuffer_rtv || !ctx->depth_dsv) return;
    std::lock_guard<std::mutex> lk(g_app.mtx);
    g_app.last_vp_w = ctx->width;
    g_app.last_vp_h = ctx->height;

    const auto world = fetch_world_info();
    g_app.tick_simulation(ctx->delta_time, world);
    if (!world.in_game || world.is_title_menu) return;
    if (g_app.view_mode == ViewMode::EarthSurface) return;

    g_app.ensure_dx11_ready(ctx);
    if (!g_app.dx11_inited) return;

    auto* d3d_ctx = static_cast<ID3D11DeviceContext*>(ctx->d3d11_context);
    auto* rtv     = static_cast<ID3D11RenderTargetView*>(ctx->backbuffer_rtv);
    auto* dsv     = static_cast<ID3D11DepthStencilView*>(ctx->depth_dsv);

    const float moon_blend = (g_app.view_mode == ViewMode::SolarSystem && g_app.selected_body == BodyId::Moon)
                                 ? g_app.moon_detail_blend
                                 : 0.0f;
    const bool render_hq_moon = (moon_blend > 0.004f);
    // Always render the living Solar System; once zooming toward the Moon, seamlessly crossfade from the bare
    // orbital Moon into our full HOI4 3D interactive Moon right inside its live orbital position!
    g_app.solar_renderer.render_solar_system(
        d3d_ctx, rtv, dsv, ctx->width, ctx->height,
        g_app.ephemeris, g_app.solar_cam,
        g_app.hovered_body, g_app.selected_body,
        static_cast<float>(g_app.elapsed_sec),
        render_hq_moon ? BodyId::Moon : BodyId::Count);

    if (render_hq_moon) {
        const bool interactive = (moon_blend >= 0.42f);
        const uint16_t sel_p = interactive ? g_app.selected_prov : 0;
        const uint16_t hov_p = interactive ? g_app.hovered_prov : 0;
        const uint16_t sel_state = (interactive && g_app.moon_topology.province(sel_p))
                                       ? g_app.moon_topology.province(sel_p)->state_id
                                       : 0;
        const bool is_zh = (!world.language || std::strstr(world.language, "chinese") != nullptr);
        g_app.moon_renderer.render_moon_in_solar(
            d3d_ctx, ctx->width, ctx->height,
            g_app.moon_topology, g_app.solar_cam, g_app.ephemeris,
            g_app.moon_map_mode,
            hov_p, sel_p, sel_state,
            is_zh, static_cast<float>(g_app.elapsed_sec), moon_blend);
    }
#else
    (void)ctx;
#endif
}

// -----------------------------------------------------------------------------
// DX11 Pass 3a: PRE_GUI_HUD (Space/Moon labels, Planet Card, Lunar Inspector & Minimap
//               rendered BEFORE HOI4's 2D GUI -> NEVER bleed over Events, Newspapers or Menus!)
// -----------------------------------------------------------------------------
void on_pre_gui_hud_pass(const hoi4ml_dx11_pass_ctx_t* ctx, void* /*ud*/) {
    if (!ctx) return;
    std::lock_guard<std::mutex> lk(g_app.mtx);
    g_app.last_vp_w = ctx->width;
    g_app.last_vp_h = ctx->height;
    const auto world = fetch_world_info();
    if (!world.in_game || world.is_title_menu || g_app.view_mode == ViewMode::EarthSurface) return;

    g_app.pre_gui_hud_ran_this_frame = true;
    g_app.hud.render_pre_gui(*ctx, world, g_app.view_mode, g_app.is_moon_gameplay_active(),
                             g_app.ephemeris, g_app.solar_cam, g_app.solar_renderer,
                             g_app.hovered_body, g_app.selected_body,
                             g_app.moon_topology, g_app.moon_renderer,
                             g_app.moon_map_mode, g_app.hovered_prov, g_app.selected_prov,
                             g_app.mouse_x, g_app.mouse_y);
}

// -----------------------------------------------------------------------------
// DX11 Pass 3b: HUD_OVERLAY (Earth Space button + Foreground tooltips when no HOI4 popup is open)
// -----------------------------------------------------------------------------
void on_hud_overlay_pass(const hoi4ml_dx11_pass_ctx_t* ctx, void* /*ud*/) {
    if (!ctx) return;
    std::lock_guard<std::mutex> lk(g_app.mtx);
    g_app.last_vp_w = ctx->width;
    g_app.last_vp_h = ctx->height;

    const auto world = fetch_world_info();
    if (!world.in_game || world.is_title_menu) return;

    if (g_app.view_mode == ViewMode::EarthSurface) {
        g_app.tick_simulation(ctx->delta_time, world);
    }

    const bool pre_ran = g_app.pre_gui_hud_ran_this_frame;
    g_app.pre_gui_hud_ran_this_frame = false;
    g_app.hud.render_foreground_overlay(*ctx, world, g_app.view_mode, g_app.is_moon_gameplay_active(), pre_ran,
                                        g_app.ephemeris, g_app.solar_cam, g_app.solar_renderer,
                                        g_app.hovered_body, g_app.selected_body,
                                        g_app.moon_topology, g_app.moon_renderer,
                                        g_app.moon_map_mode, g_app.hovered_prov, g_app.selected_prov,
                                        g_app.mouse_x, g_app.mouse_y);
}

// -----------------------------------------------------------------------------
// Input Interceptor (Solar & Moon cameras, picking, brush painting, F10 hotkey, .gui clicks)
// -----------------------------------------------------------------------------
int on_input_event(const hoi4ml_input_event_t* ev, void* /*ud*/) {
#if defined(_WIN32)
    if (!ev) return 0;
    std::lock_guard<std::mutex> lk(g_app.mtx);
    const auto world = fetch_world_info();
    if (!world.in_game || world.is_title_menu) return 0;

    if (ev->msg == WM_KILLFOCUS) {
        g_app.key_w = g_app.key_s = g_app.key_a = g_app.key_d = false;
        g_app.orbit_dragging = false;
        g_app.lmb_down = false;
        return 0;
    }

    const int hoi4_popup_state =
        (world.struct_size >= offsetof(hoi4ml_world_info_t, hoi4_popup_open) + sizeof(int))
            ? world.hoi4_popup_open
            : 0;
    const bool hoi4_modal_pause = (hoi4_popup_state >= 2);
    const bool hoi4_popup_open  = (hoi4_popup_state != 0);

    // When HOI4's ESC Pause Menu (`ingamemenu`) or a modal save/load/settings/quit confirmation dialog is open,
    // yield 100% of ALL mouse/wheel/keyboard input cleanly to HOI4 in BOTH Earth & Space views so every
    // menu button (Continue, Save, Load, Options, Quit) works natively on first click and nothing behind moves!
    if (hoi4_modal_pause || (g_app.view_mode != ViewMode::EarthSurface && hoi4_popup_open)) {
        if (g_app.hud.is_renaming()) {
            bool ignored = false;
            g_app.hud.on_key_down(VK_ESCAPE, g_app.moon_topology, g_app.selected_prov, ignored);
        }
        g_app.hovered_body = BodyId::Count;
        g_app.hovered_prov = 0;
        g_app.orbit_dragging = false;
        g_app.lmb_down = false;
        g_app.key_w = g_app.key_s = g_app.key_a = g_app.key_d = false;
        return 0;
    }

    const bool is_observer =
        (world.struct_size >= offsetof(hoi4ml_world_info_t, is_observer) + sizeof(int)) &&
        (world.is_observer != 0);
    if (is_observer) {
        g_app.hud.cancel_editing_for_observer();
    }

    const float vp_w = static_cast<float>(std::max<uint32_t>(1u, g_app.last_vp_w));
    const float vp_h = static_cast<float>(std::max<uint32_t>(1u, g_app.last_vp_h));

    // Inline province rename keyboard handling (blocked in Observer Mode)
    if (!is_observer && g_app.hud.is_renaming()) {
        if (ev->msg == WM_CHAR) {
            bool saved = false;
            g_app.hud.on_char_input(static_cast<uint32_t>(ev->wparam), g_app.moon_topology, g_app.selected_prov, saved);
            return 1;
        }
        if (ev->msg == WM_KEYDOWN) {
            bool saved = false;
            g_app.hud.on_key_down(static_cast<uint32_t>(ev->wparam), g_app.moon_topology, g_app.selected_prov, saved);
            return 1;
        }
    }

    // F10 hotkey toggles Solar System View; Shift+F10 or Alt+F10 focuses Moon gameplay directly inside Solar System
    if ((ev->msg == WM_KEYDOWN || ev->msg == WM_SYSKEYDOWN) && ev->wparam == VK_F10) {
        const bool shift_down = ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0) || ((GetKeyState(VK_SHIFT) & 0x8000) != 0);
        const bool alt_down = (ev->msg == WM_SYSKEYDOWN) || ((GetAsyncKeyState(VK_MENU) & 0x8000) != 0);
        if (shift_down || alt_down) {
            g_app.focus_moon_gameplay();
        } else if (g_app.view_mode == ViewMode::EarthSurface) {
            g_app.enter_solar_system(BodyId::Earth);
        } else {
            g_app.fly_to_earth();
        }
        return 1;
    }

    // NEVER hijack VK_ESCAPE (except inline province rename handled above):
    // always let HOI4 open/close Pause Menu, Events, Newspapers & Country Panels reliably!
    if ((ev->msg == WM_KEYDOWN || ev->msg == WM_KEYUP) && ev->wparam == VK_ESCAPE) {
        return 0;
    }

    // Pass Pause (Space), Game Speed (+/-), and HOI4 hotkeys (F1..F9) straight through to HOI4!
    if ((ev->msg == WM_KEYDOWN || ev->msg == WM_KEYUP) && g_app.view_mode != ViewMode::EarthSurface) {
        if (ev->wparam == VK_SPACE || ev->wparam == VK_ADD || ev->wparam == VK_SUBTRACT ||
            ev->wparam == VK_OEM_PLUS || ev->wparam == VK_OEM_MINUS ||
            (ev->wparam >= VK_F1 && ev->wparam <= VK_F9)) {
            return 0;
        }
    }

    const bool moon_active = g_app.is_moon_gameplay_active();

    if ((ev->msg == WM_KEYDOWN || ev->msg == WM_KEYUP) && moon_active) {
        const bool down = (ev->msg == WM_KEYDOWN);
        if (ev->wparam == 'W' || ev->wparam == VK_UP)    { g_app.key_w = down; return 1; }
        if (ev->wparam == 'S' || ev->wparam == VK_DOWN)  { g_app.key_s = down; return 1; }
        if (ev->wparam == 'A' || ev->wparam == VK_LEFT)  { g_app.key_a = down; return 1; }
        if (ev->wparam == 'D' || ev->wparam == VK_RIGHT) { g_app.key_d = down; return 1; }
    }

    const float gui_sc = (world.gui_scale >= 0.5f && world.gui_scale <= 3.0f) ? world.gui_scale : 1.0f;
    const float native_topbar_h = 84.0f * gui_sc;

    if (ev->msg == WM_MOUSEMOVE) {
        g_app.mouse_x = ev->mouse_x;
        g_app.mouse_y = ev->mouse_y;

        if (g_app.hud.on_mouse_move(ev->mouse_x, ev->mouse_y, g_app.lmb_down, moon_active,
                                    g_app.ephemeris, g_app.solar_cam)) {
            return 1;
        }

        if (g_app.view_mode == ViewMode::EarthSurface) {
            return 0;
        }

        if (g_app.orbit_dragging) {
            const float dx = clampf(ev->mouse_x - g_app.last_drag_x, -80.0f, 80.0f);
            const float dy = clampf(ev->mouse_y - g_app.last_drag_y, -80.0f, 80.0f);
            g_app.last_drag_x = ev->mouse_x;
            g_app.last_drag_y = ev->mouse_y;
            // Smooth zoom-adaptive sensitivity & full [-81 deg .. +81 deg] pitch so South Poles are freely viewable!
            float sens = 0.0052f;
            if (moon_active) {
                const float r_moon = g_app.ephemeris.def(BodyId::Moon).visual_radius;
                sens = clampf(0.0020f + 0.00055f * (g_app.solar_cam.distance / std::max(0.1f, r_moon)), 0.0024f, 0.0048f);
            }
            g_app.solar_cam.yaw_goal   -= dx * sens / std::max(0.35f, std::cos(g_app.solar_cam.pitch_goal));
            g_app.solar_cam.pitch_goal  = clampf(g_app.solar_cam.pitch_goal + dy * sens, -1.42f, 1.42f);
            return 1;
        }

        // Preserve HOI4 native Topbar hover & tooltips!
        if (ev->mouse_y < native_topbar_h && !g_app.hud.is_point_over_hud(ev->mouse_x, ev->mouse_y, g_app.view_mode)) {
            g_app.hovered_body = BodyId::Count;
            g_app.hovered_prov = 0;
            return 0;
        }

        if (!g_app.hud.is_point_over_hud(ev->mouse_x, ev->mouse_y, g_app.view_mode)) {
            if (g_app.view_mode == ViewMode::SolarSystem) {
                if (moon_active) {
                    uint16_t pid = 0;
                    if (g_app.moon_renderer.pick_lunar_province_in_solar(
                            g_app.moon_topology, g_app.solar_cam, g_app.ephemeris, vp_w, vp_h, ev->mouse_x, ev->mouse_y, pid)) {
                        g_app.hovered_prov = pid;
                        g_app.hovered_body = BodyId::Moon;
                        if (!is_observer && g_app.lmb_down && g_app.hud.brush_mode()) {
                            const std::string tag = g_app.hud.active_paint_tag(g_app.moon_topology);
                            const uint32_t col = g_app.hud.active_paint_color(g_app.moon_topology);
                            g_app.moon_topology.claim_province(pid, tag, col);
                            g_app.selected_prov = pid;
                        }
                        return 1;
                    }
                    g_app.hovered_prov = 0;
                }
                BodyId hit = BodyId::Count;
                g_app.hovered_body = g_app.solar_renderer.pick_body_screen(
                    g_app.ephemeris, g_app.solar_cam, vp_w, vp_h, ev->mouse_x, ev->mouse_y, hit) ? hit : BodyId::Count;
            }
        } else {
            g_app.hovered_body = BodyId::Count;
            g_app.hovered_prov = 0;
        }
        return 1;
    }

    if (ev->msg == WM_LBUTTONDOWN) {
        g_app.mouse_x = ev->mouse_x;
        g_app.mouse_y = ev->mouse_y;
        g_app.lmb_down = true;

        const auto act = g_app.hud.on_mouse_down(0, ev->mouse_x, ev->mouse_y, g_app.view_mode, moon_active, is_observer,
                                                 g_app.ephemeris, g_app.solar_cam,
                                                 g_app.moon_topology, g_app.moon_map_mode, g_app.selected_prov);
        if (act.request_toggle_space) {
            if (g_app.view_mode == ViewMode::EarthSurface) g_app.enter_solar_system(BodyId::Earth);
            else g_app.fly_to_earth();
        }
        if (act.request_goto_earth) g_app.fly_to_earth();
        if (act.request_goto_solar) g_app.enter_solar_system(BodyId::Earth);
        if (act.select_solar_body != BodyId::Count) {
            g_app.selected_body = act.select_solar_body;
            if (act.select_solar_body == BodyId::Moon &&
                g_app.solar_cam.distance_goal > g_app.ephemeris.def(BodyId::Moon).visual_radius * 12.0f) {
                g_app.solar_cam.distance_goal = g_app.ephemeris.def(BodyId::Moon).visual_radius * 8.5f;
            }
        }
        if (act.request_enter_selected_body) {
            if (g_app.selected_body == BodyId::Earth) g_app.fly_to_earth();
            else if (g_app.selected_body == BodyId::Moon) g_app.focus_moon_gameplay();
        }
        if (!is_observer && act.request_reroll_names) {
            const uint64_t new_seed = g_app.moon_topology.naming_seed() * 6364136223846793005ULL + 1442695040888963407ULL;
            g_app.moon_name_gen.generate_all(g_app.moon_topology, new_seed);
            g_app.save_moon_state();
        }
        if (!is_observer && act.request_restore_placeholders) {
            LunarNameGenerator::restore_placeholder_names(g_app.moon_topology);
            g_app.save_moon_state();
        }
        if (!is_observer && act.request_save_state) {
            g_app.save_moon_state();
        }
        if (act.consumed) return 1;

        if (g_app.view_mode == ViewMode::EarthSurface) return 0;
        if (ev->mouse_y < native_topbar_h) return 0;

        // In Solar System: if zoomed into Moon gameplay, LMB picks/paints lunar provinces directly in-place!
        if (g_app.view_mode == ViewMode::SolarSystem) {
            if (moon_active) {
                uint16_t pid = 0;
                if (g_app.moon_renderer.pick_lunar_province_in_solar(
                        g_app.moon_topology, g_app.solar_cam, g_app.ephemeris, vp_w, vp_h, ev->mouse_x, ev->mouse_y, pid)) {
                    g_app.selected_prov = pid;
                    if (!is_observer && g_app.hud.brush_mode()) {
                        const std::string tag = g_app.hud.active_paint_tag(g_app.moon_topology);
                        const uint32_t col = g_app.hud.active_paint_color(g_app.moon_topology);
                        g_app.moon_topology.claim_province(pid, tag, col);
                        g_app.save_moon_state();
                    }
                    if (g_app.api && g_app.api->play_ui_sound) g_app.api->play_ui_sound("click_default");
                    return 1;
                }
            }
            BodyId hit = BodyId::Count;
            if (g_app.solar_renderer.pick_body_screen(
                    g_app.ephemeris, g_app.solar_cam, vp_w, vp_h, ev->mouse_x, ev->mouse_y, hit)) {
                const auto now = std::chrono::steady_clock::now();
                const auto dt_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - g_app.last_click_tp).count();
                if (hit == g_app.last_click_body && dt_ms < 420) {
                    if (hit == BodyId::Earth) g_app.fly_to_earth();
                    else if (hit == BodyId::Moon) g_app.focus_moon_gameplay();
                } else {
                    g_app.selected_body = hit;
                    g_app.last_click_body = hit;
                    g_app.last_click_tp = now;
                    if (g_app.api && g_app.api->play_ui_sound) g_app.api->play_ui_sound("click_default");
                }
            }
            return 1;
        }
        return 1;
    }

    if (ev->msg == WM_LBUTTONUP) {
        const bool was_brush = !is_observer && g_app.lmb_down && g_app.hud.brush_mode() && moon_active;
        g_app.lmb_down = false;
        g_app.hud.on_mouse_up(0);
        if (was_brush) g_app.save_moon_state();
        if (g_app.view_mode == ViewMode::EarthSurface || ev->mouse_y < native_topbar_h) return 0;
        return 1;
    }

    if (ev->msg == WM_RBUTTONDOWN || ev->msg == WM_MBUTTONDOWN) {
        if (g_app.view_mode == ViewMode::EarthSurface || ev->mouse_y < native_topbar_h) return 0;
        g_app.orbit_dragging = true;
        g_app.last_drag_x = ev->mouse_x;
        g_app.last_drag_y = ev->mouse_y;
        return 1;
    }

    if (ev->msg == WM_RBUTTONUP || ev->msg == WM_MBUTTONUP) {
        const bool was_drag = g_app.orbit_dragging;
        g_app.orbit_dragging = false;
        return was_drag ? 1 : ((g_app.view_mode == ViewMode::EarthSurface || ev->mouse_y < native_topbar_h) ? 0 : 1);
    }

    if (ev->msg == WM_MOUSEWHEEL) {
        if (g_app.view_mode == ViewMode::EarthSurface) {
            if (ev->wheel_delta < 0 && world.has_live_camera && g_app.earth_space_reentry_cooldown <= 0.0f) {
                const float max_h = (world.camera_max_height >= 1800.0f) ? world.camera_max_height : 3000.0f;
                const float trigger_h = max_h * 0.94f;
                if (world.cam_pos[1] >= trigger_h) {
                    if (g_app.earth_zoom_space_armed) {
                        g_app.enter_solar_system(BodyId::Earth);
                        return 1;
                    }
                    if (++g_app.earth_ceiling_wheel_out_ticks >= 2) {
                        g_app.earth_ceiling_wheel_out_ticks = 0;
                        g_app.enter_solar_system(BodyId::Earth);
                        return 1;
                    }
                } else {
                    g_app.earth_ceiling_wheel_out_ticks = 0;
                }
            } else if (ev->wheel_delta > 0) {
                g_app.earth_ceiling_wheel_out_ticks = 0;
            }
            return 0;
        }
        if (g_app.hud.on_mouse_wheel(ev->wheel_delta, ev->mouse_x, ev->mouse_y, moon_active, is_observer, g_app.moon_topology)) {
            return 1;
        }
        const float steps = static_cast<float>(ev->wheel_delta) / 120.0f;
        if (g_app.view_mode == ViewMode::SolarSystem) {
            const float r_sel = (g_app.selected_body != BodyId::Count)
                                    ? g_app.ephemeris.def(g_app.selected_body).visual_radius
                                    : 1.85f;
            const float min_dist = (g_app.selected_body == BodyId::Moon)
                                       ? (r_sel * 1.48f)
                                       : ((g_app.selected_body == BodyId::Earth)
                                              ? (r_sel * 2.40f)
                                              : std::max(1.15f, r_sel * 2.15f));
            const float factor = std::pow(0.84f, steps);
            g_app.solar_cam.distance_goal = clampf(g_app.solar_cam.distance_goal * factor, min_dist, 340.0f);
            // Zooming very close to Earth smoothly flies into Earth's 3D HOI4 globe;
            // zooming close to Moon seamlessly plays lunar provinces right inside Solar System!
            if (steps > 0.0f && g_app.selected_body == BodyId::Earth && g_app.solar_cam.distance_goal <= r_sel * 2.65f) {
                g_app.fly_to_earth();
            }
            return 1;
        }
        return 1;
    }

    return 0;
#else
    (void)ev;
    return 0;
#endif
}

// -----------------------------------------------------------------------------
// Bidirectional HOI4 Script Bridge (`pp_*`) for Future Lunar Landing UI & Mods
// -----------------------------------------------------------------------------
std::string country_id_to_tag(int64_t cid) {
    const auto& roster = g_app.moon_topology.country_roster();
    if (cid > 0 && static_cast<size_t>(cid - 1) < roster.size()) {
        return roster[static_cast<size_t>(cid - 1)].tag;
    }
    return (cid > 0) ? ("TAG" + std::to_string(cid)) : "";
}

int on_pp_script_var(const hoi4ml_script_ctx_t* ctx, void* /*ud*/) {
    if (!ctx || !ctx->var_name) return 0;
    const std::string name(ctx->var_name, ctx->var_name_len);
    std::lock_guard<std::mutex> lk(g_app.mtx);

    if (name == "pp_ping") {
        if (ctx->set_var) {
            ctx->set_var(ctx, "pp_pong", HOI4ML_FIXED_FROM_INT(1));
            ctx->set_var(ctx, "pp_version", HOI4ML_FIXED_FROM_INT(100));
            ctx->set_var(ctx, "pp_moon_provinces", HOI4ML_FIXED_FROM_INT(static_cast<int64_t>(g_app.moon_topology.provinces().size())));
            ctx->set_var(ctx, "pp_moon_states", HOI4ML_FIXED_FROM_INT(static_cast<int64_t>(g_app.moon_topology.states().size())));
        }
        return 1;
    }
    if (name == "pp_get_view_mode") {
        int vm = 0;
        if (g_app.is_moon_gameplay_active()) vm = 2;
        else if (g_app.view_mode != ViewMode::EarthSurface) vm = 1;
        if (ctx->set_var) ctx->set_var(ctx, "pp_view_mode", HOI4ML_FIXED_FROM_INT(vm));
        return 1;
    }
    if (name == "pp_set_view_mode") {
        const int64_t target = HOI4ML_FIXED_TO_INT(ctx->fixed_value);
        if (target == 0) g_app.fly_to_earth();
        else if (target == 1) g_app.enter_solar_system(BodyId::Earth);
        else if (target == 2) g_app.focus_moon_gameplay();
        return 1;
    }
    if (name == "pp_moon_claim_province") {
        int found = 0;
        const uint16_t pid = static_cast<uint16_t>(HOI4ML_FIXED_TO_INT(ctx->fixed_value));
        const int64_t cid = ctx->get_var ? HOI4ML_FIXED_TO_INT(ctx->get_var(ctx, "pp_country_id", &found)) : 1;
        const bool ok = g_app.moon_topology.claim_province(pid, country_id_to_tag(found ? cid : 1));
        if (ok) g_app.save_moon_state();
        if (ctx->set_var) ctx->set_var(ctx, "pp_result", HOI4ML_FIXED_FROM_INT(ok ? 1 : 0));
        return 1;
    }
    if (name == "pp_moon_claim_state") {
        int found = 0;
        const uint16_t sid = static_cast<uint16_t>(HOI4ML_FIXED_TO_INT(ctx->fixed_value));
        const int64_t cid = ctx->get_var ? HOI4ML_FIXED_TO_INT(ctx->get_var(ctx, "pp_country_id", &found)) : 1;
        const int changed = g_app.moon_topology.claim_state(sid, country_id_to_tag(found ? cid : 1));
        if (changed > 0) g_app.save_moon_state();
        if (ctx->set_var) ctx->set_var(ctx, "pp_result", HOI4ML_FIXED_FROM_INT(changed));
        return 1;
    }
    if (name == "pp_moon_reroll_names") {
        const uint64_t seed = static_cast<uint64_t>(std::max<int64_t>(1, HOI4ML_FIXED_TO_INT(ctx->fixed_value)));
        g_app.moon_name_gen.generate_all(g_app.moon_topology, seed);
        g_app.save_moon_state();
        if (ctx->set_var) ctx->set_var(ctx, "pp_result", HOI4ML_FIXED_FROM_INT(1));
        return 1;
    }
    if (name == "pp_moon_query_stats") {
        const int64_t cid = HOI4ML_FIXED_TO_INT(ctx->fixed_value);
        const auto stats = g_app.moon_topology.compute_country_stats(country_id_to_tag(cid));
        if (ctx->set_var) {
            ctx->set_var(ctx, "pp_out_provinces", HOI4ML_FIXED_FROM_INT(stats.provinces));
            ctx->set_var(ctx, "pp_out_states",    HOI4ML_FIXED_FROM_INT(stats.states_controlled));
            ctx->set_var(ctx, "pp_out_he3",       HOI4ML_FIXED_FROM_INT(stats.resources.helium3));
            ctx->set_var(ctx, "pp_out_ti",        HOI4ML_FIXED_FROM_INT(stats.resources.titanium));
            ctx->set_var(ctx, "pp_out_ice",       HOI4ML_FIXED_FROM_INT(stats.resources.water_ice));
            ctx->set_var(ctx, "pp_out_ree",       HOI4ML_FIXED_FROM_INT(stats.resources.rare_earths));
            ctx->set_var(ctx, "pp_out_solar",     HOI4ML_FIXED_FROM_INT(stats.resources.solar_flux));
        }
        return 1;
    }
    return 0;
}

void on_save_event(int event_type,
                   const char* save_path_utf8,
                   const char* loaded_payload_utf8,
                   size_t loaded_payload_len,
                   void (*write_fn)(void* writer_ctx, const char* payload_utf8, size_t payload_len),
                   void* writer_ctx,
                   void* /*ud*/) {
    std::lock_guard<std::mutex> lk(g_app.mtx);
    if (event_type == 0) {
        // Fresh new campaign (or mod switch): ALWAYS start from a 100% clean uncolonized Moon & 1936 epoch!
        g_app.moon_topology.reset_to_default();
        g_app.ephemeris.set_time(0.0);
        g_app.selected_prov = 0;
        g_app.hovered_prov = 0;
        g_app.hovered_body = BodyId::Count;
        g_app.has_day_phase = false;
        g_app.moon_detail_blend = 0.0f;
        if (g_app.view_mode != ViewMode::EarthSurface) {
            g_app.view_mode = ViewMode::EarthSurface;
            g_app.sync_host_globe_and_minimap(true);
        }
#if defined(_WIN32)
        // Explicit QA-only seed hook (never set during normal player sessions)
        char qa_seed[1024]{};
        const DWORD qn = GetEnvironmentVariableA("PL_QA_SEED_MOON_JSON", qa_seed, sizeof(qa_seed));
        if (qn > 0 && qn < sizeof(qa_seed)) {
            if (g_app.moon_topology.load_json(std::string(qa_seed, qn))) {
                g_app.log(HOI4ML_LOG_INFO, "Loaded QA-only lunar test seed from PL_QA_SEED_MOON_JSON");
            }
        }
#endif
        g_app.log(HOI4ML_LOG_INFO, "New campaign detected -> reset Moon sovereignty & ephemeris to clean defaults");
    } else if (event_type == 1) {
        // Loaded a specific .hoi4 save file -> restore embedded lunar/space state or clean default if none embedded
        g_app.selected_prov = 0;
        g_app.hovered_prov = 0;
        g_app.hovered_body = BodyId::Count;
        g_app.has_day_phase = false;
        if (loaded_payload_utf8 && loaded_payload_len > 0) {
            double eph_t = 0.0;
            if (g_app.moon_topology.deserialize_json(std::string(loaded_payload_utf8, loaded_payload_len), &eph_t)) {
                g_app.ephemeris.set_time(eph_t);
                g_app.log(HOI4ML_LOG_INFO, std::string("Restored Moon & ephemeris state from HOI4 save: ") +
                                           (save_path_utf8 ? save_path_utf8 : "<save>"));
                return;
            }
        }
        g_app.moon_topology.reset_to_default();
        g_app.ephemeris.set_time(0.0);
        g_app.log(HOI4ML_LOG_INFO, std::string("HOI4 save had no embedded Moon state -> reset cleanly: ") +
                                   (save_path_utf8 ? save_path_utf8 : "<save>"));
    } else if (event_type == 2) {
        // Saving a .hoi4 save file -> embed our complete Moon & ephemeris JSON directly into the .hoi4 save!
        if (!write_fn) return;
        const std::string payload = g_app.moon_topology.serialize_json(g_app.ephemeris.time());
        if (!payload.empty()) {
            write_fn(writer_ctx, payload.c_str(), payload.size());
            g_app.log(HOI4ML_LOG_INFO, std::string("Serialized Moon & ephemeris state (") +
                                       std::to_string(payload.size()) + " bytes) into HOI4 save: " +
                                       (save_path_utf8 ? save_path_utf8 : "<save>"));
        }
    }
}

} // namespace

extern "C" {

HOI4ML_PLUGIN_EXPORT const hoi4ml_plugin_meta_t* hoi4ml_plugin_describe(void) {
    return &kMeta;
}

HOI4ML_PLUGIN_EXPORT int hoi4ml_plugin_init(const hoi4ml_host_api_t* host) {
    if (!host || host->abi_version != HOI4ML_ABI_VERSION) return 0;
    std::lock_guard<std::mutex> lk(g_app.mtx);
    g_app.api = host;
    g_app.hud.set_host_api(host);

    if (host->struct_size >= offsetof(hoi4ml_host_api_t, plugin_root_dir) + sizeof(host->plugin_root_dir) &&
        host->plugin_root_dir) {
        g_app.plugin_root = host->plugin_root_dir;
    }

    if (host->get_plugin_data_dir) {
        char buf[1024]{};
        const size_t n = host->get_plugin_data_dir(kMeta.id, buf, sizeof(buf));
        if (n > 0) {
            g_app.data_dir.assign(buf, n);
        }
    }

    // 1. Load live active game + enabled mods' country TAG roster (zero hardcoded country presets!)
    const bool has_v032_vfs =
        (host->struct_size >= offsetof(hoi4ml_host_api_t, enumerate_vfs_dir) + sizeof(host->enumerate_vfs_dir)) &&
        (host->enumerate_countries != nullptr) &&
        (host->resolve_vfs_file != nullptr) &&
        (host->enumerate_vfs_dir != nullptr);

    if (has_v032_vfs) {
        const size_t total_c = host->enumerate_countries(nullptr, 0);
        if (total_c > 0u) {
            std::vector<hoi4ml_country_info_t> raw(total_c);
            const size_t got = host->enumerate_countries(raw.data(), raw.size());
            std::vector<LunarCountryDef> roster;
            roster.reserve(got);
            std::string sample_tags;
            for (size_t i = 0; i < got; ++i) {
                if (!raw[i].tag[0]) continue;
                LunarCountryDef d{};
                d.tag = raw[i].tag;
                d.name_utf8 = raw[i].name_utf8[0] ? raw[i].name_utf8 : raw[i].tag;
                d.name_en = d.name_utf8;
                d.color_abgr = raw[i].color_abgr;
                d.has_history = (raw[i].has_history != 0);
                if (i < 8u) {
                    if (!sample_tags.empty()) sample_tags += ", ";
                    sample_tags += d.tag + "(" + d.name_utf8 + ")";
                }
                roster.push_back(std::move(d));
            }
            if (!roster.empty()) {
                g_app.moon_topology.set_country_roster(std::move(roster));
                g_app.log(HOI4ML_LOG_INFO,
                          "Loaded " + std::to_string(g_app.moon_topology.country_roster().size()) +
                          " live HOI4/Mod country TAGs for Moon: [" + sample_tags + ", ...]");
            }
        }
    }

    // 2. Load data-driven HOI4-format Lunar Map (`planets/moon/map/provinces.bmp` + `definition.csv` + `history/states/*.txt`)
    //    Priority: Active HOI4 Mods > Base Game > Project Planet built-in `planets/moon/`.
    {
        auto fs_to_utf8 = [](const std::filesystem::path& p) -> std::string {
            const auto u = p.u8string();
            return std::string(reinterpret_cast<const char*>(u.data()), u.size());
        };
        auto resolve_vfs = [&](const char* rel) -> std::string {
            if (has_v032_vfs) {
                char pbuf[2048]{};
                const size_t n = host->resolve_vfs_file(rel, pbuf, sizeof(pbuf));
                if (n > 0u) return std::string(pbuf, n);
            }
            if (!g_app.plugin_root.empty()) {
                const std::filesystem::path fb = std::filesystem::u8path(g_app.plugin_root) / std::filesystem::u8path(rel);
                std::error_code ec;
                if (std::filesystem::is_regular_file(fb, ec) && !ec) {
                    return fs_to_utf8(fb);
                }
            }
            return {};
        };

        const std::string prov_bmp = resolve_vfs("planets/moon/map/provinces.bmp");
        const std::string def_csv  = resolve_vfs("planets/moon/map/definition.csv");
        const std::string hm_bmp   = resolve_vfs("planets/moon/map/heightmap.bmp");

        std::vector<std::string> state_files;
        auto collect_vfs_dir = [&](const char* rel_dir) {
            if (has_v032_vfs) {
                auto cb = [](const char* abs_p, const char* /*rel_n*/, void* ud) {
                    if (abs_p && abs_p[0] && ud) {
                        static_cast<std::vector<std::string>*>(ud)->emplace_back(abs_p);
                    }
                };
                host->enumerate_vfs_dir(rel_dir, ".txt", cb, &state_files);
            } else if (!g_app.plugin_root.empty()) {
                const std::filesystem::path dir = std::filesystem::u8path(g_app.plugin_root) / std::filesystem::u8path(rel_dir);
                std::error_code ec;
                if (std::filesystem::is_directory(dir, ec) && !ec) {
                    for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
                        if (e.is_regular_file(ec) && e.path().extension() == ".txt") {
                            state_files.push_back(fs_to_utf8(e.path()));
                        }
                    }
                    std::sort(state_files.begin(), state_files.end());
                }
            }
        };
        collect_vfs_dir("planets/moon/history/states");
        if (state_files.empty()) {
            collect_vfs_dir("planets/moon/map/states");
        }

        if (!prov_bmp.empty() && !def_csv.empty()) {
            LunarTopology::LocResolverFn loc_fn = [host](const std::string& key) -> std::string {
                if (!host || !host->resolve_loc_key || key.empty()) return {};
                char lbuf[512]{};
                const size_t ln = host->resolve_loc_key(key.c_str(), lbuf, sizeof(lbuf));
                return (ln > 0u) ? std::string(lbuf, ln) : std::string();
            };
            std::string map_err;
            if (g_app.moon_topology.load_from_hoi4_map_files(prov_bmp, def_csv, state_files, hm_bmp, loc_fn, &map_err)) {
                g_app.log(HOI4ML_LOG_INFO,
                          "Loaded HOI4-format Lunar Map from " + prov_bmp + " (" +
                          std::to_string(g_app.moon_topology.map_width()) + "x" +
                          std::to_string(g_app.moon_topology.map_height()) + ", " +
                          std::to_string(g_app.moon_topology.provinces().size()) + " provinces, " +
                          std::to_string(g_app.moon_topology.states().size()) + " states, " +
                          std::to_string(state_files.size()) + " state files" +
                          (hm_bmp.empty() ? "" : ", custom heightmap.bmp") + ")");
                if (!g_app.moon_topology.provinces().empty()) {
                    g_app.selected_prov = g_app.moon_topology.provinces().front().id;
                }
            } else {
                g_app.log(HOI4ML_LOG_WARN,
                          "Failed loading HOI4-format Lunar Map (" + map_err + "); falling back to procedural topology.");
            }
        }
    }

    // Load RimWorld-style lunar naming rulepacks JSON if present
    if (!g_app.plugin_root.empty()) {
        const std::string rp = g_app.plugin_root + "/assets/naming/lunar_rulepacks.json";
        if (g_app.moon_name_gen.load_rulepacks_json(rp)) {
            g_app.log(HOI4ML_LOG_INFO, "Loaded RimWorld-style lunar naming rulepacks from " + rp);
        }
    }

    // Always start with clean campaign state (per-save .hoi4 persistence restores state on save load, never globally!)
    g_app.moon_topology.reset_to_default();
    g_app.ephemeris.set_time(0.0);

    // Verify PL v0.3 World3D / MapHUD extensions are present (backward-safe via struct_size)
    const bool has_v03 = (host->struct_size >= offsetof(hoi4ml_host_api_t, get_hud_canvas) + sizeof(host->get_hud_canvas)) &&
                         (host->register_dx11_pass != nullptr) &&
                         (host->set_earth_globe_config != nullptr);
    const bool has_v031_save =
        (host->struct_size >= offsetof(hoi4ml_host_api_t, unregister_save_handler) + sizeof(host->unregister_save_handler)) &&
        (host->register_save_handler != nullptr);

    if (host->register_script_prefix) {
        host->register_script_prefix("pp_", &on_pp_script_var, nullptr);
    }

    if (has_v03) {
        host->register_dx11_pass("pp.sky_backdrop",   HOI4ML_DX11_STAGE_SKY_BACKDROP,   100, &on_sky_backdrop_pass,   nullptr);
        host->register_dx11_pass("pp.world_override", HOI4ML_DX11_STAGE_WORLD_OVERRIDE, 150, &on_world_override_pass, nullptr);
        host->register_dx11_pass("pp.pre_gui_hud",    HOI4ML_DX11_STAGE_PRE_GUI_HUD,    180, &on_pre_gui_hud_pass,    nullptr);
        host->register_dx11_pass("pp.hud_overlay",    HOI4ML_DX11_STAGE_HUD_OVERLAY,    200, &on_hud_overlay_pass,    nullptr);
        if (host->register_input_interceptor) {
            host->register_input_interceptor("pp.input", 60, &on_input_event, nullptr);
        }
        if (has_v031_save) {
            host->register_save_handler("pp.save", &on_save_event, nullptr);
        }
        g_app.sync_host_globe_and_minimap(true);
        g_app.log(HOI4ML_LOG_INFO, "Project Planet v0.1.0 initialized with PL v0.3.1 3D Conformal Globe, Per-Save .hoi4 Persistence, Real-Time Solar System & Playable 3D Moon.");
    } else {
        g_app.log(HOI4ML_LOG_WARN, "Pluguin Loader v0.3 World3D API unavailable; Project Planet running in script-bridge-only fallback.");
    }

    return 1;
}

HOI4ML_PLUGIN_EXPORT void hoi4ml_plugin_shutdown(void) {
    std::lock_guard<std::mutex> lk(g_app.mtx);

    if (g_app.api) {
        if (g_app.api->unregister_script_prefix) g_app.api->unregister_script_prefix("pp_");
        if (g_app.api->struct_size >= offsetof(hoi4ml_host_api_t, get_hud_canvas) + sizeof(g_app.api->get_hud_canvas)) {
            if (g_app.api->unregister_dx11_pass) {
                g_app.api->unregister_dx11_pass("pp.sky_backdrop");
                g_app.api->unregister_dx11_pass("pp.world_override");
                g_app.api->unregister_dx11_pass("pp.pre_gui_hud");
                g_app.api->unregister_dx11_pass("pp.hud_overlay");
            }
            if (g_app.api->unregister_input_interceptor) {
                g_app.api->unregister_input_interceptor("pp.input");
            }
            if (g_app.api->struct_size >= offsetof(hoi4ml_host_api_t, unregister_save_handler) + sizeof(g_app.api->unregister_save_handler) &&
                g_app.api->unregister_save_handler) {
                g_app.api->unregister_save_handler("pp.save");
            }
            if (g_app.api->set_earth_globe_config) {
                hoi4ml_globe_config_t off{};
                off.struct_size = sizeof(off);
                off.enabled = 0;
                g_app.api->set_earth_globe_config(&off);
            }
            if (g_app.api->set_vanilla_minimap_visible) {
                g_app.api->set_vanilla_minimap_visible(1);
            }
        }
    }

#if defined(_WIN32)
    g_app.moon_renderer.shutdown_dx11();
    g_app.solar_renderer.shutdown_dx11();
#endif
    g_app.dx11_inited = false;
    g_app.api = nullptr;
}

} // extern "C"
