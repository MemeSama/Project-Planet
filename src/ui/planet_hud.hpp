#pragma once

#include <hoi4ml/api.h>

#include "math3d.hpp"
#include "moon/lunar_name_gen.hpp"
#include "moon/lunar_renderer.hpp"
#include "moon/lunar_topology.hpp"
#include "solar/ephemeris.hpp"
#include "solar/solar_renderer.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace pp {

enum class ViewMode : int {
    EarthSurface      = 0,
    TransitionToSpace = 1,
    SolarSystem       = 2,
    TransitionToEarth = 3,
    TransitionToMoon  = 4,
    MoonSurface       = 5
};

struct HudActionResult {
    bool consumed = false;
    bool request_toggle_space = false;
    bool request_goto_earth = false;
    bool request_goto_solar = false;
    bool request_goto_moon = false;
    bool request_enter_selected_body = false;
    bool request_reroll_names = false;
    bool request_restore_placeholders = false;
    bool request_save_state = false;
    BodyId select_solar_body = BodyId::Count;
};

// Declarative .gui/.gfx-driven HUD for Project Planet (uses PL v0.3 resolve_gui_widget + hoi4ml_hud_canvas_t).
class PlanetHud {
public:
    static constexpr const char* kGuiPath = "interface/pp_planet_ui.gui";

    PlanetHud() = default;

    void set_host_api(const hoi4ml_host_api_t* api) { api_ = api; }

    // Pre-GUI 2D HUD pass (rendered BEFORE HOI4's native Topbar, Event Popups, Newspapers & Country Panels!).
    void render_pre_gui(const hoi4ml_dx11_pass_ctx_t& ctx,
                        const hoi4ml_world_info_t& world,
                        ViewMode view_mode,
                        bool moon_gameplay_active,
                        const SolarEphemeris& eph,
                        const SolarCamera& solar_cam,
                        const SolarRenderer& solar_ren,
                        BodyId hovered_body,
                        BodyId selected_body,
                        const LunarTopology& moon_topo,
                        const LunarRenderer& moon_ren,
                        LunarMapMode moon_map_mode,
                        uint16_t hovered_prov,
                        uint16_t selected_prov,
                        float mouse_x,
                        float mouse_y);

    // Foreground HUD Overlay pass (at Present: Earth-view Space button + Space/Moon hover tooltips when no HOI4 popup is open!).
    void render_foreground_overlay(const hoi4ml_dx11_pass_ctx_t& ctx,
                                   const hoi4ml_world_info_t& world,
                                   ViewMode view_mode,
                                   bool moon_gameplay_active,
                                   bool pre_gui_already_rendered,
                                   const SolarEphemeris& eph,
                                   const SolarCamera& solar_cam,
                                   const SolarRenderer& solar_ren,
                                   BodyId hovered_body,
                                   BodyId selected_body,
                                   const LunarTopology& moon_topo,
                                   const LunarRenderer& moon_ren,
                                   LunarMapMode moon_map_mode,
                                   uint16_t hovered_prov,
                                   uint16_t selected_prov,
                                   float mouse_x,
                                   float mouse_y);

    // Input hit-testing against last frame's .gui-resolved widget rects.
    HudActionResult on_mouse_down(int button, // 0=LMB, 1=RMB
                                  float mx,
                                  float my,
                                  ViewMode view_mode,
                                  bool moon_gameplay_active,
                                  bool is_observer,
                                  const SolarEphemeris& eph,
                                  SolarCamera& solar_cam,
                                  LunarTopology& moon_topo,
                                  LunarMapMode& moon_map_mode,
                                  uint16_t selected_prov);

    bool on_mouse_move(float mx,
                       float my,
                       bool lmb_down,
                       bool moon_gameplay_active,
                       const SolarEphemeris& eph,
                       SolarCamera& solar_cam);

    void on_mouse_up(int button);
    bool on_mouse_wheel(int wheel_delta,
                        float mx,
                        float my,
                        bool moon_gameplay_active,
                        bool is_observer,
                        const LunarTopology& moon_topo);
    void cancel_editing_for_observer() { brush_mode_ = false; renaming_active_ = false; }

    // Inline keyboard rename handler (returns true if consumed)
    bool on_char_input(uint32_t utf32_codepoint, LunarTopology& moon_topo, uint16_t selected_prov, bool& out_saved);
    bool on_key_down(uint32_t vk, LunarTopology& moon_topo, uint16_t selected_prov, bool& out_saved);

    bool is_point_over_hud(float mx, float my, ViewMode view_mode) const;
    bool is_dragging_minimap() const { return dragging_minimap_; }
    bool is_renaming() const { return renaming_active_; }
    bool brush_mode() const { return brush_mode_; }
    size_t palette_page() const { return palette_page_; }

    std::string active_paint_tag(const LunarTopology& topo) const;
    uint32_t    active_paint_color(const LunarTopology& topo) const;

private:
    struct Rect {
        float x = 0, y = 0, w = 0, h = 0;
        bool valid = false;
        bool contains(float px, float py) const {
            return valid && px >= x && px <= x + w && py >= y && py <= y + h;
        }
    };

    struct ClickButton {
        std::string id;
        Rect        rect;
        std::string tooltip_key;
    };

    std::string loc(const char* key, const char* fallback = "") const;
    bool resolve_widget(const char* win,
                        const char* widget,
                        float vp_w,
                        float vp_h,
                        float gui_scale,
                        hoi4ml_gui_widget_info_t& out) const;
    void play_sound(const char* name) const;
    void draw_button(const hoi4ml_hud_canvas_t* cv,
                     const char* win,
                     const char* btn_name,
                     const char* icon_name,
                     const char* label_override,
                     const char* sprite_override,
                     int frame_1based,
                     float vp_w,
                     float vp_h,
                     float gui_scale,
                     float mx,
                     float my,
                     std::string& out_hover_tt,
                     bool disabled = false,
                     const char* disabled_tooltip_override = nullptr);
    void teleport_moon_from_minimap(float mx, float my, const SolarEphemeris& eph, SolarCamera& solar_cam) const;

    const hoi4ml_host_api_t* api_ = nullptr;
    bool is_zh_ = true;

    static constexpr size_t kCountriesPerPage = 11;

    // Interactive state
    std::string active_paint_tag_;
    bool   active_paint_initialized_ = false;
    size_t palette_page_ = 0;
    bool   brush_mode_ = false;
    bool   dragging_minimap_ = false;
    bool   renaming_active_ = false;
    std::string rename_buffer_;
    std::string pending_hover_tooltip_;

    // Cached rects from latest render frame (always exact .gui layout!)
    std::vector<ClickButton> buttons_;
    std::vector<Rect>        panel_rects_;
    std::vector<std::pair<std::string, Rect>> palette_swatches_;
    std::vector<std::pair<BodyId, Rect>> solar_label_hits_;
    Rect palette_area_rect_{};
    Rect palette_prev_rect_{};
    Rect palette_next_rect_{};
    Rect minimap_canvas_rect_{};
    Rect space_toggle_rect_{};
};

} // namespace pp
