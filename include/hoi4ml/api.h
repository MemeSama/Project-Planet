#pragma once

/*
 * HOI4ML — Cross-Platform Native ModLoader Plugin ABI (v1)
 *
 * Generic, open-source C ABI for Hearts of Iron IV native plugins across:
 *   - Windows (x64, DX11)
 *   - macOS (x86_64 Rosetta 2 / future arm64, OpenGL)
 *   - Linux (x86_64 native OpenGL & Steam Proton)
 *
 * Strict policy boundary:
 *   - Zero DRM, SteamAPI, PDXSDK, DLC ownership, or anti-cheat/checksum bypass APIs.
 *   - Plugins interact cleanly through sandboxed data directories, script bridges,
 *     and rendering/UI extension hooks.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HOI4ML_ABI_VERSION 1u

/* HOI4 fixed-point conversion helpers (1.0 in HOI4 script == 1000 raw fixed units) */
#define HOI4ML_FIXED_SCALE          1000LL
#define HOI4ML_FIXED_FROM_INT(v)    ((int64_t)(v) * HOI4ML_FIXED_SCALE)
#define HOI4ML_FIXED_TO_INT(raw)    ((int64_t)(raw) / HOI4ML_FIXED_SCALE)
#define HOI4ML_FIXED_FROM_DOUBLE(d) ((int64_t)((d) * 1000.0))
#define HOI4ML_FIXED_TO_DOUBLE(raw) ((double)(raw) / 1000.0)

#if defined(_WIN32)
    #define HOI4ML_PLUGIN_EXPORT __declspec(dllexport)
#else
    #define HOI4ML_PLUGIN_EXPORT __attribute__((visibility("default")))
#endif

typedef enum hoi4ml_platform_t {
    HOI4ML_PLATFORM_WINDOWS = 1,
    HOI4ML_PLATFORM_MACOS   = 2,
    HOI4ML_PLATFORM_LINUX   = 3
} hoi4ml_platform_t;

typedef enum hoi4ml_gfx_backend_t {
    HOI4ML_GFX_UNKNOWN = 0,
    HOI4ML_GFX_DX11    = 1,
    HOI4ML_GFX_OPENGL  = 2,
    HOI4ML_GFX_DX9     = 3
} hoi4ml_gfx_backend_t;

typedef enum hoi4ml_capability_bits_t {
    HOI4ML_CAP_SCRIPT_BRIDGE  = 1ull << 0,  /* Phase 1: Bidirectional temp_var / var RPC */
    HOI4ML_CAP_PERF_ALLOC     = 1ull << 1,  /* Phase 1: mimalloc heap replacement */
    HOI4ML_CAP_WINDOW_CTRL    = 1ull << 2,  /* Phase 1: Safe OS window title/focus helpers */
    HOI4ML_CAP_VECTOR_FONT    = 1ull << 3,  /* Phase 2: FreeType vector font engine */
    HOI4ML_CAP_CK3_TOOLTIP    = 1ull << 4,  /* Phase 3: Core Jomini lockable multi-level nested tooltips */
    HOI4ML_CAP_META_SHADER    = 1ull << 5,  /* Phase 4: DX11/OpenGL post-processing shaders */
    HOI4ML_CAP_VFS_OVERLAY    = 1ull << 6,  /* B5: General memory VFS virtual files & chained text patchers */
    HOI4ML_CAP_WORLD_3D       = 1ull << 7,  /* v0.3: Native 3D DX11 passes, spherical globe & picking/icon hooks */
    HOI4ML_CAP_MAP_HUD        = 1ull << 8,  /* v0.3: Native minimap & mapmodes HUD anchor/visibility control */
    HOI4ML_CAP_GAME_CLOCK     = 1ull << 9,  /* B1: Live game date, pause/speed get/set, hourly/daily/monthly ticks */
    HOI4ML_CAP_PLAYER_TAG     = 1ull << 10, /* B2: Live 3-letter player country TAG & is_player resolution */
    HOI4ML_CAP_SCRIPT_FLAGS   = 1ull << 11, /* B3: Global & Country flag set/clear listeners */
    HOI4ML_CAP_SCRIPTABLE_LOC = 1ull << 12, /* B4: Dynamic scriptable loc token providers */
    HOI4ML_CAP_MAPMODE_EVENTS = 1ull << 13, /* B6: Active mapmode query & change events */
    HOI4ML_CAP_AUDIO_EXT      = 1ull << 14, /* B7: Custom .wav audio playback & native music track observer */
    HOI4ML_CAP_CONSOLE_EXT    = 1ull << 15, /* B8: Controlled single-player console command registration */
    HOI4ML_CAP_PLUGIN_BUS     = 1ull << 16  /* Cross-plugin namespaced pub-sub event bus & plugin roster */
} hoi4ml_capability_bits_t;

typedef enum hoi4ml_log_level_t {
    HOI4ML_LOG_DEBUG = 0,
    HOI4ML_LOG_INFO  = 1,
    HOI4ML_LOG_WARN  = 2,
    HOI4ML_LOG_ERROR = 3
} hoi4ml_log_level_t;

typedef struct hoi4ml_script_ctx_t hoi4ml_script_ctx_t;

struct hoi4ml_script_ctx_t {
    const char* var_name;       /* Null-terminated variable name written by HOI4 script */
    size_t      var_name_len;   /* Byte length of var_name */
    int64_t     fixed_value;    /* Raw fixed-point value written by HOI4 script (* 1000) */
    int         is_temp_var;    /* 1 = set_temp_variable, 0 = set_variable */
    void*       event_scope;    /* Opaque CEventScope* */
    void*       internal_vars;  /* Opaque CVariables* */

    /* Read another variable in the same CVariables container. Returns 0 if not found. */
    int64_t (*get_var)(const hoi4ml_script_ctx_t* ctx, const char* name, int* out_found);

    /* Write a variable (creating it if absent) in the same CVariables container. Returns 1 on success. */
    int (*set_var)(const hoi4ml_script_ctx_t* ctx, const char* name, int64_t fixed_value);
};

/* Script variable RPC callback. Return 1 if handled, 0 to pass through. */
typedef int (*hoi4ml_script_var_handler_fn)(const hoi4ml_script_ctx_t* ctx, void* user_data);

/* v0.3 Native 3D World / Globe / Map HUD structs & callbacks (guarded by struct_size) */
typedef struct hoi4ml_rect_t {
    float x;
    float y;
    float w;
    float h;
    int   visible;
} hoi4ml_rect_t;

typedef struct hoi4ml_world_info_t {
    uint32_t    struct_size;
    int         in_game;
    int         is_title_menu;
    uint32_t    screen_width;
    uint32_t    screen_height;
    float       gui_scale;
    float       map_width;
    float       map_height;
    float       cam_pos[3];
    float       cam_look_dir[3];
    float       day_night_sun_dir[4];
    float       view_proj[16];
    float       inv_view_proj[16];
    float       camera_max_height;
    float       camera_min_height;
    int         has_live_camera;
    const char* language;
    int         hoi4_popup_open;
    int         is_observer;            /* 1 = HOI4 Observer Mode (`observe` / no player country tag) */
} hoi4ml_world_info_t;

typedef struct hoi4ml_globe_config_t {
    uint32_t struct_size;
    int      enabled;
    int      always_spherical;
    float    sphere_radius;             /* 0.0f = auto map_width / (2*PI) */
    float    equator_ratio;             /* default 672.0f / 2048.0f */
    float    water_height;              /* default 9.5f */
    int      hide_earth_political;      /* 1 = strip political fill/borders on Earth */
    int      hide_earth_icons;          /* 1 = hide 2D CMapIcon / unit counters on Earth */
    int      suppress_earth_picking;    /* 1 = block Earth ground picking (e.g. in Space/Moon views) */
    float    desired_max_camera_height; /* > 0.0f raises NCamera::CAMERA_MAX_HEIGHT */
    int      enable_sky_backdrop_hook;  /* 1 = render SKY_BACKDROP passes beyond Earth limb */
} hoi4ml_globe_config_t;

typedef enum hoi4ml_dx11_stage_t {
    HOI4ML_DX11_STAGE_SKY_BACKDROP   = 0, /* Deep-space & visible celestial bodies behind Earth horizon */
    HOI4ML_DX11_STAGE_WORLD_OVERRIDE = 1, /* Full 3D scene (Solar System / Moon) rendered before HUD overlay */
    HOI4ML_DX11_STAGE_HUD_OVERLAY    = 2, /* Foreground HUD / tooltips rendered at Present (above HOI4 GUI) */
    HOI4ML_DX11_STAGE_PRE_GUI_HUD    = 3  /* Space/Moon map labels & HUD rendered BEFORE HOI4 2D GUI (below events/popups!) */
} hoi4ml_dx11_stage_t;

typedef struct hoi4ml_dx11_pass_ctx_t {
    uint32_t struct_size;
    void*    d3d11_device;
    void*    d3d11_context;
    void*    dxgi_swapchain;
    void*    hwnd;
    void*    backbuffer_rtv;
    void*    depth_dsv;
    void*    imgui_context;
    void*    imgui_font;
    uint32_t width;
    uint32_t height;
    float    delta_time;
    float    gui_scale;
} hoi4ml_dx11_pass_ctx_t;

typedef struct hoi4ml_input_event_t {
    uint32_t struct_size;
    uint32_t msg;
    uint64_t wparam;
    int64_t  lparam;
    float    mouse_x;
    float    mouse_y;
    int      wheel_delta;
} hoi4ml_input_event_t;

/* v0.3 Declarative Clausewitz .gui widget & .gfx sprite metadata */
typedef struct hoi4ml_gui_widget_info_t {
    uint32_t      struct_size;
    int           exists;
    hoi4ml_rect_t rect;
    float         font_px;
    float         scale;
    int           frame;
    int           always_transparent;
    char          sprite[128];
    char          text[128];
    char          tooltip_key[128];
    char          font[64];
} hoi4ml_gui_widget_info_t;

typedef struct hoi4ml_gfx_sprite_gpu_t {
    uint32_t struct_size;
    void*    srv;
    uint32_t width;
    uint32_t height;
    int      no_of_frames;
    int      is_cornered_tile;
    int      border_x;
    int      border_y;
} hoi4ml_gfx_sprite_gpu_t;

/* DLL-safe 2D HUD Canvas passed during HOI4ML_DX11_STAGE_HUD_OVERLAY (ABGR color format) */
typedef struct hoi4ml_hud_canvas_t {
    uint32_t struct_size;
    int (*draw_rect_filled)(float x, float y, float w, float h, uint32_t abgr, float rounding);
    int (*draw_rect_outline)(float x, float y, float w, float h, uint32_t abgr, float rounding, float thickness);
    int (*draw_line)(float x1, float y1, float x2, float y2, uint32_t abgr, float thickness);
    int (*draw_text)(float x, float y, float font_px, uint32_t abgr, const char* utf8_text, float max_w, int align_mode);
    int (*measure_text)(float font_px, const char* utf8_text, float* out_w, float* out_h);
    int (*draw_texture)(void* srv, float x, float y, float w, float h, float u0, float v0, float u1, float v1, uint32_t tint_abgr);
    int (*draw_gfx_sprite)(const char* sprite_name, float x, float y, float w, float h, float gui_scale, int frame_1based, uint32_t tint_abgr);
    int (*draw_ck3_tooltip)(float mouse_x, float mouse_y, const char* utf8_rich_text);
    int (*push_clip_rect)(float x, float y, float w, float h);
    int (*pop_clip_rect)(void);
} hoi4ml_hud_canvas_t;

typedef void (*hoi4ml_dx11_pass_fn)(const hoi4ml_dx11_pass_ctx_t* ctx, void* user_data);
/* Return 1 to consume input (prevent HOI4 from receiving it), 0 to pass through. */
typedef int (*hoi4ml_input_interceptor_fn)(const hoi4ml_input_event_t* ev, void* user_data);

/* Forward declarations for v0.4 explicit-host-handle modular sub-API tables (ABI v1 compatible) */
typedef struct hoi4ml_host_api_t hoi4ml_host_api_t;
typedef struct hoi4ml_country_info_t hoi4ml_country_info_t;
typedef struct hoi4ml_tooltip_api_t hoi4ml_tooltip_api_t;
typedef struct hoi4ml_font_api_t hoi4ml_font_api_t;
typedef struct hoi4ml_hoi4_api_t hoi4ml_hoi4_api_t;
typedef struct hoi4ml_bus_api_t hoi4ml_bus_api_t;

typedef struct hoi4ml_host_api_t {
    uint32_t             abi_version;
    uint32_t             struct_size;
    hoi4ml_platform_t    platform;
    hoi4ml_gfx_backend_t gfx_backend;
    uint64_t             capabilities;
    const char*          loader_version;
    const char*          game_version;

    /* Structured logging into hoi4ml.log */
    void (*log)(hoi4ml_log_level_t level, const char* plugin_id, const char* message);

    /* Register / unregister a script variable prefix handler (e.g. "nbt_"). Returns 1 on success. */
    int (*register_script_prefix)(const char* prefix, hoi4ml_script_var_handler_fn fn, void* user_data);
    int (*unregister_script_prefix)(const char* prefix);

    /* Sandboxed persistent data directory for a plugin (created automatically). Returns byte len or 0. */
    size_t (*get_plugin_data_dir)(const char* plugin_id, char* out_utf8_buf, size_t buf_size);

    /* Safe OS window title override (UTF-8). Returns 1 if applied. */
    int (*set_window_title)(const char* utf8_title);

    /* Read string from hoi4ml.ini. Returns byte len written. */
    size_t (*get_config_string)(const char* section, const char* key, const char* default_val,
                                char* out_utf8_buf, size_t buf_size);

    /* Phase 2: Register a vector font override rule (exact name or wildcard "*"). Returns 1 on success. */
    int (*register_vector_font_rule)(const char* font_pattern, const char* ttf_utf8_path,
                                     float pixel_size, float outline_px, float supersample);

    /* Phase 3: Load a CK3-style concept dictionary JSON file (for §t...§! auto-linking). Returns loaded count or -1. */
    int (*register_tooltip_concepts_file)(const char* utf8_json_path);

    /* Phase 4: Set a DX11/OpenGL meta post-processing effect uniform (e.g. "blood_twilight", "ink_wash", "glitch"). */
    int (*set_meta_effect)(const char* effect_name, float value);

    /* Phase 4: Register a dynamic localisation text replacement rule (exact key/substring -> UTF-8 text). */
    int (*set_loc_override)(const char* match_utf8, const char* replacement_utf8);

    /* v0.2 ABI-compatible extensions (guarded by struct_size; HOI4ML_ABI_VERSION remains 1u) */
    const char*          plugin_root_dir;
    int                  is_debug_mode;

    /* Opt-in CK3-style lockable nested tooltip engine (OFF by default in HML core; plugin-owned).
     * Pass 1 to enable while this plugin is active, 0 to release. Returns 1 if active, 0 otherwise. */
    int (*set_ck3_tooltip_enabled)(int enabled);

    /* Opt-in FreeType vector font engine (OFF by default in HML core; plugin-owned).
     * Pass 1 to enable while this plugin is active, 0 to release. Returns 1 if active, 0 otherwise. */
    int (*set_vector_fonts_enabled)(int enabled);

    /* Opt-in DX11/OpenGL meta post-processing shader pipeline (OFF by default in HML core; plugin-owned).
     * Pass 1 to enable while this plugin is active, 0 to release. Returns 1 if active, 0 otherwise. */
    int (*set_meta_postprocess_enabled)(int enabled);

    /* v0.3 ABI-compatible extensions (guarded by struct_size; HOI4ML_ABI_VERSION remains 1u) */
    int (*get_game_world_info)(hoi4ml_world_info_t* out_info);
    int (*set_earth_globe_config)(const hoi4ml_globe_config_t* cfg);
    int (*register_dx11_pass)(const char* pass_id,
                              hoi4ml_dx11_stage_t stage,
                              int priority,
                              hoi4ml_dx11_pass_fn fn,
                              void* user_data);
    int (*unregister_dx11_pass)(const char* pass_id);
    int (*register_input_interceptor)(const char* id,
                                      int priority,
                                      hoi4ml_input_interceptor_fn fn,
                                      void* user_data);
    int (*unregister_input_interceptor)(const char* id);
    int (*set_vanilla_minimap_visible)(int visible);
    int (*get_vanilla_minimap_rect)(hoi4ml_rect_t* out_rect);
    int (*get_mapmodes_anchor_rect)(hoi4ml_rect_t* out_rect);
    int (*play_ui_sound)(const char* sound_name);
    size_t (*resolve_loc_key)(const char* key_utf8, char* out_utf8_buf, size_t buf_size);

    /* v0.3 Declarative Clausewitz .gui/.gfx & DLL-safe 2D HUD Canvas extensions */
    int (*resolve_gui_widget)(const char* gui_rel_path,
                              const char* window_name,
                              const char* widget_name,
                              float viewport_w,
                              float viewport_h,
                              float gui_scale,
                              hoi4ml_gui_widget_info_t* out_info);
    int (*get_gfx_sprite_gpu)(const char* sprite_name, hoi4ml_gfx_sprite_gpu_t* out_sprite);
    const hoi4ml_hud_canvas_t* (*get_hud_canvas)(void);

    /* v0.3.1 Per-Save .hoi4 Campaign Persistence extensions (guarded by struct_size; ABI remains 1u).
     * event_type: 0=NEW_CAMPAIGN (reset to defaults), 1=LOAD_SAVE (restore payload or reset if empty),
     *             2=SAVE_GAME (invoke write_fn to embed plugin UTF-8/JSON state directly inside the .hoi4 save!). */
    int (*register_save_handler)(const char* handler_id,
                                 void (*fn)(int event_type,
                                            const char* save_path_utf8,
                                            const char* loaded_payload_utf8,
                                            size_t loaded_payload_len,
                                            void (*write_fn)(void* writer_ctx, const char* payload_utf8, size_t payload_len),
                                            void* writer_ctx,
                                            void* user_data),
                                 void* user_data);
    int (*unregister_save_handler)(const char* handler_id);

    /* v0.3.2 Active Game/Mod Country Roster & Paradox VFS Resolution (guarded by struct_size; ABI remains 1u).
     * Allows plugins (e.g. Project Planet) to use active mod country TAGs/colors/localized names and load
     * mod-overridable data files (e.g. planets/moon/map/provinces.bmp, definition.csv, history/states/*.txt). */
    size_t (*enumerate_countries)(struct hoi4ml_country_info_t* out_buf, size_t max_count);
    size_t (*resolve_vfs_file)(const char* rel_path_utf8, char* out_utf8_buf, size_t buf_size);
    size_t (*enumerate_vfs_dir)(const char* rel_dir_utf8,
                                const char* ext_filter_utf8,
                                void (*cb)(const char* abs_path_utf8, const char* rel_name_utf8, void* user_data),
                                void* user_data);

    /* v0.4 Phase 1 Plugin Identity & Open Modular Sub-APIs (guarded by struct_size; ABI remains 1u) */
    const char* plugin_id;        /* Canonical plugin id from descriptor.plg, e.g. "nbt.flagship" */
    const char* plugin_namespace; /* Validated canonical namespace, e.g. "nbt", "planet", "pl_fonts" */
    const hoi4ml_tooltip_api_t* (*get_tooltip_api)(void);
    const hoi4ml_font_api_t*    (*get_font_api)(void);
    const hoi4ml_hoi4_api_t*    (*get_hoi4_api)(void);
    const hoi4ml_bus_api_t*     (*get_bus_api)(void);
} hoi4ml_host_api_t;

typedef struct hoi4ml_country_info_t {
    uint32_t struct_size;
    char     tag[8];           /* Null-terminated 3-letter uppercase TAG, e.g. "GER", "MIN", "OMO" */
    uint32_t color_abgr;       /* 0xAABBGGRR exact HOI4/Mod map color */
    char     name_utf8[128];   /* Active-language localized country name from active game/mod */
    int      is_player;        /* 1 if currently played country (0 if unknown or observer) */
    int      has_history;      /* 1 if defined in history/countries/ (exists on starting map) */
} hoi4ml_country_info_t;

/* ============================================================================
 * v0.4 Phase 1 Open Modular C ABI v1 Sub-Tables
 * Every function accepts `const hoi4ml_host_api_t* host` as its first argument
 * so plugin ownership & namespace attribution stay 100% thread-safe.
 * ============================================================================ */

/* --- 1. Tooltip Open API (hoi4ml_tooltip_api_t) --- */

typedef enum hoi4ml_tooltip_source_t {
    HOI4ML_TOOLTIP_SRC_PLUGIN_HUD     = 0,
    HOI4ML_TOOLTIP_SRC_PLUGIN_OVERLAY = 1
} hoi4ml_tooltip_source_t;

typedef enum hoi4ml_chart_format_t {
    HOI4ML_CHART_FMT_AUTO       = 0,
    HOI4ML_CHART_FMT_INTEGER    = 1,
    HOI4ML_CHART_FMT_PERCENT    = 2,
    HOI4ML_CHART_FMT_COMPACT_KM = 3,
    HOI4ML_CHART_FMT_DECIMAL_2  = 4
} hoi4ml_chart_format_t;

typedef struct hoi4ml_tooltip_state_t {
    uint32_t struct_size;
    int      visible;
    int      locked;
    int32_t  stack_depth;
    int32_t  root_owner;       /* 0=NativeGame, 1=PluginHud, 2=PluginOverlay */
    char     root_text[512];   /* Truncated UTF-8 preview of active Level-0 tooltip */
} hoi4ml_tooltip_state_t;

typedef struct hoi4ml_tooltip_concept_desc_t {
    uint32_t    struct_size;
    const char* id;            /* Auto-qualified to <ns>:<id> unless already containing ':' */
    const char* title_utf8;
    const char* subtitle_utf8;
    const char* body_utf8;
    const char* category_utf8;
    const char* icon_sprite;
    const char* aliases_csv;   /* Optional comma-separated aliases for auto-linking */
    int         style;         /* 0=Mechanic (cyan link / brown card), 1=LoreEntity (white link / slate card) */
    int         auto_link;     /* 1 to auto-link occurrences in plain tooltip text */
} hoi4ml_tooltip_concept_desc_t;

typedef struct hoi4ml_tooltip_chart_t {
    uint32_t              struct_size;
    const char*           title_utf8;
    const double*         values;
    size_t                value_count;
    const char*           start_label_utf8;
    const char*           now_label_utf8;
    hoi4ml_chart_format_t format_mode;
    int                   auto_y_bounds;   /* 1=auto min/max from values, 0=use y_min/y_max */
    double                y_min;
    double                y_max;
    uint32_t              line_color_abgr; /* 0 = default Vic3 gold */
    float                 height_px;       /* 0.0f = default 92px */
} hoi4ml_tooltip_chart_t;

typedef struct hoi4ml_tooltip_decorator_ctx_t {
    uint32_t    struct_size;
    int32_t     root_owner;      /* 0=NativeGame, 1=PluginHud, 2=PluginOverlay */
    int32_t     level;
    int         is_locked;
    const char* active_language;
    const char* raw_text;
    const char* concept_id;
    void*       internal_ctx;

    int (*set_text)(struct hoi4ml_tooltip_decorator_ctx_t* ctx, const char* utf8_text);
    int (*prepend_text)(struct hoi4ml_tooltip_decorator_ctx_t* ctx, const char* utf8_text);
    int (*append_text)(struct hoi4ml_tooltip_decorator_ctx_t* ctx, const char* utf8_text);
    int (*add_trend_chart)(struct hoi4ml_tooltip_decorator_ctx_t* ctx, const hoi4ml_tooltip_chart_t* chart);
} hoi4ml_tooltip_decorator_ctx_t;

typedef void (*hoi4ml_tooltip_decorator_fn)(hoi4ml_tooltip_decorator_ctx_t* ctx, void* user_data);

struct hoi4ml_tooltip_api_t {
    uint32_t struct_size;
    int (*submit_tooltip)(const hoi4ml_host_api_t* host, int source, const char* utf8_rich_text, float mx, float my);
    int (*clear_tooltip)(const hoi4ml_host_api_t* host, int source);
    int (*dismiss_all)(const hoi4ml_host_api_t* host);
    int (*get_state)(const hoi4ml_host_api_t* host, hoi4ml_tooltip_state_t* out_state);

    int (*register_concepts_file)(const hoi4ml_host_api_t* host, const char* utf8_path);
    int (*register_concepts_dir)(const hoi4ml_host_api_t* host, const char* utf8_dir);
    int (*register_concept)(const hoi4ml_host_api_t* host, const hoi4ml_tooltip_concept_desc_t* desc);
    int (*unregister_concept)(const hoi4ml_host_api_t* host, const char* concept_id);

    int (*register_skin_dir)(const hoi4ml_host_api_t* host, const char* skin_id, const char* dir_utf8, int priority);
    int (*unregister_skin)(const hoi4ml_host_api_t* host, const char* skin_id);
    int (*set_color_code)(const hoi4ml_host_api_t* host, char code, uint32_t abgr);
    int (*set_loc_override)(const hoi4ml_host_api_t* host, const char* match_utf8, const char* replacement_utf8);
    int (*clear_loc_overrides)(const hoi4ml_host_api_t* host);

    int (*register_decorator)(const hoi4ml_host_api_t* host,
                              const char* decorator_id,
                              int priority,
                              hoi4ml_tooltip_decorator_fn fn,
                              void* user_data);
    int (*unregister_decorator)(const hoi4ml_host_api_t* host, const char* decorator_id);
};

/* --- 2. Font & Text Layout Open API (hoi4ml_font_api_t) --- */

struct hoi4ml_font_api_t {
    uint32_t struct_size;
    int (*is_vector_fonts_active)(const hoi4ml_host_api_t* host);
    int (*set_vector_fonts_enabled)(const hoi4ml_host_api_t* host, int enabled);
    int (*register_rule)(const hoi4ml_host_api_t* host,
                         const char* font_pattern,
                         const char* ttf_utf8_path,
                         float pixel_size,
                         float outline_px,
                         float supersample);
    int (*load_rules_ini)(const hoi4ml_host_api_t* host, const char* ini_utf8_path);
    int (*clear_my_rules)(const hoi4ml_host_api_t* host);
    int (*measure_text)(const hoi4ml_host_api_t* host,
                        const char* gui_font_name,
                        float phys_px,
                        const char* utf8_text,
                        float* out_w,
                        float* out_h);
};

/* --- 3. HOI4 Engine & Data Open API (hoi4ml_hoi4_api_t — Full Tier A + Tier B) --- */

typedef enum hoi4ml_lifecycle_event_t {
    HOI4ML_EVENT_INGAME_ENTER       = 1,
    HOI4ML_EVENT_INGAME_EXIT        = 2,
    HOI4ML_EVENT_OBSERVER_CHANGED   = 3,
    HOI4ML_EVENT_POPUP_CHANGED      = 4,
    HOI4ML_EVENT_LANGUAGE_CHANGED   = 5,
    HOI4ML_EVENT_FRAME_TICK         = 6,
    HOI4ML_EVENT_HOURLY_TICK        = 7,
    HOI4ML_EVENT_DAILY_TICK         = 8,
    HOI4ML_EVENT_MONTHLY_TICK       = 9,
    HOI4ML_EVENT_PAUSE_CHANGED      = 10,
    HOI4ML_EVENT_SPEED_CHANGED      = 11,
    HOI4ML_EVENT_PLAYER_TAG_CHANGED = 12,
    HOI4ML_EVENT_MAPMODE_CHANGED    = 13,
    HOI4ML_EVENT_MUSIC_CHANGED      = 14
} hoi4ml_lifecycle_event_t;

typedef enum hoi4ml_window_event_t {
    HOI4ML_WINDOW_CREATED   = 0,
    HOI4ML_WINDOW_SHOWN     = 1,
    HOI4ML_WINDOW_HIDDEN    = 2,
    HOI4ML_WINDOW_DESTROYED = 3
} hoi4ml_window_event_t;

typedef struct hoi4ml_mod_info_t {
    uint32_t struct_size;
    int32_t  load_order;
    char     descriptor_rel[256];
    char     name_utf8[256];
    char     root_dir_utf8[512];
} hoi4ml_mod_info_t;

typedef struct hoi4ml_country_profile_t {
    uint32_t struct_size;
    char     tag[8];
    char     cosmetic_tag[64];
    char     capital_state_id[32];
    char     ruling_party[64];
    char     overlord_tag[8];
    char     autonomy_state[64];
    char     leader_char_id[128];
    int32_t  research_slots;
    int32_t  starting_idea_count;
} hoi4ml_country_profile_t;

typedef struct hoi4ml_national_spirit_info_t {
    uint32_t struct_size;
    char     id[128];
    char     name_key[128];
    char     desc_key[128];
    char     picture[128];
    int      is_dynamic_modifier;
    int      is_state_modifier;
    int32_t  modifier_count;
} hoi4ml_national_spirit_info_t;

typedef struct hoi4ml_sprite_meta_t {
    uint32_t struct_size;
    char     name[128];
    char     rel_texture_path[256];
    char     resolved_path_utf8[512];
    int32_t  no_of_frames;
    int      is_cornered_tile;
    int32_t  border_x;
    int32_t  border_y;
    int32_t  default_w;
    int32_t  default_h;
} hoi4ml_sprite_meta_t;

typedef struct hoi4ml_game_date_t {
    uint32_t struct_size;
    int32_t  year;
    int32_t  month;
    int32_t  day;
    int32_t  hour;       /* 1..24 */
    int32_t  raw_hours;
    int      is_paused;
    int32_t  game_speed; /* 1..5 (0 if unavailable) */
} hoi4ml_game_date_t;

typedef void (*hoi4ml_lifecycle_fn)(int32_t event_kind, int64_t int_arg, const char* str_arg_utf8, void* user_data);
typedef void (*hoi4ml_window_event_fn)(int32_t event_kind, const char* window_name, void* user_data);
typedef void (*hoi4ml_flag_event_fn)(int32_t scope_kind, int32_t is_set, const char* flag_name, const char* country_tag, void* user_data);
typedef size_t (*hoi4ml_dynamic_loc_fn)(const char* token_utf8, const char* active_lang, const char* player_tag, char* out_buf, size_t buf_size, void* user_data);
typedef int (*hoi4ml_vfs_patch_fn)(const char* rel_path_utf8,
                                   const char* input_utf8,
                                   size_t input_len,
                                   void (*write_fn)(void* writer_ctx, const char* out_utf8, size_t out_len),
                                   void* writer_ctx,
                                   void* user_data);
typedef int (*hoi4ml_console_cmd_fn)(const char* cmd_name,
                                     const char* const* argv,
                                     int32_t argc,
                                     void (*write_fn)(void* writer_ctx, const char* out_utf8, size_t out_len),
                                     void* writer_ctx,
                                     void* user_data);
typedef void (*hoi4ml_save_handler_fn)(int event_type,
                                       const char* save_path_utf8,
                                       const char* loaded_payload_utf8,
                                       size_t loaded_payload_len,
                                       void (*write_fn)(void* writer_ctx, const char* payload_utf8, size_t payload_len),
                                       void* writer_ctx,
                                       void* user_data);

struct hoi4ml_hoi4_api_t {
    uint32_t struct_size;

    /* Tier A: World, Camera & 3D <-> 2D Coordinate Projection */
    int (*get_world_info)(const hoi4ml_host_api_t* host, hoi4ml_world_info_t* out_info);
    int (*is_in_game)(const hoi4ml_host_api_t* host);
    int (*is_title_menu)(const hoi4ml_host_api_t* host);
    int (*is_observer_mode)(const hoi4ml_host_api_t* host);
    int (*is_pause_menu_open)(const hoi4ml_host_api_t* host);
    int (*is_gui_debug_mode)(const hoi4ml_host_api_t* host);
    int (*has_capability)(const hoi4ml_host_api_t* host, uint64_t cap_bit);
    int (*get_real_cursor_pos)(const hoi4ml_host_api_t* host, float* out_x, float* out_y);
    int (*world_to_screen)(const hoi4ml_host_api_t* host, float wx, float wy, float wz, float* out_sx, float* out_sy, float* out_ndc_z);
    int (*screen_to_world)(const hoi4ml_host_api_t* host, float sx, float sy, float* out_wx, float* out_wy, float* out_wz);
    int (*set_camera_height_limits)(const hoi4ml_host_api_t* host, float min_h, float max_h);
    int (*reset_camera_height_limits)(const hoi4ml_host_api_t* host);

    /* Tier A: Base Game + Active Mod Indexed Data & VFS */
    size_t (*get_active_language)(const hoi4ml_host_api_t* host, char* out_buf, size_t buf_size);
    size_t (*get_game_dir)(const hoi4ml_host_api_t* host, char* out_buf, size_t buf_size);
    size_t (*get_user_data_dir)(const hoi4ml_host_api_t* host, char* out_buf, size_t buf_size);
    size_t (*enumerate_enabled_mods)(const hoi4ml_host_api_t* host, void (*cb)(const hoi4ml_mod_info_t* info, void* user_data), void* user_data);
    size_t (*enumerate_countries)(const hoi4ml_host_api_t* host, hoi4ml_country_info_t* out_buf, size_t max_count);
    int    (*get_country_info)(const hoi4ml_host_api_t* host, const char* tag, hoi4ml_country_info_t* out_info);
    int    (*get_country_profile)(const hoi4ml_host_api_t* host, const char* tag, hoi4ml_country_profile_t* out_profile);
    size_t (*enumerate_country_starting_ideas)(const hoi4ml_host_api_t* host, const char* tag, void (*cb)(const char* idea_id, void* user_data), void* user_data);
    size_t (*enumerate_national_spirits)(const hoi4ml_host_api_t* host, void (*cb)(const hoi4ml_national_spirit_info_t* info, void* user_data), void* user_data);
    int    (*get_national_spirit)(const hoi4ml_host_api_t* host, const char* spirit_id, hoi4ml_national_spirit_info_t* out_info,
                                  void (*mod_cb)(const char* key, const char* val, void* user_data), void* user_data);
    size_t (*find_character_name_key)(const hoi4ml_host_api_t* host, const char* char_id, char* out_buf, size_t buf_size);
    size_t (*enumerate_advisor_traits)(const hoi4ml_host_api_t* host, const char* char_display_name, void (*cb)(const char* trait_name, void* user_data), void* user_data);
    size_t (*resolve_flag_path)(const hoi4ml_host_api_t* host, const char* tag, char* out_buf, size_t buf_size);
    int    (*get_sprite_info)(const hoi4ml_host_api_t* host, const char* sprite_name, hoi4ml_sprite_meta_t* out_meta);
    int    (*get_gfx_sprite_gpu)(const hoi4ml_host_api_t* host, const char* sprite_name, hoi4ml_gfx_sprite_gpu_t* out_sprite);
    int    (*get_text_color)(const hoi4ml_host_api_t* host, char code, uint32_t* out_abgr);
    int    (*get_bitmap_font_color)(const hoi4ml_host_api_t* host, const char* font_name, uint32_t* out_abgr);
    size_t (*resolve_vfs_file)(const hoi4ml_host_api_t* host, const char* rel_path_utf8, char* out_buf, size_t buf_size);
    size_t (*enumerate_vfs_dir)(const hoi4ml_host_api_t* host, const char* rel_dir_utf8, const char* ext_filter_utf8,
                                void (*cb)(const char* abs_path_utf8, const char* rel_name_utf8, void* user_data), void* user_data);
    size_t (*resolve_loc_key)(const hoi4ml_host_api_t* host, const char* key_utf8, char* out_buf, size_t buf_size);
    size_t (*resolve_loc_key_for_lang)(const hoi4ml_host_api_t* host, const char* key_utf8, const char* lang_utf8, char* out_buf, size_t buf_size);

    /* Tier A: Native CContainerWindow Observation & Lifecycle Events */
    int    (*is_window_visible)(const hoi4ml_host_api_t* host, const char* window_name);
    size_t (*enumerate_visible_windows)(const hoi4ml_host_api_t* host, void (*cb)(const char* window_name, void* user_data), void* user_data);
    int    (*register_window_listener)(const hoi4ml_host_api_t* host, const char* listener_id, const char* name_pattern, hoi4ml_window_event_fn fn, void* user_data);
    int    (*unregister_window_listener)(const hoi4ml_host_api_t* host, const char* listener_id);
    int    (*register_lifecycle_listener)(const hoi4ml_host_api_t* host, const char* listener_id, hoi4ml_lifecycle_fn fn, void* user_data);
    int    (*unregister_lifecycle_listener)(const hoi4ml_host_api_t* host, const char* listener_id);

    /* Tier A: Script Bridge, Save Persistence, Audio, Window, Meta Shaders, HUD & 3D */
    int    (*register_script_prefix)(const hoi4ml_host_api_t* host, const char* prefix, hoi4ml_script_var_handler_fn fn, void* user_data);
    int    (*unregister_script_prefix)(const hoi4ml_host_api_t* host, const char* prefix);
    int    (*register_save_handler)(const hoi4ml_host_api_t* host, const char* handler_id, hoi4ml_save_handler_fn fn, void* user_data);
    int    (*unregister_save_handler)(const hoi4ml_host_api_t* host, const char* handler_id);
    int    (*set_window_title)(const hoi4ml_host_api_t* host, const char* utf8_title);
    int    (*play_ui_sound)(const hoi4ml_host_api_t* host, const char* sound_name);
    int    (*set_meta_postprocess_enabled)(const hoi4ml_host_api_t* host, int enabled);
    int    (*set_meta_effect)(const hoi4ml_host_api_t* host, const char* effect_name, float value);
    int    (*set_earth_globe_config)(const hoi4ml_host_api_t* host, const hoi4ml_globe_config_t* cfg);
    int    (*set_vanilla_minimap_visible)(const hoi4ml_host_api_t* host, int visible);
    int    (*get_vanilla_minimap_rect)(const hoi4ml_host_api_t* host, hoi4ml_rect_t* out_rect);
    int    (*get_mapmodes_anchor_rect)(const hoi4ml_host_api_t* host, hoi4ml_rect_t* out_rect);
    int    (*resolve_gui_widget)(const hoi4ml_host_api_t* host, const char* gui_rel_path, const char* window_name,
                                 const char* widget_name, float viewport_w, float viewport_h, float gui_scale,
                                 hoi4ml_gui_widget_info_t* out_info);
    const hoi4ml_hud_canvas_t* (*get_hud_canvas)(const hoi4ml_host_api_t* host);
    int    (*register_dx11_pass)(const hoi4ml_host_api_t* host, const char* pass_id, hoi4ml_dx11_stage_t stage,
                                 int priority, hoi4ml_dx11_pass_fn fn, void* user_data);
    int    (*unregister_dx11_pass)(const hoi4ml_host_api_t* host, const char* pass_id);
    int    (*register_input_interceptor)(const hoi4ml_host_api_t* host, const char* id, int priority,
                                         hoi4ml_input_interceptor_fn fn, void* user_data);
    int    (*unregister_input_interceptor)(const hoi4ml_host_api_t* host, const char* id);

    /* Tier B1: Game Clock, Date, Pause & Speed */
    int    (*get_game_date)(const hoi4ml_host_api_t* host, hoi4ml_game_date_t* out_date);
    int    (*is_game_paused)(const hoi4ml_host_api_t* host);
    int    (*get_game_speed)(const hoi4ml_host_api_t* host);
    int    (*set_game_paused)(const hoi4ml_host_api_t* host, int paused);
    int    (*set_game_speed)(const hoi4ml_host_api_t* host, int speed_1_to_5);

    /* Tier B2: Live 3-Letter Player Country TAG */
    size_t (*get_player_tag)(const hoi4ml_host_api_t* host, char* out_buf, size_t buf_size);

    /* Tier B3: Global & Country Script Flag Listeners (scope_kind: 0=global, 1=country, -1=both) */
    int    (*register_flag_listener)(const hoi4ml_host_api_t* host, const char* listener_id, int32_t scope_kind,
                                     const char* prefix, hoi4ml_flag_event_fn fn, void* user_data);
    int    (*unregister_flag_listener)(const hoi4ml_host_api_t* host, const char* listener_id);

    /* Tier B4: Dynamic Scriptable Localisation Providers */
    int    (*register_dynamic_loc_provider)(const hoi4ml_host_api_t* host, const char* provider_id,
                                            const char* token_utf8, hoi4ml_dynamic_loc_fn fn, void* user_data);
    int    (*unregister_dynamic_loc_provider)(const hoi4ml_host_api_t* host, const char* provider_id);

    /* Tier B5: General Memory VFS Virtual Files & Chained Text Patchers */
    int    (*register_vfs_virtual_file)(const hoi4ml_host_api_t* host, const char* rel_path_utf8,
                                        const void* data, size_t len, int priority);
    int    (*unregister_vfs_virtual_file)(const hoi4ml_host_api_t* host, const char* rel_path_utf8);
    int    (*register_vfs_text_patcher)(const hoi4ml_host_api_t* host, const char* patcher_id,
                                        const char* rel_path_utf8, int priority, hoi4ml_vfs_patch_fn fn, void* user_data);
    int    (*unregister_vfs_text_patcher)(const hoi4ml_host_api_t* host, const char* patcher_id);

    /* Tier B6: Native Mapmode Observation */
    int32_t (*get_active_mapmode)(const hoi4ml_host_api_t* host);

    /* Tier B7: Custom Audio Playback & Native Music Track Observer */
    int    (*play_audio_file)(const hoi4ml_host_api_t* host, const char* path_or_rel_utf8, float volume, int loop);
    int    (*stop_audio)(const hoi4ml_host_api_t* host, int channel_id);
    size_t (*get_current_music_track)(const hoi4ml_host_api_t* host, char* out_buf, size_t buf_size);

    /* Tier B8: Controlled Single-Player Console Command Registration (never bypasses Ironman/MP!) */
    int    (*register_console_command)(const hoi4ml_host_api_t* host, const char* cmd_name,
                                       const char* help_utf8, hoi4ml_console_cmd_fn fn, void* user_data);
    int    (*unregister_console_command)(const hoi4ml_host_api_t* host, const char* cmd_name);
};

/* --- 4. Cross-Plugin Event Bus & Roster API (hoi4ml_bus_api_t) --- */

typedef struct hoi4ml_plugin_info_t {
    uint32_t struct_size;
    char     id[128];
    char     namespace_id[64];
    char     version[64];
    char     runtime[32];
    int32_t  load_order;
    int      active;
} hoi4ml_plugin_info_t;

typedef void (*hoi4ml_bus_event_fn)(const char* topic, const char* payload_utf8, size_t payload_len, void* user_data);

struct hoi4ml_bus_api_t {
    uint32_t struct_size;
    int    (*is_plugin_loaded)(const hoi4ml_host_api_t* host, const char* id_or_namespace);
    size_t (*enumerate_plugins)(const hoi4ml_host_api_t* host, void (*cb)(const hoi4ml_plugin_info_t* info, void* user_data), void* user_data);
    int    (*subscribe)(const hoi4ml_host_api_t* host, const char* topic, hoi4ml_bus_event_fn fn, void* user_data);
    int    (*unsubscribe)(const hoi4ml_host_api_t* host, const char* topic, hoi4ml_bus_event_fn fn);
    size_t (*emit)(const hoi4ml_host_api_t* host, const char* topic, const char* payload_utf8, size_t payload_len);
};

typedef struct hoi4ml_plugin_meta_t {
    uint32_t    abi_version;
    const char* id;            /* Reverse-DNS or short slug, e.g. "nbt.flagship" */
    const char* display_name;
    const char* version;
    const char* author;
    const char* description;
} hoi4ml_plugin_meta_t;

/* Required plugin C exports: */
typedef const hoi4ml_plugin_meta_t* (*hoi4ml_plugin_describe_fn)(void);
typedef int (*hoi4ml_plugin_init_fn)(const hoi4ml_host_api_t* host);
typedef void (*hoi4ml_plugin_shutdown_fn)(void);

#ifdef __cplusplus
}
#endif
