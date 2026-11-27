#pragma once

#include "math3d.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace pp {

enum class BodyId : uint8_t {
    Sun = 0,
    Mercury,
    Venus,
    Earth,
    Moon,
    Mars,
    Jupiter,
    Saturn,
    Uranus,
    Neptune,
    // Stellaris Sol System: Main Belt dwarf planet + major planetary moons!
    Ceres,
    Phobos,
    Io,
    Europa,
    Ganymede,
    Callisto,
    Titan,
    Enceladus,
    Titania,
    Triton,
    Count
};

struct AsteroidBeltDef {
    const char* key = "";
    float       inner_radius = 69.0f;
    float       outer_radius = 80.0f;
    float       vertical_spread = 1.6f;
    float       orbit_speed = 0.0095f; // rad / sec
    float       dust_rgb[3]{0.55f, 0.48f, 0.40f};
    float       dust_alpha = 0.22f;
    bool        icy = false;
};

struct CelestialBodyDef {
    BodyId      id = BodyId::Earth;
    const char* key = "";               // e.g. "earth"
    const char* name_loc_key = "";      // e.g. "PP_BODY_EARTH"
    const char* desc_loc_key = "";      // e.g. "PP_BODY_EARTH_DESC"
    BodyId      parent = BodyId::Sun;
    bool        playable = false;
    bool        has_rings = false;
    bool        emissive = false;       // Sun
    float       orbit_radius = 0.0f;    // Solar-system view visual orbital radius
    float       visual_radius = 1.0f;   // Solar-system view visual sphere radius
    float       orbit_speed = 0.0f;     // rad / sec in solar view
    float       orbit_phase0 = 0.0f;    // Initial orbital angle (rad)
    float       orbit_inclination = 0.0f;
    float       axial_tilt = 0.0f;
    float       spin_speed = 0.05f;
    float       ring_inner = 0.0f;      // Multiple of visual_radius
    float       ring_outer = 0.0f;
    float       atmosphere_rgb[3]{0.0f, 0.0f, 0.0f};
    float       atmosphere_strength = 0.0f;
    float       orbit_color_rgb[3]{0.4f, 0.55f, 0.75f};
    float       real_radius_km = 6371.0f;
    float       gravity_g = 1.0f;
    bool        is_minor_moon = false;  // Non-playable planetary moon (subtle orbit & distance-gated label)
};

struct CelestialBodyState {
    BodyId id = BodyId::Earth;
    Vec3   position{};
    Vec3   orbit_center{};
    float  spin_angle = 0.0f;
    float  orbit_angle = 0.0f;
};

// Descriptor for another celestial body seen in the sky from Earth or Moon!
struct SkyVisibleBody {
    BodyId id = BodyId::Earth;
    Vec3   direction{};        // Unit vector from observer body toward target body
    float  apparent_radius = 0.01f; // Apparent angular radius in radians (artistically legible)
    Vec3   sun_dir{};          // Unit vector from target body toward Sun (for realistic phase!)
    float  spin_angle = 0.0f;
    bool   is_sun = false;
    bool   has_rings = false;
};

class SolarEphemeris {
public:
    static constexpr size_t kBodyCount = static_cast<size_t>(BodyId::Count);

    SolarEphemeris();

    void advance(double dt_sec);
    void set_time(double sim_time_sec);
    double time() const { return sim_time_; }

    const CelestialBodyDef& def(BodyId id) const { return defs_[static_cast<size_t>(id)]; }
    const CelestialBodyState& state(BodyId id) const { return states_[static_cast<size_t>(id)]; }
    const std::array<CelestialBodyDef, kBodyCount>& all_defs() const { return defs_; }
    const std::array<CelestialBodyState, kBodyCount>& all_states() const { return states_; }

    static constexpr size_t kBeltCount = 2;
    const std::array<AsteroidBeltDef, kBeltCount>& asteroid_belts() const { return belts_; }

    // Computes visible sky bodies from the perspective of `observer` (Earth or Moon)
    // so planets/Earth/Moon/Sun are genuinely visible across planet views!
    std::vector<SkyVisibleBody> compute_sky_bodies_from(BodyId observer) const;

    // Sample points along a body's orbital ellipse in solar-system coordinates.
    std::vector<Vec3> sample_orbit_ring(BodyId id, int segments = 128) const;

private:
    void recompute_positions();

    double sim_time_ = 0.0;
    std::array<CelestialBodyDef, kBodyCount> defs_{};
    std::array<CelestialBodyState, kBodyCount> states_{};
    std::array<AsteroidBeltDef, kBeltCount> belts_{};
};

} // namespace pp
