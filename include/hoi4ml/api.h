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
    HOI4ML_CAP_SCRIPT_BRIDGE = 1ull << 0,  /* Phase 1: Bidirectional temp_var / var RPC */
    HOI4ML_CAP_PERF_ALLOC    = 1ull << 1,  /* Phase 1: mimalloc heap replacement */
    HOI4ML_CAP_WINDOW_CTRL   = 1ull << 2,  /* Phase 1: Safe OS window title/focus helpers */
    HOI4ML_CAP_VECTOR_FONT   = 1ull << 3,  /* Phase 2: FreeType + HarfBuzz vector font engine */
    HOI4ML_CAP_CK3_TOOLTIP   = 1ull << 4,  /* Phase 3: Lockable multi-level nested tooltips */
    HOI4ML_CAP_META_SHADER   = 1ull << 5,  /* Phase 4: DX11/OpenGL post-processing shaders */
    HOI4ML_CAP_VFS_OVERLAY   = 1ull << 6,  /* Phase 2+: ModLoader-only virtual asset overlay */
    HOI4ML_CAP_WORLD_3D      = 1ull << 7,  /* v0.3: Native 3D DX11 passes, spherical globe pipeline & picking/icon hooks */
    HOI4ML_CAP_MAP_HUD       = 1ull << 8   /* v0.3: Native minimap & mapmodes HUD anchor/visibility control */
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
    HOI4ML_DX11_STAGE_HUD_OVERLAY    = 2  /* HUD panels, lunar minimap & space mode button (below CK3 Tooltips) */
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

    /* v0.3.2 Active Game/Mod Country Roster & Paradox VFS Resolution (guarded by struct_size; ABI remains 1u). */
    size_t (*enumerate_countries)(struct hoi4ml_country_info_t* out_buf, size_t max_count);
    size_t (*resolve_vfs_file)(const char* rel_path_utf8, char* out_utf8_buf, size_t buf_size);
    size_t (*enumerate_vfs_dir)(const char* rel_dir_utf8,
                                const char* ext_filter_utf8,
                                void (*cb)(const char* abs_path_utf8, const char* rel_name_utf8, void* user_data),
                                void* user_data);
} hoi4ml_host_api_t;

typedef struct hoi4ml_country_info_t {
    uint32_t struct_size;
    char     tag[8];           /* Null-terminated 3-letter uppercase TAG, e.g. "GER", "MIN", "OMO" */
    uint32_t color_abgr;       /* 0xAABBGGRR exact HOI4/Mod map color */
    char     name_utf8[128];   /* Active-language localized country name from active game/mod */
    int      is_player;        /* 1 if currently played country (0 if unknown or observer) */
    int      has_history;      /* 1 if defined in history/countries/ (exists on starting map) */
} hoi4ml_country_info_t;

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
