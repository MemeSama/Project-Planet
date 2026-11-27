#pragma once

#include "math3d.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace pp {

enum class LunarTerrain : uint8_t {
    MarePlains = 0,
    LunarHighlands,
    ImpactCrater,
    RilleCanyon,
    BasaltRidge,
    PolarIce,
    Count
};

enum class LunarMapMode : uint8_t {
    Political = 0,
    Terrain   = 1,
    Resource  = 2
};

enum class LunarLandmarkKind : uint8_t {
    None       = 0,
    Lander     = 1,
    OutpostDome = 2,
    MassDriver = 3,
    LunarRover = 4
};

struct LunarResources {
    int helium3     = 0;
    int titanium    = 0;
    int water_ice   = 0;
    int rare_earths = 0;
    int solar_flux  = 0;

    int total_score() const {
        return helium3 * 3 + titanium * 2 + water_ice * 3 + rare_earths * 2 + solar_flux;
    }
};

struct LunarCountryPreset {
    const char* tag = "";
    const char* name_zh = "";
    const char* name_en = "";
    uint32_t    color_abgr = 0xFFFFFFFFu;
};

struct LunarProvince {
    uint16_t          id = 0;       // 1..kProvinceCount
    uint16_t          state_id = 0; // 1..kStateCount
    Vec3              center_dir{0.0f, 1.0f, 0.0f};
    float             lat_deg = 0.0f;
    float             lon_deg = 0.0f;
    LunarTerrain      terrain = LunarTerrain::LunarHighlands;
    LunarResources    resources{};
    LunarLandmarkKind landmark = LunarLandmarkKind::None;

    std::string       placeholder_zh;
    std::string       placeholder_en;
    std::string       generated_zh;
    std::string       generated_en;
    std::string       custom_name;

    std::string       owner_tag; // empty == unclaimed
    uint32_t          owner_color_abgr = 0;
    uint32_t          pixel_area = 0;
    std::vector<uint16_t> neighbors;
};

struct LunarState {
    uint16_t          id = 0; // 1..kStateCount
    Vec3              center_dir{0.0f, 1.0f, 0.0f};
    LunarTerrain      dominant_terrain = LunarTerrain::LunarHighlands;
    std::string       placeholder_zh;
    std::string       placeholder_en;
    std::string       generated_zh;
    std::string       generated_en;
    std::string       custom_name;
    std::vector<uint16_t> province_ids;
};

struct LunarCountryStats {
    int provinces = 0;
    int states_controlled = 0;
    LunarResources resources{};
};

// Shared deterministic lunar elevation/mare/crater sampler used by BOTH LunarTopology and LunarRenderer
// so 3D craters, maria, and ridges match province terrain classification 100%.
float sample_lunar_height_and_mare(const Vec3& unit_dir, float& out_mare, float& out_crater);

// Convert unit sphere direction to equirectangular UV in [0, 1] x [0, 1].
Vec2 dir_to_equirect_uv(const Vec3& unit_dir);
Vec3 equirect_uv_to_dir(float u, float v);

// Built-in HOI4 country color palette for Lunar territorial painting.
const std::vector<LunarCountryPreset>& lunar_country_presets();
const LunarCountryPreset* find_lunar_country_preset(const std::string& tag);
uint32_t lunar_terrain_color_abgr(LunarTerrain t);
const char* lunar_terrain_loc_key(LunarTerrain t);

class LunarTopology {
public:
    static constexpr int kMapWidth       = 1024;
    static constexpr int kMapHeight      = 512;
    static constexpr uint16_t kStateCount    = 32;
    static constexpr uint16_t kProvinceCount = 280;

    LunarTopology();

    // Deterministically generates 32 strategic states, 280 organic spherical provinces,
    // adjacency graph, terrain, resources, and curated bilingual placeholder names.
    void generate(uint64_t topology_seed = 0x19690720ULL);

    // O(1) spherical picking lookup (returns 1..kProvinceCount, or 0 if invalid).
    uint16_t lookup_province_dir(const Vec3& unit_dir) const;
    uint16_t lookup_province_uv(float u, float v) const;

    const LunarProvince* province(uint16_t id) const;
    LunarProvince*       province_mut(uint16_t id);
    const LunarState*    state(uint16_t id) const;
    LunarState*          state_mut(uint16_t id);

    const std::vector<LunarProvince>& provinces() const { return provinces_; }
    const std::vector<LunarState>&    states() const { return states_; }
    const std::vector<uint16_t>&      id_map() const { return prov_id_map_; }

    // Ownership painting
    bool claim_province(uint16_t prov_id, const std::string& tag, uint32_t color_abgr = 0);
    int  claim_state(uint16_t state_id, const std::string& tag, uint32_t color_abgr = 0);
    bool clear_province_owner(uint16_t prov_id);
    int  clear_state_owner(uint16_t state_id);

    // Custom naming (priority: custom_name > generated > placeholder)
    bool set_province_custom_name(uint16_t prov_id, const std::string& custom_name);
    bool set_state_custom_name(uint16_t state_id, const std::string& custom_name);
    std::string display_province_name(uint16_t prov_id, bool is_zh) const;
    std::string display_state_name(uint16_t state_id, bool is_zh) const;

    // Aggregated country stats (for HUD & pp_* script bridge)
    LunarCountryStats compute_country_stats(const std::string& tag) const;
    LunarResources    compute_state_resources(uint16_t state_id) const;
    std::string       dominant_state_owner(uint16_t state_id) const;

    // Reset all lunar ownership & custom/generated names back to clean campaign defaults
    void reset_to_default();

    // Per-save JSON serialization (embedded directly inside HOI4 .hoi4 saves via PL v0.3.1 Save Handler)
    std::string serialize_json(double ephemeris_sim_time = 0.0) const;
    bool deserialize_json(const std::string& json_utf8, double* out_ephemeris_sim_time = nullptr);
    bool save_json(const std::string& path) const;
    bool load_json(const std::string& path);

    uint64_t naming_seed() const { return naming_seed_; }
    void     set_naming_seed(uint64_t seed) { naming_seed_ = seed; }
    bool     using_generated_names() const { return using_generated_names_; }
    void     set_using_generated_names(bool v) { using_generated_names_ = v; mark_dirty(); }

    uint64_t dirty_generation() const { return dirty_gen_; }
    void     mark_dirty() { ++dirty_gen_; }

private:
    std::vector<LunarProvince> provinces_; // 1-indexed via provinces_[id - 1]
    std::vector<LunarState>    states_;    // 1-indexed via states_[id - 1]
    std::vector<uint16_t>      prov_id_map_;
    uint64_t                   topology_seed_ = 0x19690720ULL;
    uint64_t                   naming_seed_ = 0x19690720ULL;
    bool                       using_generated_names_ = false;
    uint64_t                   dirty_gen_ = 1;
};

} // namespace pp
