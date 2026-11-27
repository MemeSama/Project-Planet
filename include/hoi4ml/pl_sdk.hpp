#pragma once

/*
 * Pluguin Loader (PL) — Header-Only C++20 Plugin SDK (`pl_sdk.hpp`)
 *
 * Wraps the C ABI v1 (`hoi4ml/api.h`) with automatic `struct_size` checks,
 * implicit explicit-`host`-handle passing, and ergonomic C++20 helpers.
 */

#include "hoi4ml/api.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace pl {

namespace detail {

template <typename StructT, typename FieldT>
inline bool has_field(const StructT* ptr, FieldT StructT::* member) {
    if (!ptr) return false;
    const auto base = reinterpret_cast<uintptr_t>(ptr);
    const auto addr = reinterpret_cast<uintptr_t>(&(ptr->*member));
    const size_t end_off = static_cast<size_t>(addr - base) + sizeof(FieldT);
    return static_cast<size_t>(ptr->struct_size) >= end_off;
}

inline const hoi4ml_host_api_t*& host_ref() {
    static const hoi4ml_host_api_t* g_host = nullptr;
    return g_host;
}

inline const hoi4ml_tooltip_api_t*& tooltip_ref() {
    static const hoi4ml_tooltip_api_t* g_tt = nullptr;
    return g_tt;
}

inline const hoi4ml_font_api_t*& font_ref() {
    static const hoi4ml_font_api_t* g_font = nullptr;
    return g_font;
}

inline const hoi4ml_hoi4_api_t*& hoi4_ref() {
    static const hoi4ml_hoi4_api_t* g_hoi4 = nullptr;
    return g_hoi4;
}

inline const hoi4ml_bus_api_t*& bus_ref() {
    static const hoi4ml_bus_api_t* g_bus = nullptr;
    return g_bus;
}

} // namespace detail

inline bool init(const hoi4ml_host_api_t* host) {
    if (!host || host->abi_version != HOI4ML_ABI_VERSION) return false;
    detail::host_ref() = host;
    detail::tooltip_ref() = (detail::has_field(host, &hoi4ml_host_api_t::get_tooltip_api) && host->get_tooltip_api)
                                ? host->get_tooltip_api()
                                : nullptr;
    detail::font_ref() = (detail::has_field(host, &hoi4ml_host_api_t::get_font_api) && host->get_font_api)
                             ? host->get_font_api()
                             : nullptr;
    detail::hoi4_ref() = (detail::has_field(host, &hoi4ml_host_api_t::get_hoi4_api) && host->get_hoi4_api)
                             ? host->get_hoi4_api()
                             : nullptr;
    detail::bus_ref() = (detail::has_field(host, &hoi4ml_host_api_t::get_bus_api) && host->get_bus_api)
                            ? host->get_bus_api()
                            : nullptr;
    return true;
}

inline void shutdown() {
    detail::host_ref() = nullptr;
    detail::tooltip_ref() = nullptr;
    detail::font_ref() = nullptr;
    detail::hoi4_ref() = nullptr;
    detail::bus_ref() = nullptr;
}

inline const hoi4ml_host_api_t* host() { return detail::host_ref(); }

inline std::string plugin_id() {
    auto* h = detail::host_ref();
    if (detail::has_field(h, &hoi4ml_host_api_t::plugin_id) && h->plugin_id) return h->plugin_id;
    return {};
}

inline std::string plugin_namespace() {
    auto* h = detail::host_ref();
    if (detail::has_field(h, &hoi4ml_host_api_t::plugin_namespace) && h->plugin_namespace) return h->plugin_namespace;
    return {};
}

inline std::string plugin_root_dir() {
    auto* h = detail::host_ref();
    if (detail::has_field(h, &hoi4ml_host_api_t::plugin_root_dir) && h->plugin_root_dir) return h->plugin_root_dir;
    return {};
}

inline bool is_debug_mode() {
    auto* h = detail::host_ref();
    return detail::has_field(h, &hoi4ml_host_api_t::is_debug_mode) && h->is_debug_mode != 0;
}

inline bool has_capability(uint64_t cap_bit) {
    auto* h = detail::host_ref();
    return h && ((h->capabilities & cap_bit) == cap_bit);
}

inline std::string plugin_data_dir(const char* override_id = nullptr) {
    auto* h = detail::host_ref();
    if (!detail::has_field(h, &hoi4ml_host_api_t::get_plugin_data_dir) || !h->get_plugin_data_dir) return {};
    const std::string id = override_id ? std::string(override_id) : plugin_id();
    if (id.empty()) return {};
    char buf[4096] = {};
    const size_t n = h->get_plugin_data_dir(id.c_str(), buf, sizeof(buf));
    return (n > 0) ? std::string(buf, n) : std::string{};
}

inline void log(hoi4ml_log_level_t level, const std::string& msg, const char* tag = nullptr) {
    auto* h = detail::host_ref();
    if (!detail::has_field(h, &hoi4ml_host_api_t::log) || !h->log) return;
    const std::string pid = tag ? std::string(tag) : plugin_id();
    h->log(level, pid.empty() ? "plugin" : pid.c_str(), msg.c_str());
}
inline void log_debug(const std::string& msg, const char* tag = nullptr) { log(HOI4ML_LOG_DEBUG, msg, tag); }
inline void log_info(const std::string& msg, const char* tag = nullptr)  { log(HOI4ML_LOG_INFO, msg, tag); }
inline void log_warn(const std::string& msg, const char* tag = nullptr)  { log(HOI4ML_LOG_WARN, msg, tag); }
inline void log_error(const std::string& msg, const char* tag = nullptr) { log(HOI4ML_LOG_ERROR, msg, tag); }

// ----------------------------------------------------------------------------
// 1. Tooltip Open API (`pl::tooltip`)
// ----------------------------------------------------------------------------
namespace tooltip {

inline bool submit(const std::string& rich_text, float mx, float my,
                   hoi4ml_tooltip_source_t src = HOI4ML_TOOLTIP_SRC_PLUGIN_HUD) {
    auto* t = detail::tooltip_ref();
    return detail::has_field(t, &hoi4ml_tooltip_api_t::submit_tooltip) && t->submit_tooltip &&
           t->submit_tooltip(detail::host_ref(), static_cast<int>(src), rich_text.c_str(), mx, my) != 0;
}

inline bool clear(hoi4ml_tooltip_source_t src = HOI4ML_TOOLTIP_SRC_PLUGIN_HUD) {
    auto* t = detail::tooltip_ref();
    return detail::has_field(t, &hoi4ml_tooltip_api_t::clear_tooltip) && t->clear_tooltip &&
           t->clear_tooltip(detail::host_ref(), static_cast<int>(src)) != 0;
}

inline bool dismiss_all() {
    auto* t = detail::tooltip_ref();
    return detail::has_field(t, &hoi4ml_tooltip_api_t::dismiss_all) && t->dismiss_all &&
           t->dismiss_all(detail::host_ref()) != 0;
}

inline hoi4ml_tooltip_state_t state() {
    hoi4ml_tooltip_state_t st{};
    st.struct_size = sizeof(st);
    auto* t = detail::tooltip_ref();
    if (detail::has_field(t, &hoi4ml_tooltip_api_t::get_state) && t->get_state) {
        t->get_state(detail::host_ref(), &st);
    }
    return st;
}

inline int register_concepts_file(const std::string& path_utf8) {
    auto* t = detail::tooltip_ref();
    if (detail::has_field(t, &hoi4ml_tooltip_api_t::register_concepts_file) && t->register_concepts_file) {
        return t->register_concepts_file(detail::host_ref(), path_utf8.c_str());
    }
    return -1;
}

inline int register_concepts_dir(const std::string& dir_utf8) {
    auto* t = detail::tooltip_ref();
    if (detail::has_field(t, &hoi4ml_tooltip_api_t::register_concepts_dir) && t->register_concepts_dir) {
        return t->register_concepts_dir(detail::host_ref(), dir_utf8.c_str());
    }
    return -1;
}

inline bool register_concept(const hoi4ml_tooltip_concept_desc_t& desc) {
    auto* t = detail::tooltip_ref();
    return detail::has_field(t, &hoi4ml_tooltip_api_t::register_concept) && t->register_concept &&
           t->register_concept(detail::host_ref(), &desc) != 0;
}

inline bool unregister_concept(const std::string& concept_id) {
    auto* t = detail::tooltip_ref();
    return detail::has_field(t, &hoi4ml_tooltip_api_t::unregister_concept) && t->unregister_concept &&
           t->unregister_concept(detail::host_ref(), concept_id.c_str()) != 0;
}

inline bool register_skin_dir(const std::string& skin_id, const std::string& dir_utf8, int priority = 0) {
    auto* t = detail::tooltip_ref();
    return detail::has_field(t, &hoi4ml_tooltip_api_t::register_skin_dir) && t->register_skin_dir &&
           t->register_skin_dir(detail::host_ref(), skin_id.c_str(), dir_utf8.c_str(), priority) != 0;
}

inline bool unregister_skin(const std::string& skin_id) {
    auto* t = detail::tooltip_ref();
    return detail::has_field(t, &hoi4ml_tooltip_api_t::unregister_skin) && t->unregister_skin &&
           t->unregister_skin(detail::host_ref(), skin_id.c_str()) != 0;
}

inline bool set_color_code(char code, uint32_t abgr) {
    auto* t = detail::tooltip_ref();
    return detail::has_field(t, &hoi4ml_tooltip_api_t::set_color_code) && t->set_color_code &&
           t->set_color_code(detail::host_ref(), code, abgr) != 0;
}

inline bool set_loc_override(const std::string& match_utf8, const std::string& repl_utf8) {
    auto* t = detail::tooltip_ref();
    if (detail::has_field(t, &hoi4ml_tooltip_api_t::set_loc_override) && t->set_loc_override) {
        return t->set_loc_override(detail::host_ref(), match_utf8.c_str(), repl_utf8.c_str()) != 0;
    }
    auto* h = detail::host_ref();
    return detail::has_field(h, &hoi4ml_host_api_t::set_loc_override) && h->set_loc_override &&
           h->set_loc_override(match_utf8.c_str(), repl_utf8.c_str()) != 0;
}

inline bool clear_loc_overrides() {
    auto* t = detail::tooltip_ref();
    return detail::has_field(t, &hoi4ml_tooltip_api_t::clear_loc_overrides) && t->clear_loc_overrides &&
           t->clear_loc_overrides(detail::host_ref()) != 0;
}

inline bool register_decorator(const std::string& decorator_id, int priority,
                               hoi4ml_tooltip_decorator_fn fn, void* user_data = nullptr) {
    auto* t = detail::tooltip_ref();
    return detail::has_field(t, &hoi4ml_tooltip_api_t::register_decorator) && t->register_decorator &&
           t->register_decorator(detail::host_ref(), decorator_id.c_str(), priority, fn, user_data) != 0;
}

inline bool unregister_decorator(const std::string& decorator_id) {
    auto* t = detail::tooltip_ref();
    return detail::has_field(t, &hoi4ml_tooltip_api_t::unregister_decorator) && t->unregister_decorator &&
           t->unregister_decorator(detail::host_ref(), decorator_id.c_str()) != 0;
}

} // namespace tooltip

// ----------------------------------------------------------------------------
// 2. Font Open API (`pl::font`)
// ----------------------------------------------------------------------------
namespace font {

inline bool is_vector_active() {
    auto* f = detail::font_ref();
    return detail::has_field(f, &hoi4ml_font_api_t::is_vector_fonts_active) && f->is_vector_fonts_active &&
           f->is_vector_fonts_active(detail::host_ref()) != 0;
}

inline bool set_vector_enabled(bool enabled) {
    auto* f = detail::font_ref();
    if (detail::has_field(f, &hoi4ml_font_api_t::set_vector_fonts_enabled) && f->set_vector_fonts_enabled) {
        return f->set_vector_fonts_enabled(detail::host_ref(), enabled ? 1 : 0) != 0;
    }
    auto* h = detail::host_ref();
    return detail::has_field(h, &hoi4ml_host_api_t::set_vector_fonts_enabled) && h->set_vector_fonts_enabled &&
           h->set_vector_fonts_enabled(enabled ? 1 : 0) != 0;
}

inline bool register_rule(const std::string& pattern, const std::string& ttf_path,
                          float px = 0.0f, float outline_px = -1.0f, float supersample = 0.0f) {
    auto* f = detail::font_ref();
    return detail::has_field(f, &hoi4ml_font_api_t::register_rule) && f->register_rule &&
           f->register_rule(detail::host_ref(), pattern.c_str(), ttf_path.c_str(), px, outline_px, supersample) != 0;
}

inline int load_rules_ini(const std::string& ini_path) {
    auto* f = detail::font_ref();
    if (detail::has_field(f, &hoi4ml_font_api_t::load_rules_ini) && f->load_rules_ini) {
        return f->load_rules_ini(detail::host_ref(), ini_path.c_str());
    }
    return -1;
}

inline bool clear_my_rules() {
    auto* f = detail::font_ref();
    return detail::has_field(f, &hoi4ml_font_api_t::clear_my_rules) && f->clear_my_rules &&
           f->clear_my_rules(detail::host_ref()) != 0;
}

inline std::pair<float, float> measure_text(const std::string& gui_font, float phys_px, const std::string& text) {
    float w = 0.0f, h = 0.0f;
    auto* f = detail::font_ref();
    if (detail::has_field(f, &hoi4ml_font_api_t::measure_text) && f->measure_text) {
        f->measure_text(detail::host_ref(), gui_font.c_str(), phys_px, text.c_str(), &w, &h);
    }
    return {w, h};
}

} // namespace font

// ----------------------------------------------------------------------------
// 3. HOI4 Engine & Data Open API (`pl::hoi4` — Tier A + Tier B)
// ----------------------------------------------------------------------------
namespace hoi4 {

inline hoi4ml_world_info_t world_info() {
    hoi4ml_world_info_t wi{};
    wi.struct_size = sizeof(wi);
    auto* g = detail::hoi4_ref();
    if (detail::has_field(g, &hoi4ml_hoi4_api_t::get_world_info) && g->get_world_info) {
        g->get_world_info(detail::host_ref(), &wi);
    }
    return wi;
}

inline bool in_game() {
    auto* g = detail::hoi4_ref();
    return detail::has_field(g, &hoi4ml_hoi4_api_t::is_in_game) && g->is_in_game &&
           g->is_in_game(detail::host_ref()) != 0;
}

inline bool title_menu() {
    auto* g = detail::hoi4_ref();
    return detail::has_field(g, &hoi4ml_hoi4_api_t::is_title_menu) && g->is_title_menu &&
           g->is_title_menu(detail::host_ref()) != 0;
}

inline bool observer_mode() {
    auto* g = detail::hoi4_ref();
    return detail::has_field(g, &hoi4ml_hoi4_api_t::is_observer_mode) && g->is_observer_mode &&
           g->is_observer_mode(detail::host_ref()) != 0;
}

inline bool world_to_screen(float wx, float wy, float wz, float& sx, float& sy, float* ndc_z = nullptr) {
    auto* g = detail::hoi4_ref();
    return detail::has_field(g, &hoi4ml_hoi4_api_t::world_to_screen) && g->world_to_screen &&
           g->world_to_screen(detail::host_ref(), wx, wy, wz, &sx, &sy, ndc_z) != 0;
}

inline bool screen_to_world(float sx, float sy, float& wx, float& wy, float& wz) {
    auto* g = detail::hoi4_ref();
    return detail::has_field(g, &hoi4ml_hoi4_api_t::screen_to_world) && g->screen_to_world &&
           g->screen_to_world(detail::host_ref(), sx, sy, &wx, &wy, &wz) != 0;
}

inline std::string active_language() {
    auto* g = detail::hoi4_ref();
    if (!detail::has_field(g, &hoi4ml_hoi4_api_t::get_active_language) || !g->get_active_language) return {};
    char buf[64] = {};
    const size_t n = g->get_active_language(detail::host_ref(), buf, sizeof(buf));
    return (n > 0) ? std::string(buf, n) : std::string{};
}

inline std::vector<hoi4ml_mod_info_t> enabled_mods() {
    std::vector<hoi4ml_mod_info_t> out;
    auto* g = detail::hoi4_ref();
    if (!detail::has_field(g, &hoi4ml_hoi4_api_t::enumerate_enabled_mods) || !g->enumerate_enabled_mods) return out;
    g->enumerate_enabled_mods(detail::host_ref(),
        [](const hoi4ml_mod_info_t* info, void* ud) {
            if (info && ud) static_cast<std::vector<hoi4ml_mod_info_t>*>(ud)->push_back(*info);
        }, &out);
    return out;
}

inline std::vector<hoi4ml_country_info_t> countries() {
    std::vector<hoi4ml_country_info_t> out;
    auto* g = detail::hoi4_ref();
    if (!detail::has_field(g, &hoi4ml_hoi4_api_t::enumerate_countries) || !g->enumerate_countries) return out;
    const size_t n = g->enumerate_countries(detail::host_ref(), nullptr, 0);
    if (n == 0) return out;
    out.resize(n);
    const size_t got = g->enumerate_countries(detail::host_ref(), out.data(), out.size());
    out.resize(got);
    return out;
}

inline bool country_profile(const std::string& tag, hoi4ml_country_profile_t& out_profile) {
    out_profile = hoi4ml_country_profile_t{};
    out_profile.struct_size = sizeof(out_profile);
    auto* g = detail::hoi4_ref();
    return detail::has_field(g, &hoi4ml_hoi4_api_t::get_country_profile) && g->get_country_profile &&
           g->get_country_profile(detail::host_ref(), tag.c_str(), &out_profile) != 0;
}

inline std::string resolve_loc(const std::string& key) {
    auto* g = detail::hoi4_ref();
    if (!detail::has_field(g, &hoi4ml_hoi4_api_t::resolve_loc_key) || !g->resolve_loc_key) return {};
    char buf[2048] = {};
    const size_t n = g->resolve_loc_key(detail::host_ref(), key.c_str(), buf, sizeof(buf));
    return (n > 0) ? std::string(buf, n) : std::string{};
}

inline std::string resolve_vfs(const std::string& rel_path) {
    auto* g = detail::hoi4_ref();
    if (!detail::has_field(g, &hoi4ml_hoi4_api_t::resolve_vfs_file) || !g->resolve_vfs_file) return {};
    char buf[4096] = {};
    const size_t n = g->resolve_vfs_file(detail::host_ref(), rel_path.c_str(), buf, sizeof(buf));
    return (n > 0) ? std::string(buf, n) : std::string{};
}

inline bool register_script_prefix(const std::string& prefix, hoi4ml_script_var_handler_fn fn, void* ud = nullptr) {
    auto* g = detail::hoi4_ref();
    if (detail::has_field(g, &hoi4ml_hoi4_api_t::register_script_prefix) && g->register_script_prefix) {
        return g->register_script_prefix(detail::host_ref(), prefix.c_str(), fn, ud) != 0;
    }
    auto* h = detail::host_ref();
    return detail::has_field(h, &hoi4ml_host_api_t::register_script_prefix) && h->register_script_prefix &&
           h->register_script_prefix(prefix.c_str(), fn, ud) != 0;
}

inline bool unregister_script_prefix(const std::string& prefix) {
    auto* g = detail::hoi4_ref();
    if (detail::has_field(g, &hoi4ml_hoi4_api_t::unregister_script_prefix) && g->unregister_script_prefix) {
        return g->unregister_script_prefix(detail::host_ref(), prefix.c_str()) != 0;
    }
    auto* h = detail::host_ref();
    return detail::has_field(h, &hoi4ml_host_api_t::unregister_script_prefix) && h->unregister_script_prefix &&
           h->unregister_script_prefix(prefix.c_str()) != 0;
}

inline bool set_window_title(const std::string& title_utf8) {
    auto* g = detail::hoi4_ref();
    if (detail::has_field(g, &hoi4ml_hoi4_api_t::set_window_title) && g->set_window_title) {
        return g->set_window_title(detail::host_ref(), title_utf8.c_str()) != 0;
    }
    auto* h = detail::host_ref();
    return detail::has_field(h, &hoi4ml_host_api_t::set_window_title) && h->set_window_title &&
           h->set_window_title(title_utf8.c_str()) != 0;
}

inline bool set_meta_enabled(bool enabled) {
    auto* g = detail::hoi4_ref();
    if (detail::has_field(g, &hoi4ml_hoi4_api_t::set_meta_postprocess_enabled) && g->set_meta_postprocess_enabled) {
        return g->set_meta_postprocess_enabled(detail::host_ref(), enabled ? 1 : 0) != 0;
    }
    auto* h = detail::host_ref();
    return detail::has_field(h, &hoi4ml_host_api_t::set_meta_postprocess_enabled) && h->set_meta_postprocess_enabled &&
           h->set_meta_postprocess_enabled(enabled ? 1 : 0) != 0;
}

inline bool supports_meta_effect() {
    auto* g = detail::hoi4_ref();
    if (detail::has_field(g, &hoi4ml_hoi4_api_t::set_meta_effect) && g->set_meta_effect) return true;
    auto* h = detail::host_ref();
    return detail::has_field(h, &hoi4ml_host_api_t::set_meta_effect) && h->set_meta_effect != nullptr;
}

inline bool set_meta_effect(const std::string& effect_name, float value) {
    auto* g = detail::hoi4_ref();
    if (detail::has_field(g, &hoi4ml_hoi4_api_t::set_meta_effect) && g->set_meta_effect) {
        return g->set_meta_effect(detail::host_ref(), effect_name.c_str(), value) != 0;
    }
    auto* h = detail::host_ref();
    return detail::has_field(h, &hoi4ml_host_api_t::set_meta_effect) && h->set_meta_effect &&
           h->set_meta_effect(effect_name.c_str(), value) != 0;
}

inline bool register_lifecycle_listener(const std::string& id, hoi4ml_lifecycle_fn fn, void* ud = nullptr) {
    auto* g = detail::hoi4_ref();
    return detail::has_field(g, &hoi4ml_hoi4_api_t::register_lifecycle_listener) && g->register_lifecycle_listener &&
           g->register_lifecycle_listener(detail::host_ref(), id.c_str(), fn, ud) != 0;
}

inline bool unregister_lifecycle_listener(const std::string& id) {
    auto* g = detail::hoi4_ref();
    return detail::has_field(g, &hoi4ml_hoi4_api_t::unregister_lifecycle_listener) && g->unregister_lifecycle_listener &&
           g->unregister_lifecycle_listener(detail::host_ref(), id.c_str()) != 0;
}

inline bool is_window_visible(const std::string& window_name) {
    auto* g = detail::hoi4_ref();
    return detail::has_field(g, &hoi4ml_hoi4_api_t::is_window_visible) && g->is_window_visible &&
           g->is_window_visible(detail::host_ref(), window_name.c_str()) != 0;
}

inline bool register_window_listener(const std::string& id, const std::string& pattern,
                                     hoi4ml_window_event_fn fn, void* ud = nullptr) {
    auto* g = detail::hoi4_ref();
    return detail::has_field(g, &hoi4ml_hoi4_api_t::register_window_listener) && g->register_window_listener &&
           g->register_window_listener(detail::host_ref(), id.c_str(), pattern.c_str(), fn, ud) != 0;
}

/* Tier B1–B8 wrappers */
inline bool game_date(hoi4ml_game_date_t& out_date) {
    out_date = hoi4ml_game_date_t{};
    out_date.struct_size = sizeof(out_date);
    auto* g = detail::hoi4_ref();
    return detail::has_field(g, &hoi4ml_hoi4_api_t::get_game_date) && g->get_game_date &&
           g->get_game_date(detail::host_ref(), &out_date) != 0;
}

inline int is_paused() {
    auto* g = detail::hoi4_ref();
    return (detail::has_field(g, &hoi4ml_hoi4_api_t::is_game_paused) && g->is_game_paused)
               ? g->is_game_paused(detail::host_ref()) : -1;
}

inline int game_speed() {
    auto* g = detail::hoi4_ref();
    return (detail::has_field(g, &hoi4ml_hoi4_api_t::get_game_speed) && g->get_game_speed)
               ? g->get_game_speed(detail::host_ref()) : 0;
}

inline bool set_paused(bool paused) {
    auto* g = detail::hoi4_ref();
    return detail::has_field(g, &hoi4ml_hoi4_api_t::set_game_paused) && g->set_game_paused &&
           g->set_game_paused(detail::host_ref(), paused ? 1 : 0) != 0;
}

inline bool set_speed(int speed_1_to_5) {
    auto* g = detail::hoi4_ref();
    return detail::has_field(g, &hoi4ml_hoi4_api_t::set_game_speed) && g->set_game_speed &&
           g->set_game_speed(detail::host_ref(), speed_1_to_5) != 0;
}

inline std::string player_tag() {
    auto* g = detail::hoi4_ref();
    if (!detail::has_field(g, &hoi4ml_hoi4_api_t::get_player_tag) || !g->get_player_tag) return {};
    char buf[16] = {};
    const size_t n = g->get_player_tag(detail::host_ref(), buf, sizeof(buf));
    return (n > 0) ? std::string(buf, n) : std::string{};
}

inline bool register_flag_listener(const std::string& id, int32_t scope_kind, const std::string& prefix,
                                   hoi4ml_flag_event_fn fn, void* ud = nullptr) {
    auto* g = detail::hoi4_ref();
    return detail::has_field(g, &hoi4ml_hoi4_api_t::register_flag_listener) && g->register_flag_listener &&
           g->register_flag_listener(detail::host_ref(), id.c_str(), scope_kind, prefix.c_str(), fn, ud) != 0;
}

inline bool register_dynamic_loc(const std::string& provider_id, const std::string& token_utf8,
                                 hoi4ml_dynamic_loc_fn fn, void* ud = nullptr) {
    auto* g = detail::hoi4_ref();
    return detail::has_field(g, &hoi4ml_hoi4_api_t::register_dynamic_loc_provider) && g->register_dynamic_loc_provider &&
           g->register_dynamic_loc_provider(detail::host_ref(), provider_id.c_str(), token_utf8.c_str(), fn, ud) != 0;
}

inline bool register_vfs_virtual_file(const std::string& rel_path, const void* data, size_t len, int priority = 0) {
    auto* g = detail::hoi4_ref();
    return detail::has_field(g, &hoi4ml_hoi4_api_t::register_vfs_virtual_file) && g->register_vfs_virtual_file &&
           g->register_vfs_virtual_file(detail::host_ref(), rel_path.c_str(), data, len, priority) != 0;
}

inline bool register_vfs_text_patcher(const std::string& patcher_id, const std::string& rel_path,
                                      int priority, hoi4ml_vfs_patch_fn fn, void* ud = nullptr) {
    auto* g = detail::hoi4_ref();
    return detail::has_field(g, &hoi4ml_hoi4_api_t::register_vfs_text_patcher) && g->register_vfs_text_patcher &&
           g->register_vfs_text_patcher(detail::host_ref(), patcher_id.c_str(), rel_path.c_str(), priority, fn, ud) != 0;
}

inline int32_t active_mapmode() {
    auto* g = detail::hoi4_ref();
    return (detail::has_field(g, &hoi4ml_hoi4_api_t::get_active_mapmode) && g->get_active_mapmode)
               ? g->get_active_mapmode(detail::host_ref()) : -1;
}

inline int play_audio_file(const std::string& path_or_rel, float volume = 1.0f, bool loop = false) {
    auto* g = detail::hoi4_ref();
    return (detail::has_field(g, &hoi4ml_hoi4_api_t::play_audio_file) && g->play_audio_file)
               ? g->play_audio_file(detail::host_ref(), path_or_rel.c_str(), volume, loop ? 1 : 0) : 0;
}

inline bool stop_audio(int channel_id = 0) {
    auto* g = detail::hoi4_ref();
    return detail::has_field(g, &hoi4ml_hoi4_api_t::stop_audio) && g->stop_audio &&
           g->stop_audio(detail::host_ref(), channel_id) != 0;
}

inline std::string current_music_track() {
    auto* g = detail::hoi4_ref();
    if (!detail::has_field(g, &hoi4ml_hoi4_api_t::get_current_music_track) || !g->get_current_music_track) return {};
    char buf[256] = {};
    const size_t n = g->get_current_music_track(detail::host_ref(), buf, sizeof(buf));
    return (n > 0) ? std::string(buf, n) : std::string{};
}

inline bool register_console_command(const std::string& cmd_name, const std::string& help_utf8,
                                     hoi4ml_console_cmd_fn fn, void* ud = nullptr) {
    auto* g = detail::hoi4_ref();
    return detail::has_field(g, &hoi4ml_hoi4_api_t::register_console_command) && g->register_console_command &&
           g->register_console_command(detail::host_ref(), cmd_name.c_str(), help_utf8.c_str(), fn, ud) != 0;
}

} // namespace hoi4

// ----------------------------------------------------------------------------
// 4. Cross-Plugin Event Bus (`pl::bus`)
// ----------------------------------------------------------------------------
namespace bus {

inline bool is_loaded(const std::string& id_or_ns) {
    auto* b = detail::bus_ref();
    return detail::has_field(b, &hoi4ml_bus_api_t::is_plugin_loaded) && b->is_plugin_loaded &&
           b->is_plugin_loaded(detail::host_ref(), id_or_ns.c_str()) != 0;
}

inline std::vector<hoi4ml_plugin_info_t> plugins() {
    std::vector<hoi4ml_plugin_info_t> out;
    auto* b = detail::bus_ref();
    if (!detail::has_field(b, &hoi4ml_bus_api_t::enumerate_plugins) || !b->enumerate_plugins) return out;
    b->enumerate_plugins(detail::host_ref(),
        [](const hoi4ml_plugin_info_t* info, void* ud) {
            if (info && ud) static_cast<std::vector<hoi4ml_plugin_info_t>*>(ud)->push_back(*info);
        }, &out);
    return out;
}

inline bool subscribe(const std::string& topic, hoi4ml_bus_event_fn fn, void* ud = nullptr) {
    auto* b = detail::bus_ref();
    return detail::has_field(b, &hoi4ml_bus_api_t::subscribe) && b->subscribe &&
           b->subscribe(detail::host_ref(), topic.c_str(), fn, ud) != 0;
}

inline bool unsubscribe(const std::string& topic, hoi4ml_bus_event_fn fn = nullptr) {
    auto* b = detail::bus_ref();
    return detail::has_field(b, &hoi4ml_bus_api_t::unsubscribe) && b->unsubscribe &&
           b->unsubscribe(detail::host_ref(), topic.c_str(), fn) != 0;
}

inline size_t emit(const std::string& topic, const std::string& payload = {}) {
    auto* b = detail::bus_ref();
    return (detail::has_field(b, &hoi4ml_bus_api_t::emit) && b->emit)
               ? b->emit(detail::host_ref(), topic.c_str(), payload.data(), payload.size()) : 0u;
}

} // namespace bus

} // namespace pl
