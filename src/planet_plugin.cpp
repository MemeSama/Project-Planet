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

    void log(hoi4ml_log_level_t lvl, const std::string& msg) const {
        if (api && api->log) api->log(lvl, kMeta.id, msg.c_str());
    }

    void save_moon_state() {
        if (!save_path.empty()) {
            moon_topology.save_json(save_path);
        }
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
        view_mode = ViewMode::TransitionToSpace;
        transition_t = 0.0f;
        selected_body = focus_body;
        const Vec3 bp = ephemeris.state(focus_body).position;
        solar_cam.target = bp;
        solar_cam.target_goal = bp;
        solar_cam.distance = (focus_body == BodyId::Moon) ? 6.0f : 11.0f;
        solar_cam.distance_goal = 64.0f;
        solar_cam.pitch_goal = 0.56f;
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

    void fly_to_moon() {
        if (view_mode == ViewMode::MoonSurface) return;
        view_mode = ViewMode::TransitionToMoon;
        transition_t = 0.0f;
        selected_body = BodyId::Moon;
        trans_start_target = solar_cam.target;
        trans_start_dist = solar_cam.distance;
        solar_cam.target_goal = ephemeris.state(BodyId::Moon).position;
        solar_cam.distance_goal = 3.2f;
        sync_host_globe_and_minimap(true);
        log(HOI4ML_LOG_INFO, "View transition -> MoonSurface");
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
        elapsed_sec += dt;

        // Synchronize Solar System ephemeris strictly with HOI4's live game clock (`DayNight_Hour_SunDir.x`)!
        // When the player presses Space to PAUSE HOI4, DayNight_Hour_SunDir.x freezes -> all planets & moons
        // stop orbiting and spinning immediately! When unpaused, they advance smoothly at HOI4's speed (1x-5x).
        if (world.in_game && !world.is_title_menu && world.has_live_camera) {
            const float cur_phase = world.day_night_sun_dir[0];
            if (std::isfinite(cur_phase)) {
                if (has_day_phase) {
                    float dp = cur_phase - last_day_phase;
                    if (dp < -0.5f) dp += 1.0f; // wrapped past midnight
                    if (dp > 1e-6f && dp < 0.35f) {
                        ephemeris.advance(static_cast<double>(dp) * 10.0);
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

        // Earth high-altitude orbital zoom trigger into Stellaris Solar System view:
        // Uses dynamic ceiling relative to live CAMERA_MAX_HEIGHT (~3600) + strict hysteresis
        // so normal Earth zooming never misfires and returning to Earth NEVER bounces back to Space!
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
                solar_cam.target_goal = ephemeris.state(selected_body).position;
            }
            solar_cam.tick(dt);
        } else if (view_mode == ViewMode::TransitionToEarth) {
            transition_t = std::min(1.0f, transition_t + dt * 1.85f);
            const float ease = smoothstep(0.0f, 1.0f, transition_t);
            const Vec3 ep = ephemeris.state(BodyId::Earth).position;
            solar_cam.target = lerp3(trans_start_target, ep, ease);
            solar_cam.distance = lerpf(trans_start_dist, 4.2f, ease);
            if (transition_t >= 1.0f) {
                view_mode = ViewMode::EarthSurface;
                earth_space_reentry_cooldown = 1.8f;
                earth_zoom_space_armed = false; // Require zooming in below 84% OR deliberate double wheel-out!
                earth_ceiling_wheel_out_ticks = 0;
                sync_host_globe_and_minimap(true);
            }
        } else if (view_mode == ViewMode::TransitionToMoon) {
            transition_t = std::min(1.0f, transition_t + dt * 1.85f);
            const float ease = smoothstep(0.0f, 1.0f, transition_t);
            const Vec3 mp = ephemeris.state(BodyId::Moon).position;
            solar_cam.target = lerp3(trans_start_target, mp, ease);
            solar_cam.distance = lerpf(trans_start_dist, 2.2f, ease);
            if (transition_t >= 1.0f) {
                view_mode = ViewMode::MoonSurface;
                moon_camera.distance = 32.0f;
                moon_camera.distance_goal = 22.0f;
                moon_zoom_space_armed = false;
                sync_host_globe_and_minimap(true);
            }
        } else if (view_mode == ViewMode::MoonSurface) {
            const float rx = (key_d ? 1.0f : 0.0f) - (key_a ? 1.0f : 0.0f);
            const float ry = (key_w ? 1.0f : 0.0f) - (key_s ? 1.0f : 0.0f);
            if (rx != 0.0f || ry != 0.0f) {
                moon_camera.pan_continuous(rx, ry, dt);
            }
            moon_camera.tick(dt);
            if (moon_camera.distance < LunarCamera::kSpaceTrigger - 3.5f) {
                moon_zoom_space_armed = true;
            }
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
    if (!world.in_game || world.is_title_menu || g_app.view_mode != ViewMode::EarthSurface) return;
    g_app.ensure_dx11_ready(ctx);
    if (!g_app.dx11_inited || !world.has_live_camera) return;

    const Vec3 eye{world.cam_pos[0], world.cam_pos[1], world.cam_pos[2]};
    const Vec3 look = normalize(Vec3{world.cam_look_dir[0], world.cam_look_dir[1], world.cam_look_dir[2]});
    const Vec3 p_ahead = eye + look * 200.0f;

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
    if (std::min(e_raw, e_tr) > 1.5f) return; // Guard against invalid non-scene camera matrix
    const Mat4 vp = (e_raw <= e_tr) ? vp_raw : vp_tr;

    g_app.solar_renderer.render_planet_sky(
        static_cast<ID3D11DeviceContext*>(ctx->d3d11_context),
        ctx->width, ctx->height,
        g_app.ephemeris, BodyId::Earth,
        eye, vp, static_cast<float>(g_app.elapsed_sec), /*depth_test_existing_world=*/true);
    static bool s_logged_live_sky = false;
    if (!s_logged_live_sky) {
        s_logged_live_sky = true;
        g_app.log(HOI4ML_LOG_INFO, "Rendered live Earth SKY_BACKDROP (stars, nebula, Moon & planets behind curved 3D Earth horizon)");
    }
#else
    (void)ctx;
#endif
}

// -----------------------------------------------------------------------------
// DX11 Pass 2: WORLD_OVERRIDE (Solar System View & Playable 3D Moon World!)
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

    if (g_app.view_mode == ViewMode::MoonSurface) {
        const uint16_t sel_state = g_app.moon_topology.province(g_app.selected_prov)
                                       ? g_app.moon_topology.province(g_app.selected_prov)->state_id
                                       : 0;
        g_app.moon_renderer.render_moon_world(
            d3d_ctx, rtv, dsv, ctx->width, ctx->height,
            g_app.moon_topology, g_app.moon_camera,
            g_app.ephemeris, &g_app.solar_renderer,
            g_app.moon_map_mode,
            g_app.hovered_prov, g_app.selected_prov, sel_state,
            static_cast<float>(g_app.elapsed_sec));
    } else {
        g_app.solar_renderer.render_solar_system(
            d3d_ctx, rtv, dsv, ctx->width, ctx->height,
            g_app.ephemeris, g_app.solar_cam,
            g_app.hovered_body, g_app.selected_body,
            static_cast<float>(g_app.elapsed_sec));
    }
#else
    (void)ctx;
#endif
}

// -----------------------------------------------------------------------------
// DX11 Pass 3: HUD_OVERLAY (Declarative .gui/.gfx Space button, Banner, Card, Inspector & Lunar Minimap)
// -----------------------------------------------------------------------------
void on_hud_overlay_pass(const hoi4ml_dx11_pass_ctx_t* ctx, void* /*ud*/) {
    if (!ctx) return;
    std::lock_guard<std::mutex> lk(g_app.mtx);
    g_app.last_vp_w = ctx->width;
    g_app.last_vp_h = ctx->height;

    const auto world = fetch_world_info();
    if (!world.in_game || world.is_title_menu) return;

    // Ensure EarthSurface still advances ephemeris & zoom trigger even when WORLD_OVERRIDE returns early
    if (g_app.view_mode == ViewMode::EarthSurface) {
        g_app.tick_simulation(ctx->delta_time, world);
    }

    g_app.hud.render(*ctx, world, g_app.view_mode,
                     g_app.ephemeris, g_app.solar_cam, g_app.solar_renderer,
                     g_app.hovered_body, g_app.selected_body,
                     g_app.moon_topology, g_app.moon_camera, g_app.moon_renderer,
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

    const float vp_w = static_cast<float>(std::max<uint32_t>(1u, g_app.last_vp_w));
    const float vp_h = static_cast<float>(std::max<uint32_t>(1u, g_app.last_vp_h));

    // Inline province rename keyboard handling
    if (g_app.hud.is_renaming()) {
        if (ev->msg == WM_CHAR) {
            bool saved = false;
            g_app.hud.on_char_input(static_cast<uint32_t>(ev->wparam), g_app.moon_topology, g_app.selected_prov, saved);
            return 1;
        }
        if (ev->msg == WM_KEYDOWN) {
            bool saved = false;
            g_app.hud.on_key_down(static_cast<uint32_t>(ev->wparam), g_app.moon_topology, g_app.selected_prov, saved);
            if (saved) g_app.save_moon_state();
            return 1;
        }
    }

    // F10 hotkey toggles Solar System View from anywhere in-game
    if (ev->msg == WM_KEYDOWN && ev->wparam == VK_F10) {
        if (g_app.view_mode == ViewMode::EarthSurface) {
            g_app.enter_solar_system(BodyId::Earth);
        } else if (g_app.view_mode == ViewMode::MoonSurface) {
            g_app.enter_solar_system(BodyId::Moon);
        } else {
            g_app.fly_to_earth();
        }
        return 1;
    }

    // Escape in Solar/Moon view cancels brush or steps back up
    if (ev->msg == WM_KEYDOWN && ev->wparam == VK_ESCAPE && g_app.view_mode != ViewMode::EarthSurface) {
        if (g_app.view_mode == ViewMode::MoonSurface) {
            g_app.enter_solar_system(BodyId::Moon);
        } else {
            g_app.fly_to_earth();
        }
        return 1;
    }

    // Pass Pause (Space) & Game Speed (+/-) & F1..F9 straight through to HOI4 in all views!
    if ((ev->msg == WM_KEYDOWN || ev->msg == WM_KEYUP) && g_app.view_mode != ViewMode::EarthSurface) {
        if (ev->wparam == VK_SPACE || ev->wparam == VK_ADD || ev->wparam == VK_SUBTRACT ||
            ev->wparam == VK_OEM_PLUS || ev->wparam == VK_OEM_MINUS ||
            (ev->wparam >= VK_F1 && ev->wparam <= VK_F9)) {
            return 0;
        }
    }

    // Track continuous WASD / Arrow keys for buttery-smooth Moon camera panning
    if (ev->msg == WM_KILLFOCUS) {
        g_app.key_w = g_app.key_s = g_app.key_a = g_app.key_d = false;
        g_app.orbit_dragging = false;
        g_app.lmb_down = false;
        return 0;
    }
    if ((ev->msg == WM_KEYDOWN || ev->msg == WM_KEYUP) && g_app.view_mode == ViewMode::MoonSurface) {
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

        if (g_app.hud.on_mouse_move(ev->mouse_x, ev->mouse_y, g_app.lmb_down, g_app.view_mode, g_app.moon_camera)) {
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
            if (g_app.view_mode == ViewMode::MoonSurface) {
                g_app.moon_camera.pan_by_screen_delta(dx, dy, vp_h);
            } else {
                g_app.solar_cam.yaw_goal   -= dx * 0.0052f;
                g_app.solar_cam.pitch_goal = clampf(g_app.solar_cam.pitch_goal + dy * 0.0052f, 0.14f, 1.42f);
            }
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
                BodyId hit = BodyId::Count;
                g_app.hovered_body = g_app.solar_renderer.pick_body_screen(
                    g_app.ephemeris, g_app.solar_cam, vp_w, vp_h, ev->mouse_x, ev->mouse_y, hit) ? hit : BodyId::Count;
            } else if (g_app.view_mode == ViewMode::MoonSurface) {
                uint16_t pid = 0;
                if (g_app.moon_renderer.pick_lunar_province(
                        g_app.moon_topology, g_app.moon_camera, vp_w, vp_h, ev->mouse_x, ev->mouse_y, pid)) {
                    g_app.hovered_prov = pid;
                    if (g_app.lmb_down && g_app.hud.brush_mode()) {
                        const auto& preset = g_app.hud.active_country_preset();
                        g_app.moon_topology.claim_province(pid, preset.tag, preset.color_abgr);
                        g_app.selected_prov = pid;
                    }
                } else {
                    g_app.hovered_prov = 0;
                }
            }
        } else {
            g_app.hovered_body = BodyId::Count;
            g_app.hovered_prov = 0;
        }
        return 1; // Consume mouse moves in Space/Moon views so Earth doesn't scroll/hover underneath
    }

    if (ev->msg == WM_LBUTTONDOWN) {
        g_app.mouse_x = ev->mouse_x;
        g_app.mouse_y = ev->mouse_y;
        g_app.lmb_down = true;

        const auto act = g_app.hud.on_mouse_down(0, ev->mouse_x, ev->mouse_y, g_app.view_mode,
                                                 g_app.moon_topology, g_app.moon_camera,
                                                 g_app.moon_map_mode, g_app.selected_prov);
        if (act.request_toggle_space) {
            if (g_app.view_mode == ViewMode::EarthSurface) g_app.enter_solar_system(BodyId::Earth);
            else if (g_app.view_mode == ViewMode::MoonSurface) g_app.enter_solar_system(BodyId::Moon);
            else g_app.fly_to_earth();
        }
        if (act.request_goto_earth) g_app.fly_to_earth();
        if (act.request_goto_solar) g_app.enter_solar_system(g_app.view_mode == ViewMode::MoonSurface ? BodyId::Moon : BodyId::Earth);
        if (act.request_goto_moon)  g_app.fly_to_moon();
        if (act.select_solar_body != BodyId::Count) {
            g_app.selected_body = act.select_solar_body;
        }
        if (act.request_enter_selected_body) {
            if (g_app.selected_body == BodyId::Earth) g_app.fly_to_earth();
            else if (g_app.selected_body == BodyId::Moon) g_app.fly_to_moon();
        }
        if (act.request_reroll_names) {
            const uint64_t new_seed = g_app.moon_topology.naming_seed() * 6364136223846793005ULL + 1442695040888963407ULL;
            g_app.moon_name_gen.generate_all(g_app.moon_topology, new_seed);
            g_app.save_moon_state();
        }
        if (act.request_restore_placeholders) {
            LunarNameGenerator::restore_placeholder_names(g_app.moon_topology);
            g_app.save_moon_state();
        }
        if (act.request_save_state) {
            g_app.save_moon_state();
        }
        if (act.consumed) return 1;

        // In Earth view, pass clicks through to HOI4 (our Space button already handled above!)
        if (g_app.view_mode == ViewMode::EarthSurface) return 0;

        // Preserve HOI4 native Topbar clicks (date/speed, pause, country tabs, alerts)!
        if (ev->mouse_y < native_topbar_h) return 0;

        // Solar System picking (single-click selects & focuses, double-click enters playable surface!)
        if (g_app.view_mode == ViewMode::SolarSystem) {
            BodyId hit = BodyId::Count;
            if (g_app.solar_renderer.pick_body_screen(
                    g_app.ephemeris, g_app.solar_cam, vp_w, vp_h, ev->mouse_x, ev->mouse_y, hit)) {
                const auto now = std::chrono::steady_clock::now();
                const auto dt_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - g_app.last_click_tp).count();
                if (hit == g_app.last_click_body && dt_ms < 420) {
                    if (hit == BodyId::Earth) g_app.fly_to_earth();
                    else if (hit == BodyId::Moon) g_app.fly_to_moon();
                } else {
                    g_app.selected_body = hit;
                    g_app.last_click_body = hit;
                    g_app.last_click_tp = now;
                    if (g_app.api && g_app.api->play_ui_sound) g_app.api->play_ui_sound("click_default");
                }
            }
            return 1;
        }

        // Moon Surface 3D spherical province picking (and instant paint if Brush Mode is ON!)
        if (g_app.view_mode == ViewMode::MoonSurface) {
            uint16_t pid = 0;
            if (g_app.moon_renderer.pick_lunar_province(
                    g_app.moon_topology, g_app.moon_camera, vp_w, vp_h, ev->mouse_x, ev->mouse_y, pid)) {
                g_app.selected_prov = pid;
                if (g_app.hud.brush_mode()) {
                    const auto& preset = g_app.hud.active_country_preset();
                    g_app.moon_topology.claim_province(pid, preset.tag, preset.color_abgr);
                    g_app.save_moon_state();
                }
                if (g_app.api && g_app.api->play_ui_sound) g_app.api->play_ui_sound("click_default");
            }
            return 1;
        }
        return 1;
    }

    if (ev->msg == WM_LBUTTONUP) {
        const bool was_brush = g_app.lmb_down && g_app.hud.brush_mode() && g_app.view_mode == ViewMode::MoonSurface;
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
            // Only enter Solar System when scrolling OUT at the very top of Earth's orbital ceiling!
            if (ev->wheel_delta < 0 && world.has_live_camera && g_app.earth_space_reentry_cooldown <= 0.0f) {
                const float max_h = (world.camera_max_height >= 1800.0f) ? world.camera_max_height : 3000.0f;
                const float trigger_h = max_h * 0.94f;
                if (world.cam_pos[1] >= trigger_h) {
                    if (g_app.earth_zoom_space_armed) {
                        g_app.enter_solar_system(BodyId::Earth);
                        return 1;
                    }
                    // Even if player returned from Space at max height without zooming in,
                    // 2 deliberate wheel-out clicks after cooldown lets them go back to Space cleanly.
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
        const float steps = static_cast<float>(ev->wheel_delta) / 120.0f;
        if (g_app.view_mode == ViewMode::SolarSystem) {
            const float factor = std::pow(0.84f, steps);
            g_app.solar_cam.distance_goal = clampf(g_app.solar_cam.distance_goal * factor, 8.0f, 340.0f);
            // Zooming very close to a playable selected planet in Solar System view enters its surface!
            if (steps > 0.0f && g_app.solar_cam.distance_goal <= 9.2f) {
                if (g_app.selected_body == BodyId::Earth) g_app.fly_to_earth();
                else if (g_app.selected_body == BodyId::Moon) g_app.fly_to_moon();
            }
            return 1;
        }
        if (g_app.view_mode == ViewMode::MoonSurface) {
            if (ev->wheel_delta < 0 && g_app.moon_zoom_space_armed &&
                g_app.moon_camera.distance >= LunarCamera::kSpaceTrigger - 0.5f) {
                g_app.enter_solar_system(BodyId::Moon);
                return 1;
            }
            const float factor = std::pow(0.87f, steps);
            g_app.moon_camera.distance_goal = clampf(
                g_app.moon_camera.distance_goal * factor,
                LunarCamera::kMinDistance,
                LunarCamera::kMaxDistance);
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
    const auto& presets = lunar_country_presets();
    if (cid > 0 && static_cast<size_t>(cid - 1) < presets.size()) {
        return presets[static_cast<size_t>(cid - 1)].tag;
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
            ctx->set_var(ctx, "pp_moon_provinces", HOI4ML_FIXED_FROM_INT(LunarTopology::kProvinceCount));
            ctx->set_var(ctx, "pp_moon_states", HOI4ML_FIXED_FROM_INT(LunarTopology::kStateCount));
        }
        return 1;
    }
    if (name == "pp_get_view_mode") {
        int vm = 0;
        if (g_app.view_mode == ViewMode::MoonSurface || g_app.view_mode == ViewMode::TransitionToMoon) vm = 2;
        else if (g_app.view_mode != ViewMode::EarthSurface) vm = 1;
        if (ctx->set_var) ctx->set_var(ctx, "pp_view_mode", HOI4ML_FIXED_FROM_INT(vm));
        return 1;
    }
    if (name == "pp_set_view_mode") {
        const int64_t target = HOI4ML_FIXED_TO_INT(ctx->fixed_value);
        if (target == 0) g_app.fly_to_earth();
        else if (target == 1) g_app.enter_solar_system(BodyId::Earth);
        else if (target == 2) g_app.fly_to_moon();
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
            g_app.save_path = g_app.data_dir + "/moon_state.json";
        }
    }

    // Load RimWorld-style lunar naming rulepacks JSON if present
    if (!g_app.plugin_root.empty()) {
        const std::string rp = g_app.plugin_root + "/assets/naming/lunar_rulepacks.json";
        if (g_app.moon_name_gen.load_rulepacks_json(rp)) {
            g_app.log(HOI4ML_LOG_INFO, "Loaded RimWorld-style lunar naming rulepacks from " + rp);
        }
    }

    // Restore persisted Moon ownership & custom/generated names if save exists
    if (!g_app.save_path.empty()) {
        if (g_app.moon_topology.load_json(g_app.save_path)) {
            g_app.log(HOI4ML_LOG_INFO, "Restored persisted Lunar sovereignty state from " + g_app.save_path);
        }
    }

    // Verify PL v0.3 World3D / MapHUD extensions are present (backward-safe via struct_size)
    const bool has_v03 = (host->struct_size >= sizeof(hoi4ml_host_api_t)) &&
                         (host->register_dx11_pass != nullptr) &&
                         (host->set_earth_globe_config != nullptr);

    if (host->register_script_prefix) {
        host->register_script_prefix("pp_", &on_pp_script_var, nullptr);
    }

    if (has_v03) {
        host->register_dx11_pass("pp.sky_backdrop",   HOI4ML_DX11_STAGE_SKY_BACKDROP,   100, &on_sky_backdrop_pass,   nullptr);
        host->register_dx11_pass("pp.world_override", HOI4ML_DX11_STAGE_WORLD_OVERRIDE, 150, &on_world_override_pass, nullptr);
        host->register_dx11_pass("pp.hud_overlay",    HOI4ML_DX11_STAGE_HUD_OVERLAY,    200, &on_hud_overlay_pass,    nullptr);
        if (host->register_input_interceptor) {
            host->register_input_interceptor("pp.input", 60, &on_input_event, nullptr);
        }
        g_app.sync_host_globe_and_minimap(true);
        g_app.log(HOI4ML_LOG_INFO, "Project Planet v0.1.0 initialized with PL v0.3 3D Globe, Solar System, Cross-Planet Sky & 3D Moon.");
    } else {
        g_app.log(HOI4ML_LOG_WARN, "Pluguin Loader v0.3 World3D API unavailable; Project Planet running in script-bridge-only fallback.");
    }

    return 1;
}

HOI4ML_PLUGIN_EXPORT void hoi4ml_plugin_shutdown(void) {
    std::lock_guard<std::mutex> lk(g_app.mtx);
    g_app.save_moon_state();

    if (g_app.api) {
        if (g_app.api->unregister_script_prefix) g_app.api->unregister_script_prefix("pp_");
        if (g_app.api->struct_size >= sizeof(hoi4ml_host_api_t)) {
            if (g_app.api->unregister_dx11_pass) {
                g_app.api->unregister_dx11_pass("pp.sky_backdrop");
                g_app.api->unregister_dx11_pass("pp.world_override");
                g_app.api->unregister_dx11_pass("pp.hud_overlay");
            }
            if (g_app.api->unregister_input_interceptor) {
                g_app.api->unregister_input_interceptor("pp.input");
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
