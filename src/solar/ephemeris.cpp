#include "solar/ephemeris.hpp"

#include <cmath>

namespace pp {

SolarEphemeris::SolarEphemeris() {
    auto& d = defs_;

    d[static_cast<size_t>(BodyId::Sun)] = {
        BodyId::Sun, "sun", "PP_BODY_SUN", "PP_BODY_SUN_DESC", BodyId::Sun,
        false, false, true,
        0.0f, 7.2f, 0.0f, 0.0f, 0.0f, 0.12f, 0.02f,
        0.0f, 0.0f, {1.0f, 0.78f, 0.32f}, 1.0f, {1.0f, 0.85f, 0.4f},
        696340.0f, 27.9f
    };

    d[static_cast<size_t>(BodyId::Mercury)] = {
        BodyId::Mercury, "mercury", "PP_BODY_MERCURY", "PP_BODY_MERCURY_DESC", BodyId::Sun,
        false, false, false,
        16.5f, 0.72f, 0.048f, -1.18f, 0.05f, 0.01f, 0.02f,
        0.0f, 0.0f, {0.72f, 0.68f, 0.62f}, 0.05f, {0.68f, 0.64f, 0.58f},
        2439.7f, 0.38f
    };

    d[static_cast<size_t>(BodyId::Venus)] = {
        BodyId::Venus, "venus", "PP_BODY_VENUS", "PP_BODY_VENUS_DESC", BodyId::Sun,
        false, false, false,
        26.5f, 1.35f, 0.032f, 2.35f, 0.03f, 0.05f, -0.015f,
        0.0f, 0.0f, {0.95f, 0.78f, 0.48f}, 0.45f, {0.82f, 0.68f, 0.44f},
        6051.8f, 0.90f
    };

    d[static_cast<size_t>(BodyId::Earth)] = {
        BodyId::Earth, "earth", "PP_BODY_EARTH", "PP_BODY_EARTH_DESC", BodyId::Sun,
        true, false, false,
        42.0f, 1.85f, 0.018f, -0.65f, 0.0f, 23.4f * kDeg2Rad, 0.12f,
        0.0f, 0.0f, {0.26f, 0.58f, 1.0f}, 0.78f, {0.32f, 0.68f, 0.98f},
        6371.0f, 1.00f
    };

    d[static_cast<size_t>(BodyId::Moon)] = {
        BodyId::Moon, "moon", "PP_BODY_MOON", "PP_BODY_MOON_DESC", BodyId::Earth,
        true, false, false,
        5.8f, 0.62f, 0.11f, 0.05f, -0.20f, 6.7f * kDeg2Rad, 0.03f,
        0.0f, 0.0f, {0.75f, 0.78f, 0.82f}, 0.0f, {0.76f, 0.80f, 0.86f},
        1737.4f, 0.165f
    };

    d[static_cast<size_t>(BodyId::Mars)] = {
        BodyId::Mars, "mars", "PP_BODY_MARS", "PP_BODY_MARS_DESC", BodyId::Sun,
        false, false, false,
        61.0f, 1.15f, 0.013f, 1.15f, 0.025f, 25.2f * kDeg2Rad, 0.11f,
        0.0f, 0.0f, {0.90f, 0.44f, 0.25f}, 0.24f, {0.84f, 0.42f, 0.28f},
        3389.5f, 0.38f
    };

    d[static_cast<size_t>(BodyId::Jupiter)] = {
        BodyId::Jupiter, "jupiter", "PP_BODY_JUPITER", "PP_BODY_JUPITER_DESC", BodyId::Sun,
        false, false, false,
        88.0f, 3.8f, 0.0075f, 3.75f, 0.02f, 3.1f * kDeg2Rad, 0.22f,
        0.0f, 0.0f, {0.85f, 0.72f, 0.56f}, 0.22f, {0.80f, 0.68f, 0.50f},
        69911.0f, 2.53f
    };

    d[static_cast<size_t>(BodyId::Saturn)] = {
        BodyId::Saturn, "saturn", "PP_BODY_SATURN", "PP_BODY_SATURN_DESC", BodyId::Sun,
        false, true, false,
        120.0f, 3.15f, 0.0052f, 4.72f, 0.035f, 26.7f * kDeg2Rad, 0.19f,
        1.35f, 2.38f, {0.90f, 0.82f, 0.62f}, 0.22f, {0.86f, 0.78f, 0.56f},
        58232.0f, 1.07f
    };

    d[static_cast<size_t>(BodyId::Uranus)] = {
        BodyId::Uranus, "uranus", "PP_BODY_URANUS", "PP_BODY_URANUS_DESC", BodyId::Sun,
        false, true, false,
        152.0f, 2.15f, 0.0034f, 2.1f, 0.02f, 75.0f * kDeg2Rad, 0.14f,
        1.40f, 1.72f, {0.52f, 0.86f, 0.92f}, 0.32f, {0.48f, 0.78f, 0.85f},
        25362.0f, 0.89f
    };

    d[static_cast<size_t>(BodyId::Neptune)] = {
        BodyId::Neptune, "neptune", "PP_BODY_NEPTUNE", "PP_BODY_NEPTUNE_DESC", BodyId::Sun,
        false, false, false,
        180.0f, 2.08f, 0.0024f, 4.45f, 0.025f, 28.3f * kDeg2Rad, 0.15f,
        0.0f, 0.0f, {0.26f, 0.48f, 0.98f}, 0.40f, {0.30f, 0.48f, 0.88f},
        24622.0f, 1.14f
    };

    recompute_positions();
}

void SolarEphemeris::advance(double dt_sec) {
    if (dt_sec > 0.0 && dt_sec < 10.0) {
        sim_time_ += dt_sec;
        recompute_positions();
    }
}

void SolarEphemeris::set_time(double sim_time_sec) {
    sim_time_ = sim_time_sec;
    recompute_positions();
}

void SolarEphemeris::recompute_positions() {
    // Pass 1: Sun + heliocentric planets
    for (size_t i = 0; i < kBodyCount; ++i) {
        const auto& d = defs_[i];
        auto& s = states_[i];
        s.id = d.id;
        s.spin_angle = static_cast<float>(sim_time_ * d.spin_speed);
        if (d.id == BodyId::Sun) {
            s.orbit_center = {0.0f, 0.0f, 0.0f};
            s.position = {0.0f, 0.0f, 0.0f};
            s.orbit_angle = 0.0f;
            continue;
        }
        if (d.parent == BodyId::Sun) {
            s.orbit_center = {0.0f, 0.0f, 0.0f};
            s.orbit_angle = d.orbit_phase0 + static_cast<float>(sim_time_ * d.orbit_speed);
            const float x = std::cos(s.orbit_angle) * d.orbit_radius;
            const float z = std::sin(s.orbit_angle) * d.orbit_radius;
            const float y = std::sin(s.orbit_angle) * d.orbit_radius * std::sin(d.orbit_inclination);
            s.position = {x, y, z};
        }
    }
    // Pass 2: Moons (orbiting parent planet)
    for (size_t i = 0; i < kBodyCount; ++i) {
        const auto& d = defs_[i];
        if (d.id == BodyId::Sun || d.parent == BodyId::Sun) continue;
        auto& s = states_[i];
        const Vec3 parent_pos = states_[static_cast<size_t>(d.parent)].position;
        s.orbit_center = parent_pos;
        s.orbit_angle = d.orbit_phase0 + static_cast<float>(sim_time_ * d.orbit_speed);
        const float x = std::cos(s.orbit_angle) * d.orbit_radius;
        const float z = std::sin(s.orbit_angle) * d.orbit_radius;
        const float y = std::sin(s.orbit_angle + 0.4f) * d.orbit_radius * std::sin(d.orbit_inclination);
        s.position = parent_pos + Vec3{x, y, z};
    }
}

std::vector<SkyVisibleBody> SolarEphemeris::compute_sky_bodies_from(BodyId observer) const {
    std::vector<SkyVisibleBody> out;
    out.reserve(kBodyCount - 1u);
    const Vec3 obs_pos = states_[static_cast<size_t>(observer)].position;
    const Vec3 sun_pos = states_[static_cast<size_t>(BodyId::Sun)].position;

    for (size_t i = 0; i < kBodyCount; ++i) {
        const BodyId bid = static_cast<BodyId>(i);
        if (bid == observer) continue;
        const auto& d = defs_[i];
        const auto& s = states_[i];

        const Vec3 delta = s.position - obs_pos;
        const float dist = std::max(0.01f, length(delta));

        SkyVisibleBody vis{};
        vis.id = bid;
        vis.direction = delta * (1.0f / dist);
        vis.is_sun = d.emissive;
        vis.has_rings = d.has_rings;
        vis.spin_angle = s.spin_angle;
        vis.sun_dir = d.emissive ? Vec3{0.0f, 1.0f, 0.0f} : normalize(sun_pos - s.position);

        // Legible artistic angular radii so Earth from Moon, Moon from Earth, Sun, and bright planets
        // are unmistakable and visually awe-inspiring in the sky!
        if (observer == BodyId::Moon && bid == BodyId::Earth) {
            vis.apparent_radius = 0.185f; // ~10.6 deg: dramatic Apollo Earthrise blue marble with clouds & crescent!
        } else if (observer == BodyId::Earth && bid == BodyId::Moon) {
            vis.apparent_radius = 0.055f; // ~3.2 deg: clearly recognizable Moon in Earth's orbital sky!
        } else if (bid == BodyId::Sun) {
            vis.apparent_radius = 0.036f;
        } else {
            const float raw = std::atan(d.visual_radius / dist);
            vis.apparent_radius = clampf(raw * 0.42f, 0.0055f, 0.022f);
        }
        out.push_back(vis);
    }
    return out;
}

std::vector<Vec3> SolarEphemeris::sample_orbit_ring(BodyId id, int segments) const {
    std::vector<Vec3> pts;
    const auto& d = def(id);
    if (d.orbit_radius <= 0.01f || segments < 8) return pts;
    const Vec3 center = state(id).orbit_center;
    pts.reserve(static_cast<size_t>(segments) + 1u);
    const float inc_s = std::sin(d.orbit_inclination);
    const float y_phase = (d.parent != BodyId::Sun) ? 0.4f : 0.0f;
    for (int i = 0; i <= segments; ++i) {
        const float a = (static_cast<float>(i) / static_cast<float>(segments)) * kTwoPi;
        const float x = std::cos(a) * d.orbit_radius;
        const float z = std::sin(a) * d.orbit_radius;
        const float y = std::sin(a + y_phase) * d.orbit_radius * inc_s;
        pts.push_back(center + Vec3{x, y, z});
    }
    return pts;
}

} // namespace pp
