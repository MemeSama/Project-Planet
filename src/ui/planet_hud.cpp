#include "ui/planet_hud.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace pp {

namespace {

std::string replace_token(std::string s, const std::string& from, const std::string& to) {
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

void append_utf8(std::string& out, uint32_t cp) {
    if (cp < 0x80u) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800u) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000u) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

void pop_utf8_char(std::string& s) {
    while (!s.empty()) {
        const unsigned char c = static_cast<unsigned char>(s.back());
        s.pop_back();
        if ((c & 0xC0u) != 0x80u) break;
    }
}

void draw_shadow_text(const hoi4ml_hud_canvas_t* cv,
                      float x, float y, float px, uint32_t col,
                      const char* txt, float max_w = 0.0f, int align = 0) {
    if (!cv || !txt || !txt[0]) return;
    cv->draw_text(x + 1.0f, y + 1.0f, px, abgr(6, 8, 12, 225), txt, max_w, align);
    cv->draw_text(x, y, px, col, txt, max_w, align);
}

void draw_outlined_map_text(const hoi4ml_hud_canvas_t* cv,
                            float x, float y, float px, uint32_t col,
                            const char* txt) {
    if (!cv || !txt || !txt[0]) return;
    const float d = clampf(px * 0.055f, 1.4f, 3.6f);
    const float dd = d * 0.72f;
    const uint32_t outline = abgr(6, 8, 12, 232);
    cv->draw_text(x - d,  y,      px, outline, txt, 0.0f, 0);
    cv->draw_text(x + d,  y,      px, outline, txt, 0.0f, 0);
    cv->draw_text(x,      y - d,  px, outline, txt, 0.0f, 0);
    cv->draw_text(x,      y + d,  px, outline, txt, 0.0f, 0);
    cv->draw_text(x - dd, y - dd, px, outline, txt, 0.0f, 0);
    cv->draw_text(x + dd, y - dd, px, outline, txt, 0.0f, 0);
    cv->draw_text(x - dd, y + dd, px, outline, txt, 0.0f, 0);
    cv->draw_text(x + dd, y + dd, px, outline, txt, 0.0f, 0);
    cv->draw_text(x,      y,      px, col,     txt, 0.0f, 0);
}

void draw_vanilla_panel_bg(const hoi4ml_hud_canvas_t* cv,
                           const char* preferred_sprite,
                           float x, float y, float w, float h, float sc) {
    const char* spr = (preferred_sprite && preferred_sprite[0]) ? preferred_sprite : "GFX_tiled_window_1b_border";
    if (!cv->draw_gfx_sprite(spr, x, y, w, h, sc, 1, abgr(255, 255, 255, 245)) &&
        !cv->draw_gfx_sprite("GFX_tiled_window_1b_border", x, y, w, h, sc, 1, abgr(255, 255, 255, 245)) &&
        !cv->draw_gfx_sprite("GFX_pp_panel_bg", x, y, w, h, sc, 1, abgr(255, 255, 255, 242))) {
        cv->draw_rect_filled(x, y, w, h, abgr(24, 29, 36, 238), 3.0f);
        cv->draw_rect_outline(x, y, w, h, abgr(178, 150, 96, 255), 3.0f, 1.5f);
    }
}

} // namespace

std::string PlanetHud::loc(const char* key, const char* fallback) const {
    if (!key || !key[0]) return fallback ? fallback : "";
    if (api_ && api_->resolve_loc_key) {
        char buf[1024]{};
        const size_t n = api_->resolve_loc_key(key, buf, sizeof(buf));
        if (n > 0) return std::string(buf, n);
    }
    return (fallback && fallback[0]) ? std::string(fallback) : std::string(key);
}

bool PlanetHud::resolve_widget(const char* win,
                               const char* widget,
                               float vp_w,
                               float vp_h,
                               float gui_scale,
                               hoi4ml_gui_widget_info_t& out) const {
    if (!api_ || !api_->resolve_gui_widget) return false;
    out = {};
    out.struct_size = sizeof(out);
    return api_->resolve_gui_widget(kGuiPath, win, widget, vp_w, vp_h, gui_scale, &out) != 0 && out.exists != 0;
}

void PlanetHud::play_sound(const char* name) const {
    if (api_ && api_->play_ui_sound && name && name[0]) {
        api_->play_ui_sound(name);
    }
}

void PlanetHud::draw_button(const hoi4ml_hud_canvas_t* cv,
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
                            std::string& out_hover_tt) {
    hoi4ml_gui_widget_info_t wi{};
    if (!resolve_widget(win, btn_name, vp_w, vp_h, gui_scale, wi)) return;

    const Rect r{wi.rect.x, wi.rect.y, wi.rect.w, wi.rect.h, true};
    const bool hov = r.contains(mx, my);
    buttons_.push_back({btn_name, r, wi.tooltip_key});
    if (hov && wi.tooltip_key[0]) {
        out_hover_tt = loc(wi.tooltip_key);
    }

    const char* spr = (sprite_override && sprite_override[0]) ? sprite_override : wi.sprite;
    const uint32_t tint = hov ? abgr(255, 255, 255, 255) : abgr(232, 236, 240, 248);
    const bool drew = (spr && spr[0] && cv->draw_gfx_sprite(spr, r.x, r.y, r.w, r.h, gui_scale, frame_1based, tint)) ||
                      cv->draw_gfx_sprite("GFX_button_148x34", r.x, r.y, r.w, r.h, gui_scale, 1, tint);
    if (!drew) {
        cv->draw_rect_filled(r.x, r.y, r.w, r.h, hov ? abgr(64, 80, 96, 240) : abgr(38, 46, 56, 235), 2.0f);
        cv->draw_rect_outline(r.x, r.y, r.w, r.h, hov ? abgr(236, 206, 134, 255) : abgr(178, 148, 92, 255), 2.0f, 1.5f);
    }

    if (icon_name && icon_name[0]) {
        hoi4ml_gui_widget_info_t ii{};
        if (resolve_widget(win, icon_name, vp_w, vp_h, gui_scale, ii) && ii.sprite[0]) {
            cv->draw_gfx_sprite(ii.sprite, ii.rect.x, ii.rect.y, ii.rect.w, ii.rect.h, gui_scale, 1, abgr(255, 255, 255, 255));
        }
    }

    std::string txt;
    if (label_override && label_override[0]) {
        txt = label_override;
    } else if (wi.text[0]) {
        txt = loc(wi.text);
    }
    if (!txt.empty()) {
        const float px = std::max(16.0f * gui_scale, wi.font_px * 1.16f);
        const float pad_l = (icon_name && icon_name[0]) ? 16.0f * gui_scale : 0.0f;
        const float ty = r.y + std::max(0.0f, (r.h - px) * 0.5f) - 1.0f;
        draw_shadow_text(cv, r.x + pad_l, ty, px,
                         hov ? abgr(255, 246, 208, 255) : abgr(238, 242, 246, 255),
                         txt.c_str(), r.w - pad_l, 1);
    }
}

void PlanetHud::render_pre_gui(const hoi4ml_dx11_pass_ctx_t& ctx,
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
                               float mouse_y) {
    if (view_mode == ViewMode::EarthSurface) return;
    if (!api_ || !api_->get_hud_canvas) return;
    const hoi4ml_hud_canvas_t* cv = api_->get_hud_canvas();
    if (!cv) return;

    buttons_.clear();
    panel_rects_.clear();
    palette_swatches_.clear();
    solar_label_hits_.clear();
    minimap_canvas_rect_ = {};
    space_toggle_rect_ = {};
    pending_hover_tooltip_.clear();

    is_zh_ = (!world.language || std::strstr(world.language, "chinese") != nullptr);
    const float vp_w = static_cast<float>(ctx.width);
    const float vp_h = static_cast<float>(ctx.height);
    const float sc   = (ctx.gui_scale >= 0.5f && ctx.gui_scale <= 3.0f) ? ctx.gui_scale : 1.0f;
    const bool popup_open = (world.struct_size >= offsetof(hoi4ml_world_info_t, hoi4_popup_open) + sizeof(int)) &&
                            (world.hoi4_popup_open != 0);
    const float mx = popup_open ? -10000.0f : mouse_x;
    const float my = popup_open ? -10000.0f : mouse_y;
    const float res_boost = clampf(vp_h / 1080.0f, 1.0f, 1.42f);
    auto scaled_px = [&](float raw_px, float min_logical) -> float {
        return std::max(min_logical * sc, raw_px * 1.24f);
    };

    std::string hover_tooltip;

    // -------------------------------------------------------------------------
    // 1. Compact 2-Tab Navigation Bar BELOW HOI4 Native Topbar (Earth | Solar)
    // -------------------------------------------------------------------------
    {
        hoi4ml_gui_widget_info_t win{};
        if (resolve_widget("pp_space_topbar_banner", nullptr, vp_w, vp_h, sc, win)) {
            const Rect wr{win.rect.x, win.rect.y, win.rect.w, win.rect.h, true};
            panel_rects_.push_back(wr);
            draw_vanilla_panel_bg(cv, "GFX_tiled_window_thin_border", wr.x, wr.y, wr.w, wr.h, sc);

            draw_button(cv, "pp_space_topbar_banner", "btn_goto_earth", nullptr,
                        nullptr,
                        (view_mode == ViewMode::TransitionToEarth) ? "GFX_button_148x34_light" : "GFX_button_148x34",
                        1, vp_w, vp_h, sc, mx, my, hover_tooltip);
            draw_button(cv, "pp_space_topbar_banner", "btn_goto_solar", nullptr,
                        nullptr,
                        (view_mode == ViewMode::SolarSystem) ? "GFX_button_148x34_light" : "GFX_button_148x34",
                        1, vp_w, vp_h, sc, mx, my, hover_tooltip);
        }
    }

    // -------------------------------------------------------------------------
    // 2. Solar System Planet & Moon Labels (drawn BEFORE HOI4 2D GUI -> NEVER bleed over Events/Newspapers!)
    // -------------------------------------------------------------------------
    {
        const auto markers = solar_ren.project_body_markers(eph, solar_cam, vp_w, vp_h);
        const Vec3 cam_eye = solar_cam.eye_position();
        for (const auto& m : markers) {
            if (!m.visible) continue;
            // Hide Moon's own planet tag while playing zoomed-in on Moon's surface
            if (moon_gameplay_active && m.id == BodyId::Moon) continue;
            if (m.screen.x < 48.0f * sc || m.screen.x > vp_w - 48.0f * sc) continue;
            const auto& def = eph.def(m.id);
            const bool is_sel = (m.id == selected_body);
            const bool is_hov = (!popup_open && m.id == hovered_body);
            if (def.is_minor_moon) {
                const float dist_cam = length(eph.state(m.id).position - cam_eye);
                const bool parent_active = (def.parent == selected_body || def.parent == hovered_body);
                if (!is_sel && !is_hov && !parent_active && dist_cam > 96.0f) continue;
            }
            const std::string name = loc(def.name_loc_key, def.key);
            const float label_sc = std::max(sc, res_boost);
            const float base_px = def.is_minor_moon ? 17.5f : 21.5f;
            const float px = (is_sel || is_hov) ? (base_px + 2.5f) * label_sc : base_px * label_sc;
            float tw = 96.0f * label_sc, th = 24.0f * label_sc;
            cv->measure_text(px, name.c_str(), &tw, &th);
            const float bw = tw + (def.is_minor_moon ? 16.0f : 22.0f) * label_sc;
            const float bh = th + (def.is_minor_moon ? 6.0f : 8.0f) * label_sc;
            const float bx = clampf(m.screen.x - bw * 0.5f, 8.0f * sc, vp_w - bw - 8.0f * sc);
            const float extra_y = (m.id == BodyId::Sun) ? (m.screen_radius_px * 0.34f + 16.0f * label_sc)
                                : (def.has_rings ? (m.screen_radius_px * 0.52f + 16.0f * label_sc)
                                                 : (def.is_minor_moon ? (8.0f * label_sc)
                                                                      : (m.screen_radius_px * 0.14f + 16.0f * label_sc)));
            float by = m.screen.y + std::max((def.is_minor_moon ? 14.0f : 20.0f) * label_sc, m.screen_radius_px + extra_y);
            // Keep label pills cleanly clear of nearer/larger planets' 3D globes + atmosphere rims!
            for (const auto& om : markers) {
                if (!om.visible || om.id == m.id || eph.def(om.id).is_minor_moon) continue;
                const float r_avoid = om.screen_radius_px * 1.14f + 12.0f * label_sc;
                const float near_x = clampf(om.screen.x, bx, bx + bw);
                const float near_y = clampf(om.screen.y, by, by + bh);
                const float dx_d = near_x - om.screen.x;
                const float dy_d = near_y - om.screen.y;
                if (dx_d * dx_d + dy_d * dy_d < r_avoid * r_avoid) {
                    const float above_y = om.screen.y - r_avoid - bh - 6.0f * label_sc;
                    if (m.screen.y <= om.screen.y && above_y >= 92.0f * sc) {
                        by = above_y;
                    } else {
                        by = om.screen.y + r_avoid + 6.0f * label_sc;
                    }
                }
            }
            for (int iter = 0; iter < 4; ++iter) {
                bool bumped = false;
                for (const auto& prev : solar_label_hits_) {
                    const float pad = 5.0f * sc;
                    const bool ov_x = (bx < prev.second.x + prev.second.w + pad) && (bx + bw + pad > prev.second.x);
                    const bool ov_y = (by < prev.second.y + prev.second.h + pad) && (by + bh + pad > prev.second.y);
                    if (ov_x && ov_y) {
                        by = prev.second.y + prev.second.h + pad;
                        bumped = true;
                    }
                }
                if (!bumped) break;
            }
            if (by < 90.0f * sc || by + bh > vp_h - 12.0f * sc) continue;

            const uint32_t bg = is_sel ? abgr(48, 66, 88, 224)
                                       : (def.is_minor_moon ? abgr(14, 18, 26, 178) : abgr(18, 22, 30, 198));
            const uint32_t bd = is_sel ? abgr(236, 206, 128, 255)
                                       : (m.playable ? abgr(126, 198, 236, 225)
                                                     : (def.is_minor_moon ? abgr(104, 134, 162, 175) : abgr(116, 124, 136, 185)));
            cv->draw_rect_filled(bx, by, bw, bh, bg, 3.0f);
            cv->draw_rect_outline(bx, by, bw, bh, bd, 3.0f, is_sel ? 2.0f : 1.2f);
            const uint32_t tc = m.playable ? abgr(246, 250, 255, 255)
                                           : (def.is_minor_moon ? abgr(204, 220, 238, 235) : abgr(196, 204, 214, 240));
            draw_shadow_text(cv, bx, by + (def.is_minor_moon ? 2.5f : 3.5f) * sc, px, tc, name.c_str(), bw, 1);
            solar_label_hits_.push_back({m.id, Rect{bx, by, bw, bh, true}});
        }

        // Selected Planet Card (shown in Solar System overview; yields smoothly to Lunar Inspector when zoomed into Moon!)
        if (!moon_gameplay_active && selected_body != BodyId::Count) {
            hoi4ml_gui_widget_info_t card{};
            if (resolve_widget("pp_solar_planet_card", nullptr, vp_w, vp_h, sc, card)) {
                const Rect cr{card.rect.x, card.rect.y, card.rect.w, card.rect.h, true};
                panel_rects_.push_back(cr);
                draw_vanilla_panel_bg(cv, "GFX_tiled_window_1b_border", cr.x, cr.y, cr.w, cr.h, sc);

                hoi4ml_gui_widget_info_t wi{};
                const auto& def = eph.def(selected_body);
                if (resolve_widget("pp_solar_planet_card", "planet_name_label", vp_w, vp_h, sc, wi)) {
                    draw_shadow_text(cv, wi.rect.x, wi.rect.y, scaled_px(wi.font_px, 24.0f), abgr(244, 224, 168, 255),
                                     loc(def.name_loc_key, def.key).c_str(), wi.rect.w, 1);
                }
                if (resolve_widget("pp_solar_planet_card", "planet_status_label", vp_w, vp_h, sc, wi)) {
                    const std::string st = def.playable
                        ? (selected_body == BodyId::Moon
                               ? (is_zh_ ? "可直接在太阳系拉近游玩" : "Zoom In to Play Lunar Theater")
                               : (is_zh_ ? "可进入 3D 球面战区" : "Playable 3D Surface Available"))
                        : (is_zh_ ? "占位天体（后续版本开放地表）" : "Placeholder Body (Surface Locked)");
                    draw_shadow_text(cv, wi.rect.x, wi.rect.y, scaled_px(wi.font_px, 19.0f),
                                     def.playable ? abgr(126, 228, 148, 255) : abgr(168, 176, 188, 235),
                                     st.c_str(), wi.rect.w, 0);
                }
                if (resolve_widget("pp_solar_planet_card", "planet_stats_label", vp_w, vp_h, sc, wi)) {
                    char stats[160]{};
                    if (is_zh_) {
                        std::snprintf(stats, sizeof(stats), "半径：%.0f km   表面重力：%.2f g",
                                      def.real_radius_km, def.gravity_g);
                    } else {
                        std::snprintf(stats, sizeof(stats), "Radius: %.0f km   Gravity: %.2f g",
                                      def.real_radius_km, def.gravity_g);
                    }
                    draw_shadow_text(cv, wi.rect.x, wi.rect.y, scaled_px(wi.font_px, 17.5f), abgr(214, 222, 234, 248),
                                     stats, wi.rect.w, 0);
                }
                if (resolve_widget("pp_solar_planet_card", "planet_desc_label", vp_w, vp_h, sc, wi)) {
                    draw_shadow_text(cv, wi.rect.x, wi.rect.y, scaled_px(wi.font_px, 17.0f), abgr(202, 210, 222, 240),
                                     loc(def.desc_loc_key).c_str(), wi.rect.w, 0);
                }
                const std::string btn_lbl = !def.playable
                    ? loc("PP_BTN_PLACEHOLDER_LOCKED")
                    : (selected_body == BodyId::Moon ? loc("PP_BTN_FOCUS_MOON", "拉近聚焦月球战区")
                                                     : loc("PP_BTN_ENTER_SURFACE"));
                draw_button(cv, "pp_solar_planet_card", "btn_enter_planet", nullptr,
                            btn_lbl.c_str(),
                            def.playable ? "GFX_button_261x34" : "GFX_button_123x34_gray",
                            1, vp_w, vp_h, sc, mx, my, hover_tooltip);
            }
        }
    }

    // -------------------------------------------------------------------------
    // 3. In-Place Solar-System Playable Moon HUD (activates seamlessly on zoom-in!)
    //    Country names are rendered 3D draped directly onto the Moon surface;
    //    here we show zoom-gated strategic state labels + Inspector + Live Lunar Minimap!
    // -------------------------------------------------------------------------
    if (moon_gameplay_active) {
        const float r_moon = eph.def(BodyId::Moon).visual_radius;
        const float dist_ratio = solar_cam.distance / std::max(0.05f, r_moon);
        if (dist_ratio <= 3.1f) {
            const auto labels = moon_ren.project_state_labels_in_solar(moon_topo, solar_cam, eph, vp_w, vp_h, is_zh_);
            const float map_sc = std::max(sc, res_boost);
            const float spx = clampf(21.5f * map_sc * (3.0f / std::max(1.5f, dist_ratio)), 18.0f * map_sc, 30.0f * map_sc);
            for (const auto& lbl : labels) {
                if (!lbl.visible || lbl.text.empty() || lbl.is_country_name) continue;
                // Skip 2D regional subtitle on already-claimed states so 3D surface-draped country names shine cleanly!
                if (!lbl.owner_tag.empty()) continue;
                float tw = 96.0f, th = 22.0f;
                cv->measure_text(spx, lbl.text.c_str(), &tw, &th);
                const float lx = lbl.screen.x - tw * 0.5f;
                const float ly = lbl.screen.y - th * 0.5f - 34.0f * map_sc;
                draw_outlined_map_text(cv, lx, ly, spx, abgr(240, 246, 254, 240), lbl.text.c_str());
            }
        }

        // 3b. Lunar Province / State Inspector + Country Painter
        {
            hoi4ml_gui_widget_info_t win{};
            if (resolve_widget("pp_lunar_province_inspector", nullptr, vp_w, vp_h, sc, win)) {
                const Rect wr{win.rect.x, win.rect.y, win.rect.w, win.rect.h, true};
                panel_rects_.push_back(wr);
                draw_vanilla_panel_bg(cv, "GFX_tiled_window_1b_border", wr.x, wr.y, wr.w, wr.h, sc);

                hoi4ml_gui_widget_info_t wi{};
                const uint16_t inspect_pid = (selected_prov != 0) ? selected_prov : hovered_prov;
                const LunarProvince* pr = moon_topo.province(inspect_pid);
                const LunarState* st = pr ? moon_topo.state(pr->state_id) : nullptr;

                if (resolve_widget("pp_lunar_province_inspector", "province_title", vp_w, vp_h, sc, wi)) {
                    std::string title = pr
                        ? (moon_topo.display_province_name(pr->id, is_zh_) + " #" + std::to_string(pr->id))
                        : loc("PP_NO_PROVINCE_SELECTED");
                    draw_shadow_text(cv, wi.rect.x, wi.rect.y, scaled_px(wi.font_px, 24.0f), abgr(248, 228, 174, 255),
                                     title.c_str(), wi.rect.w, 0);
                }

                draw_button(cv, "pp_lunar_province_inspector", "btn_rename_province", nullptr,
                            nullptr, renaming_active_ ? "GFX_button_148x34_light" : "GFX_button_94x31",
                            1, vp_w, vp_h, sc, mx, my, hover_tooltip);

                if (pr && st) {
                    if (resolve_widget("pp_lunar_province_inspector", "state_subtitle", vp_w, vp_h, sc, wi)) {
                        std::string sline = loc("PP_STATE_FMT");
                        sline = replace_token(sline, "$STATE$", moon_topo.display_state_name(st->id, is_zh_));
                        sline = replace_token(sline, "$COUNT$", std::to_string(st->province_ids.size()));
                        draw_shadow_text(cv, wi.rect.x, wi.rect.y, scaled_px(wi.font_px, 19.5f), abgr(198, 216, 236, 245),
                                         sline.c_str(), wi.rect.w, 0);
                    }
                    if (resolve_widget("pp_lunar_province_inspector", "terrain_coords_line", vp_w, vp_h, sc, wi)) {
                        char line[192]{};
                        const std::string tname = loc(lunar_terrain_loc_key(pr->terrain));
                        std::snprintf(line, sizeof(line), "%s  |  %.1f°%c, %.1f°%c",
                                      tname.c_str(),
                                      std::fabs(pr->lat_deg), pr->lat_deg >= 0.0f ? 'N' : 'S',
                                      std::fabs(pr->lon_deg), pr->lon_deg >= 0.0f ? 'E' : 'W');
                        draw_shadow_text(cv, wi.rect.x, wi.rect.y, scaled_px(wi.font_px, 18.0f), abgr(188, 200, 212, 242),
                                         line, wi.rect.w, 0);
                    }
                    if (resolve_widget("pp_lunar_province_inspector", "owner_status_line", vp_w, vp_h, sc, wi)) {
                        std::string oline;
                        uint32_t ocol = abgr(184, 192, 204, 240);
                        if (pr->owner_tag.empty()) {
                            oline = is_zh_ ? "归属国家：无主地" : "Owner: Unclaimed";
                        } else {
                            const auto* preset = find_lunar_country_preset(pr->owner_tag);
                            const std::string cname = preset ? (is_zh_ ? preset->name_zh : preset->name_en) : pr->owner_tag;
                            oline = (is_zh_ ? "归属国家：" : "Owner: ") + pr->owner_tag + " (" + cname + ")";
                            ocol = abgr(250, 224, 148, 255);
                        }
                        if (renaming_active_) {
                            oline = loc("PP_RENAME_PROMPT") + " " + rename_buffer_ + "_";
                            ocol = abgr(132, 232, 255, 255);
                        }
                        draw_shadow_text(cv, wi.rect.x, wi.rect.y, scaled_px(wi.font_px, 19.5f), ocol, oline.c_str(), wi.rect.w, 0);
                    }
                    if (resolve_widget("pp_lunar_province_inspector", "resources_header", vp_w, vp_h, sc, wi)) {
                        draw_shadow_text(cv, wi.rect.x, wi.rect.y, scaled_px(wi.font_px, 19.5f), abgr(230, 210, 158, 255),
                                         loc("PP_SECTION_RESOURCES").c_str(), wi.rect.w, 0);
                    }
                    if (resolve_widget("pp_lunar_province_inspector", "resources_row1", vp_w, vp_h, sc, wi)) {
                        char r1[192]{};
                        std::snprintf(r1, sizeof(r1), "%s: %d    %s: %d    %s: %d",
                                      loc("PP_RES_HE3", "He-3").c_str(), pr->resources.helium3,
                                      loc("PP_RES_TI", "Ti").c_str(), pr->resources.titanium,
                                      loc("PP_RES_ICE", "Ice").c_str(), pr->resources.water_ice);
                        draw_shadow_text(cv, wi.rect.x, wi.rect.y, scaled_px(wi.font_px, 18.0f), abgr(162, 232, 214, 248),
                                         r1, wi.rect.w, 0);
                    }
                    if (resolve_widget("pp_lunar_province_inspector", "resources_row2", vp_w, vp_h, sc, wi)) {
                        char r2[192]{};
                        std::snprintf(r2, sizeof(r2), "%s: %d     %s: %d",
                                      loc("PP_RES_REE", "REE").c_str(), std::max(0, pr->resources.rare_earths),
                                      loc("PP_RES_SOLAR", "Solar").c_str(), std::max(1, pr->resources.solar_flux));
                        draw_shadow_text(cv, wi.rect.x, wi.rect.y, scaled_px(wi.font_px, 18.0f), abgr(228, 212, 142, 248),
                                         r2, wi.rect.w, 0);
                    }
                }

                if (resolve_widget("pp_lunar_province_inspector", "palette_header", vp_w, vp_h, sc, wi)) {
                    draw_shadow_text(cv, wi.rect.x, wi.rect.y, scaled_px(wi.font_px, 19.5f), abgr(230, 210, 158, 255),
                                     loc("PP_SECTION_PAINT_OWNER").c_str(), wi.rect.w, 0);
                }
                if (resolve_widget("pp_lunar_province_inspector", "country_palette_area", vp_w, vp_h, sc, wi)) {
                    const auto& presets = lunar_country_presets();
                    const int cols = 6;
                    const int rows = 2;
                    const float gap = 5.0f * sc;
                    const float cell_w = (wi.rect.w - gap * (cols - 1)) / cols;
                    const float cell_h = (wi.rect.h - gap * (rows - 1)) / rows;
                    for (size_t idx = 0; idx < presets.size() && idx < static_cast<size_t>(cols * rows); ++idx) {
                        const int c = static_cast<int>(idx) % cols;
                        const int r = static_cast<int>(idx) / cols;
                        const Rect sr{wi.rect.x + c * (cell_w + gap), wi.rect.y + r * (cell_h + gap), cell_w, cell_h, true};
                        const bool sel = (idx == active_palette_idx_);
                        const bool hov = sr.contains(mx, my);
                        palette_swatches_.push_back({idx, sr});

                        cv->draw_rect_filled(sr.x, sr.y, sr.w, sr.h, presets[idx].color_abgr, 2.0f);
                        if (sel) {
                            cv->draw_rect_outline(sr.x - 1.5f * sc, sr.y - 1.5f * sc, sr.w + 3.0f * sc, sr.h + 3.0f * sc,
                                                  abgr(255, 222, 92, 255), 3.0f, 3.0f * sc);
                            cv->draw_rect_outline(sr.x + 1.0f, sr.y + 1.0f, sr.w - 2.0f, sr.h - 2.0f,
                                                  abgr(255, 255, 255, 235), 1.5f, 1.4f * sc);
                        } else {
                            cv->draw_rect_outline(sr.x, sr.y, sr.w, sr.h,
                                                  hov ? abgr(240, 244, 248, 255) : abgr(34, 40, 48, 220),
                                                  2.0f, 1.2f);
                        }
                        const char* tag_txt = presets[idx].tag[0] ? presets[idx].tag : (is_zh_ ? "清" : "CLR");
                        const float sw_px = 18.0f * sc;
                        const uint32_t c_abgr = presets[idx].color_abgr;
                        const float sr_l = static_cast<float>(c_abgr & 0xFFu) / 255.0f;
                        const float sg_l = static_cast<float>((c_abgr >> 8) & 0xFFu) / 255.0f;
                        const float sb_l = static_cast<float>((c_abgr >> 16) & 0xFFu) / 255.0f;
                        const float luma = 0.299f * sr_l + 0.587f * sg_l + 0.114f * sb_l;
                        if (luma > 0.47f) {
                            cv->draw_text(sr.x, sr.y + std::max(0.0f, (sr.h - sw_px) * 0.5f),
                                          sw_px, abgr(18, 22, 28, 255), tag_txt, sr.w, 1);
                        } else {
                            draw_shadow_text(cv, sr.x, sr.y + std::max(0.0f, (sr.h - sw_px) * 0.5f),
                                             sw_px, abgr(248, 250, 252, 255), tag_txt, sr.w, 1);
                        }
                        if (hov) {
                            hover_tooltip = std::string(presets[idx].tag[0] ? presets[idx].tag : "---") + " - " +
                                            (is_zh_ ? presets[idx].name_zh : presets[idx].name_en);
                        }
                    }
                }

                draw_button(cv, "pp_lunar_province_inspector", "btn_claim_province", nullptr,
                            nullptr, "GFX_button_148x34", 1, vp_w, vp_h, sc, mx, my, hover_tooltip);
                draw_button(cv, "pp_lunar_province_inspector", "btn_claim_state", nullptr,
                            nullptr, "GFX_button_148x34", 1, vp_w, vp_h, sc, mx, my, hover_tooltip);
                draw_button(cv, "pp_lunar_province_inspector", "btn_toggle_brush", nullptr,
                            brush_mode_ ? loc("PP_BTN_BRUSH_MODE_ON").c_str() : loc("PP_BTN_BRUSH_MODE").c_str(),
                            brush_mode_ ? "GFX_button_148x34_light" : "GFX_button_148x34",
                            1, vp_w, vp_h, sc, mx, my, hover_tooltip);
                draw_button(cv, "pp_lunar_province_inspector", "btn_reroll_names", nullptr,
                            nullptr, "GFX_button_148x34", 1, vp_w, vp_h, sc, mx, my, hover_tooltip);
                draw_button(cv, "pp_lunar_province_inspector", "btn_restore_placeholders", nullptr,
                            nullptr, "GFX_button_359x34", 1, vp_w, vp_h, sc, mx, my, hover_tooltip);
            }
        }

        // 3c. Real-Time Lunar Minimap Window
        {
            hoi4ml_gui_widget_info_t win{};
            if (resolve_widget("pp_lunar_minimap_window", nullptr, vp_w, vp_h, sc, win)) {
                const Rect wr{win.rect.x, win.rect.y, win.rect.w, win.rect.h, true};
                panel_rects_.push_back(wr);
                draw_vanilla_panel_bg(cv, "GFX_tiled_window_1b_border", wr.x, wr.y, wr.w, wr.h, sc);

                hoi4ml_gui_widget_info_t wi{};
                if (resolve_widget("pp_lunar_minimap_window", "minimap_title", vp_w, vp_h, sc, wi)) {
                    draw_shadow_text(cv, wi.rect.x, wi.rect.y, scaled_px(wi.font_px, 19.0f), abgr(234, 214, 162, 255),
                                     loc("PP_MINIMAP_MOON_TITLE").c_str(), wi.rect.w, 0);
                }

                draw_button(cv, "pp_lunar_minimap_window", "btn_mode_political", nullptr,
                            nullptr, moon_map_mode == LunarMapMode::Political ? "GFX_button_148x34_light" : "GFX_button_94x31",
                            1, vp_w, vp_h, sc, mx, my, hover_tooltip);
                draw_button(cv, "pp_lunar_minimap_window", "btn_mode_terrain", nullptr,
                            nullptr, moon_map_mode == LunarMapMode::Terrain ? "GFX_button_148x34_light" : "GFX_button_94x31",
                            1, vp_w, vp_h, sc, mx, my, hover_tooltip);
                draw_button(cv, "pp_lunar_minimap_window", "btn_mode_resource", nullptr,
                            nullptr, moon_map_mode == LunarMapMode::Resource ? "GFX_button_148x34_light" : "GFX_button_94x31",
                            1, vp_w, vp_h, sc, mx, my, hover_tooltip);

                if (resolve_widget("pp_lunar_minimap_window", "minimap_canvas", vp_w, vp_h, sc, wi)) {
                    const Rect mr{wi.rect.x, wi.rect.y, wi.rect.w, wi.rect.h, true};
                    minimap_canvas_rect_ = mr;
#if defined(_WIN32)
                    if (void* srv = moon_ren.minimap_srv()) {
                        cv->draw_texture(srv, mr.x, mr.y, mr.w, mr.h, 0.0f, 0.0f, 1.0f, 1.0f, abgr(255, 255, 255, 255));
                    } else
#endif
                    {
                        cv->draw_rect_filled(mr.x, mr.y, mr.w, mr.h, abgr(42, 46, 54, 255), 0.0f);
                    }
                    cv->draw_rect_outline(mr.x, mr.y, mr.w, mr.h, abgr(178, 150, 92, 235), 0.0f, 1.4f);

                    float cu = 0.5f, cv_y = 0.5f, hu = 0.12f, hv = 0.12f;
                    LunarRenderer::solar_minimap_view_box(solar_cam, eph, cu, cv_y, hu, hv);
                    cv->push_clip_rect(mr.x, mr.y, mr.w, mr.h);
                    for (float shift : {-1.0f, 0.0f, 1.0f}) {
                        const float x0 = mr.x + (cu + shift - hu) * mr.w;
                        const float y0 = mr.y + clampf(cv_y - hv, 0.0f, 1.0f) * mr.h;
                        const float bw = hu * 2.0f * mr.w;
                        const float bh = (clampf(cv_y + hv, 0.0f, 1.0f) - clampf(cv_y - hv, 0.0f, 1.0f)) * mr.h;
                        if (x0 + bw >= mr.x && x0 <= mr.x + mr.w) {
                            cv->draw_rect_outline(x0, y0, bw, bh, abgr(255, 238, 152, 240), 0.0f, 1.8f);
                        }
                    }
                    const float cx = mr.x + cu * mr.w;
                    const float cy = mr.y + cv_y * mr.h;
                    cv->draw_line(cx - 5.0f, cy, cx + 5.0f, cy, abgr(255, 245, 200, 235), 1.4f);
                    cv->draw_line(cx, cy - 5.0f, cx, cy + 5.0f, abgr(255, 245, 200, 235), 1.4f);
                    cv->pop_clip_rect();
                }
            }
        }

        if (!popup_open && hover_tooltip.empty() && hovered_prov != 0 &&
            my >= 84.0f * sc && !is_point_over_hud(mx, my, view_mode)) {
            if (const LunarProvince* hp = moon_topo.province(hovered_prov)) {
                const std::string pname = moon_topo.display_province_name(hp->id, is_zh_);
                const std::string sname = moon_topo.display_state_name(hp->state_id, is_zh_);
                const std::string tname = loc(lunar_terrain_loc_key(hp->terrain));
                hover_tooltip = "§Y" + pname + "§! (#" + std::to_string(hp->id) + ")\n" +
                                (is_zh_ ? "大区：" : "State: ") + sname + "\n" +
                                (is_zh_ ? "地形：" : "Terrain: ") + tname + "\n" +
                                (is_zh_ ? "归属：" : "Owner: ") +
                                (hp->owner_tag.empty() ? (is_zh_ ? "§g无主地§!" : "§gUnclaimed§!") : ("§G" + hp->owner_tag + "§!"));
            }
        }
    }

    if (!popup_open) {
        pending_hover_tooltip_ = std::move(hover_tooltip);
    }
}

void PlanetHud::render_foreground_overlay(const hoi4ml_dx11_pass_ctx_t& ctx,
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
                                          float mouse_y) {
    if (!api_ || !api_->get_hud_canvas) return;
    const hoi4ml_hud_canvas_t* cv = api_->get_hud_canvas();
    if (!cv) return;

    is_zh_ = (!world.language || std::strstr(world.language, "chinese") != nullptr);
    const float vp_w = static_cast<float>(ctx.width);
    const float vp_h = static_cast<float>(ctx.height);
    const float sc   = (ctx.gui_scale >= 0.5f && ctx.gui_scale <= 3.0f) ? ctx.gui_scale : 1.0f;
    const bool popup_open = (world.struct_size >= offsetof(hoi4ml_world_info_t, hoi4_popup_open) + sizeof(int)) &&
                            (world.hoi4_popup_open != 0);

    if (view_mode == ViewMode::EarthSurface) {
        buttons_.clear();
        panel_rects_.clear();
        palette_swatches_.clear();
        solar_label_hits_.clear();
        minimap_canvas_rect_ = {};
        space_toggle_rect_ = {};
        std::string hover_tooltip;

        hoi4ml_gui_widget_info_t wi{};
        if (resolve_widget("pp_space_mapmode_button_window", "btn_toggle_space_view", vp_w, vp_h, sc, wi)) {
            Rect r{wi.rect.x, wi.rect.y, wi.rect.w, wi.rect.h, true};
            if (api_->get_mapmodes_anchor_rect) {
                hoi4ml_rect_t mm{};
                if (api_->get_mapmodes_anchor_rect(&mm) && mm.visible && mm.w > 10.0f && mm.h > 10.0f) {
                    r.x = std::min(r.x, mm.x + mm.w - r.w - 4.0f * sc);
                    r.y = std::min(r.y, mm.y - r.h - 6.0f * sc);
                }
            }
            space_toggle_rect_ = r;
            panel_rects_.push_back(r);
            const bool hov = !popup_open && r.contains(mouse_x, mouse_y);
            buttons_.push_back({"btn_toggle_space_view", r, wi.tooltip_key});
            if (hov && wi.tooltip_key[0]) hover_tooltip = loc(wi.tooltip_key);
            const uint32_t tint = hov ? abgr(255, 255, 255, 255) : abgr(236, 240, 244, 248);
            cv->draw_gfx_sprite("GFX_mapmode_buttons_deselected_big", r.x, r.y, r.w, r.h, sc, 1, tint);
            if (!cv->draw_gfx_sprite("GFX_pp_mapmode_space", r.x, r.y, r.w, r.h, sc, 1, tint)) {
                cv->draw_rect_outline(r.x, r.y, r.w, r.h, abgr(218, 184, 108, 255), 3.0f, 2.0f);
            }
        }
        if (!hover_tooltip.empty() && cv->draw_ck3_tooltip) {
            cv->draw_ck3_tooltip(mouse_x, mouse_y, hover_tooltip.c_str());
        }
        return;
    }

    // Fallback on frame 0 before pre-GUI pass hooks the backbuffer
    if (!pre_gui_already_rendered) {
        render_pre_gui(ctx, world, view_mode, moon_gameplay_active,
                       eph, solar_cam, solar_ren, hovered_body, selected_body,
                       moon_topo, moon_ren, moon_map_mode, hovered_prov, selected_prov,
                       mouse_x, mouse_y);
    }

    // Only draw hover tooltips on foreground overlay when NO HOI4 event/newspaper/panel is open!
    if (!popup_open && !pending_hover_tooltip_.empty() && cv->draw_ck3_tooltip) {
        cv->draw_ck3_tooltip(mouse_x, mouse_y, pending_hover_tooltip_.c_str());
    }
}

void PlanetHud::teleport_moon_from_minimap(float mx, float my, const SolarEphemeris& eph, SolarCamera& solar_cam) const {
    if (!minimap_canvas_rect_.valid || minimap_canvas_rect_.w < 2.0f || minimap_canvas_rect_.h < 2.0f) return;
    float u = clampf((mx - minimap_canvas_rect_.x) / minimap_canvas_rect_.w, 0.0f, 0.9999f) - 0.5f;
    if (u < 0.0f) u += 1.0f;
    const float v = clampf((my - minimap_canvas_rect_.y) / minimap_canvas_rect_.h, 0.04f, 0.96f);
    LunarRenderer::focus_solar_cam_on_lunar_dir(solar_cam, eph, equirect_uv_to_dir(u, v));
}

bool PlanetHud::is_point_over_hud(float mx, float my, ViewMode /*view_mode*/) const {
    for (const auto& r : panel_rects_) {
        if (r.contains(mx, my)) return true;
    }
    return false;
}

HudActionResult PlanetHud::on_mouse_down(int button,
                                         float mx,
                                         float my,
                                         ViewMode view_mode,
                                         bool moon_gameplay_active,
                                         const SolarEphemeris& eph,
                                         SolarCamera& solar_cam,
                                         LunarTopology& moon_topo,
                                         LunarMapMode& moon_map_mode,
                                         uint16_t selected_prov) {
    HudActionResult res{};
    if (button != 0) return res;

    if (moon_gameplay_active && minimap_canvas_rect_.contains(mx, my)) {
        dragging_minimap_ = true;
        teleport_moon_from_minimap(mx, my, eph, solar_cam);
        res.consumed = true;
        return res;
    }

    if (moon_gameplay_active) {
        for (const auto& sw : palette_swatches_) {
            if (sw.second.contains(mx, my)) {
                active_palette_idx_ = sw.first;
                play_sound("click_checkbox");
                res.consumed = true;
                return res;
            }
        }
    }

    for (const auto& b : buttons_) {
        if (!b.rect.contains(mx, my)) continue;
        res.consumed = true;
        if (b.id == "btn_toggle_space_view") {
            play_sound("click_ok");
            res.request_toggle_space = true;
        } else if (b.id == "btn_goto_earth") {
            play_sound("click_ok");
            res.request_goto_earth = true;
        } else if (b.id == "btn_goto_solar") {
            play_sound("click_ok");
            res.request_goto_solar = true;
        } else if (b.id == "btn_enter_planet") {
            play_sound("click_ok");
            res.request_enter_selected_body = true;
        } else if (b.id == "btn_claim_province") {
            if (selected_prov != 0) {
                const auto& p = active_country_preset();
                moon_topo.claim_province(selected_prov, p.tag, p.color_abgr);
                if (api_ && api_->log) {
                    char msg[160]{};
                    std::snprintf(msg, sizeof(msg), "Claimed lunar province #%u -> %s", selected_prov, p.tag[0] ? p.tag : "UNCLAIMED");
                    api_->log(HOI4ML_LOG_INFO, "project.planet", msg);
                }
                play_sound("click_ok");
                res.request_save_state = true;
            }
        } else if (b.id == "btn_claim_state") {
            if (const LunarProvince* pr = moon_topo.province(selected_prov)) {
                const auto& p = active_country_preset();
                moon_topo.claim_state(pr->state_id, p.tag, p.color_abgr);
                if (api_ && api_->log) {
                    char msg[160]{};
                    std::snprintf(msg, sizeof(msg), "Claimed lunar state #%u (prov #%u) -> %s",
                                  pr->state_id, selected_prov, p.tag[0] ? p.tag : "UNCLAIMED");
                    api_->log(HOI4ML_LOG_INFO, "project.planet", msg);
                }
                play_sound("click_ok");
                res.request_save_state = true;
            }
        } else if (b.id == "btn_toggle_brush") {
            brush_mode_ = !brush_mode_;
            play_sound("click_checkbox");
        } else if (b.id == "btn_reroll_names") {
            play_sound("click_ok");
            res.request_reroll_names = true;
        } else if (b.id == "btn_restore_placeholders") {
            play_sound("click_default");
            res.request_restore_placeholders = true;
        } else if (b.id == "btn_rename_province") {
            if (selected_prov != 0) {
                renaming_active_ = !renaming_active_;
                if (renaming_active_) {
                    rename_buffer_ = moon_topo.display_province_name(selected_prov, is_zh_);
                }
                play_sound("click_default");
            }
        } else if (b.id == "btn_mode_political") {
            moon_map_mode = LunarMapMode::Political;
            play_sound("click_checkbox");
        } else if (b.id == "btn_mode_terrain") {
            moon_map_mode = LunarMapMode::Terrain;
            play_sound("click_checkbox");
        } else if (b.id == "btn_mode_resource") {
            moon_map_mode = LunarMapMode::Resource;
            play_sound("click_checkbox");
        }
        return res;
    }

    if (view_mode == ViewMode::SolarSystem) {
        for (const auto& lbl : solar_label_hits_) {
            if (lbl.second.contains(mx, my)) {
                play_sound("click_default");
                res.select_solar_body = lbl.first;
                res.consumed = true;
                return res;
            }
        }
    }

    if (is_point_over_hud(mx, my, view_mode)) {
        res.consumed = true;
    }
    return res;
}

bool PlanetHud::on_mouse_move(float mx,
                              float my,
                              bool lmb_down,
                              bool moon_gameplay_active,
                              const SolarEphemeris& eph,
                              SolarCamera& solar_cam) {
    if (dragging_minimap_) {
        if (lmb_down && moon_gameplay_active) {
            teleport_moon_from_minimap(mx, my, eph, solar_cam);
            return true;
        }
        dragging_minimap_ = false;
    }
    return false;
}

void PlanetHud::on_mouse_up(int button) {
    if (button == 0) dragging_minimap_ = false;
}

bool PlanetHud::on_char_input(uint32_t utf32_codepoint,
                              LunarTopology& /*moon_topo*/,
                              uint16_t /*selected_prov*/,
                              bool& out_saved) {
    out_saved = false;
    if (!renaming_active_) return false;
    if (utf32_codepoint >= 0x20u && utf32_codepoint != 0x7Fu && rename_buffer_.size() < 48u) {
        append_utf8(rename_buffer_, utf32_codepoint);
    }
    return true;
}

bool PlanetHud::on_key_down(uint32_t vk,
                            LunarTopology& moon_topo,
                            uint16_t selected_prov,
                            bool& out_saved) {
    out_saved = false;
    if (!renaming_active_) return false;
    if (vk == 0x0Du /* VK_RETURN */) {
        if (selected_prov != 0) {
            moon_topo.set_province_custom_name(selected_prov, rename_buffer_);
            out_saved = true;
        }
        renaming_active_ = false;
        play_sound("click_ok");
        return true;
    }
    if (vk == 0x1Bu /* VK_ESCAPE */) {
        renaming_active_ = false;
        play_sound("click_close");
        return true;
    }
    if (vk == 0x08u /* VK_BACK */) {
        pop_utf8_char(rename_buffer_);
        return true;
    }
    return true;
}

} // namespace pp
