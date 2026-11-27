#include "moon/lunar_topology.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#include <unordered_set>

namespace pp {

namespace {

uint64_t splitmix64(uint64_t& state) {
    uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

float rand01(uint64_t& rng) {
    return static_cast<float>((splitmix64(rng) >> 40) & 0xFFFFFFu) / 16777216.0f;
}

Vec3 latlon_to_dir(float lat_deg, float lon_deg) {
    const float lat = lat_deg * kDeg2Rad;
    const float lon = lon_deg * kDeg2Rad;
    const float cl = std::cos(lat);
    return normalize(Vec3{cl * std::cos(lon), std::sin(lat), cl * std::sin(lon)});
}

struct StateSeedDef {
    float lat_deg;
    float lon_deg;
    const char* zh;
    const char* en;
};

// 32 authentic selenographic strategic regions covering Near Side, Far Side, and Both Poles
static constexpr std::array<StateSeedDef, LunarTopology::kStateCount> kStateSeeds = {{
    {  8.5f,   31.4f, "静海盆地",     "Mare Tranquillitatis" },
    { 28.0f,   17.5f, "澄海高地",     "Mare Serenitatis" },
    { 34.0f,  -16.0f, "雨海平原",     "Mare Imbrium" },
    { 14.0f,  -54.0f, "风暴洋",       "Oceanus Procellarum" },
    { 17.0f,   59.0f, "危海裂谷",     "Mare Crisium" },
    { -7.0f,   52.0f, "丰饶海",       "Mare Fecunditatis" },
    {-15.0f,   34.0f, "酒海盆地",     "Mare Nectaris" },
    {-21.0f,  -17.0f, "云海低地",     "Mare Nubium" },
    {-24.0f,  -39.0f, "湿海平原",     "Mare Humorum" },
    {-43.3f,  -11.2f, "第谷陨击区",   "Tycho Impact Basin" },
    {  9.7f,  -20.0f, "哥白尼山脉",   "Copernicus Highlands" },
    { 23.7f,  -47.4f, "阿里斯塔克斯台地", "Aristarchus Plateau" },
    { 51.6f,   -9.3f, "柏拉图阿尔卑斯脊", "Plato Alpine Ridge" },
    { 60.0f,  -45.0f, "冷海北岸",     "Mare Frigoris West" },
    { 57.0f,   30.0f, "冷海东脊",     "Mare Frigoris East" },
    {-19.4f,  -92.8f, "东海环山",     "Mare Orientale" },
    {-62.0f,  -48.0f, "南极外环高地", "Southern Rim Highlands" },
    {-64.0f,   38.0f, "南半球古台地", "Australis Highlands" },
    {-84.0f,    0.0f, "沙克尔顿南极冰原", "Shackleton South Pole" },
    { 84.5f,   15.0f, "皮里北极冰冠", "Peary North Pole" },
    { 27.3f,  147.9f, "莫斯科海",     "Mare Moscoviense" },
    { -4.0f, -157.4f, "科罗廖夫盆地", "Korolev Far-Side Basin" },
    {  1.8f, -128.7f, "赫茨普龙巨坑", "Hertzsprung Basin" },
    {-36.1f, -151.8f, "阿波罗南盆地", "Apollo Basin" },
    {-53.0f, -169.0f, "南极-艾特肯深盆", "South Pole-Aitken Basin" },
    {-20.5f,  129.0f, "齐奥尔科夫斯基坑", "Tsiolkovskiy Crater" },
    {  5.4f,  141.0f, "门捷列夫高地", "Mendeleev Highlands" },
    { 41.0f,  112.0f, "焦尔达诺山脊", "Giordano Bruno Ridge" },
    { 48.0f, -142.0f, "比尔克霍夫北高地", "Birkhoff Northern Uplands" },
    {-42.0f,  140.0f, "冯·卡门台地",  "Von Karman Plateau" },
    { 12.0f,   95.0f, "史密斯海裂谷", "Mare Smythii Rille" },
    {-14.0f,  175.0f, "代达罗斯背面台地", "Daedalus Far Uplands" }
}};

struct CraterDef {
    Vec3  dir;
    float radius;
    float depth;
};

const std::vector<CraterDef>& major_craters() {
    static const std::vector<CraterDef> craters = []() {
        std::vector<CraterDef> list;
        // Major landmark basins & craters
        list.push_back({latlon_to_dir(-43.3f, -11.2f), 0.14f, 0.45f}); // Tycho
        list.push_back({latlon_to_dir(  9.7f, -20.0f), 0.13f, 0.42f}); // Copernicus
        list.push_back({latlon_to_dir(-19.4f, -92.8f), 0.24f, 0.50f}); // Orientale
        list.push_back({latlon_to_dir(-53.0f,-169.0f), 0.44f, 0.65f}); // South Pole-Aitken
        list.push_back({latlon_to_dir( -4.0f,-157.4f), 0.18f, 0.44f}); // Korolev
        list.push_back({latlon_to_dir(  1.8f,-128.7f), 0.21f, 0.46f}); // Hertzsprung
        list.push_back({latlon_to_dir(-36.1f,-151.8f), 0.19f, 0.42f}); // Apollo
        list.push_back({latlon_to_dir( 17.0f,  59.0f), 0.17f, 0.40f}); // Crisium
        list.push_back({latlon_to_dir( 34.0f, -16.0f), 0.28f, 0.45f}); // Imbrium
        list.push_back({latlon_to_dir(-86.0f,   0.0f), 0.14f, 0.50f}); // Shackleton

        // 48 deterministic medium craters across the whole lunar globe
        uint64_t rng = 0x51A09C21ULL;
        for (int i = 0; i < 48; ++i) {
            const float z = rand01(rng) * 2.0f - 1.0f;
            const float a = rand01(rng) * kTwoPi;
            const float r_xy = std::sqrt(std::max(0.0f, 1.0f - z * z));
            Vec3 d{r_xy * std::cos(a), z, r_xy * std::sin(a)};
            float rad = 0.045f + rand01(rng) * 0.085f;
            float dep = 0.18f + rand01(rng) * 0.28f;
            list.push_back({d, rad, dep});
        }
        return list;
    }();
    return craters;
}

const char* sector_suffix_zh(int idx) {
    static constexpr const char* kSuffix[] = {
        "一区", "二区", "三区", "四区", "五区", "六区",
        "七区", "八区", "九区", "十区", "十一区", "十二区",
        "十三区", "十四区", "十五区", "十六区"
    };
    return kSuffix[idx % 16];
}

const char* sector_suffix_en(int idx) {
    static constexpr const char* kSuffix[] = {
        "Sector I", "Sector II", "Sector III", "Sector IV",
        "Sector V", "Sector VI", "Sector VII", "Sector VIII",
        "Sector IX", "Sector X", "Sector XI", "Sector XII",
        "Sector XIII", "Sector XIV", "Sector XV", "Sector XVI"
    };
    return kSuffix[idx % 16];
}

uint32_t hash_tag_color_abgr(const std::string& tag) {
    uint32_t h = 2166136261u;
    for (unsigned char c : tag) {
        h ^= c;
        h *= 16777619u;
    }
    const uint8_t r = static_cast<uint8_t>(90u + (h & 0x7Fu));
    const uint8_t g = static_cast<uint8_t>(90u + ((h >> 8) & 0x7Fu));
    const uint8_t b = static_cast<uint8_t>(90u + ((h >> 16) & 0x7Fu));
    return abgr(r, g, b, 255);
}

} // namespace

float sample_lunar_height_and_mare(const Vec3& unit_dir, float& out_mare, float& out_crater) {
    const Vec3 n = normalize(unit_dir);

    // Near-side maria concentration (realistic lunar dichotomy: dark basaltic maria mainly on Earth-facing hemisphere)
    const float near_bias = smoothstep(-0.25f, 0.55f, n.x * 0.85f + n.z * 0.30f);
    const float mare_noise = fbm3(n * 2.15f + Vec3{-1.3f, 0.7f, 2.4f}, 4);
    const float mare_sub = fbm3(n * 4.5f + Vec3{3.1f, -2.0f, 0.9f}, 3);
    const float mare_raw = mare_noise * 0.78f + mare_sub * 0.22f + near_bias * 0.19f - std::fabs(n.y) * 0.22f;
    out_mare = smoothstep(0.56f, 0.72f, mare_raw);

    // Highland terrain + basalt ridges
    const float highland = fbm3(n * 3.8f + Vec3{5.2f, -3.4f, 1.1f}, 5);
    const float ridge_raw = 1.0f - std::fabs(fbm3(n * 7.2f + Vec3{-2.1f, 4.4f, -1.7f}, 4) * 2.0f - 1.0f);
    const float micro = fbm3(n * 16.0f, 3) - 0.5f;

    float h = lerpf(highland * 0.75f + ridge_raw * 0.25f, 0.16f + micro * 0.08f, out_mare);
    h += micro * 0.12f;

    // Add analytical crater bowls + ejecta rims
    float crater_sig = 0.0f;
    for (const auto& c : major_craters()) {
        const float d = length(n - c.dir);
        if (d < c.radius * 1.45f) {
            const float r = d / c.radius;
            if (r < 0.82f) {
                const float bowl = (1.0f - (r / 0.82f) * (r / 0.82f));
                h -= bowl * c.depth * 0.65f;
                crater_sig = std::max(crater_sig, bowl);
            } else {
                const float rim_t = (r - 0.82f) / 0.63f;
                const float rim = std::sin(clampf(rim_t, 0.0f, 1.0f) * kPi);
                h += rim * c.depth * 0.22f;
                crater_sig = std::max(crater_sig, rim * 0.5f);
            }
        }
    }
    out_crater = clampf(crater_sig, 0.0f, 1.0f);
    return clampf(h, -0.35f, 1.15f);
}

Vec2 dir_to_equirect_uv(const Vec3& unit_dir) {
    const Vec3 n = normalize(unit_dir);
    float lon = std::atan2(n.z, n.x); // [-pi, pi]
    if (lon < 0.0f) lon += kTwoPi;
    const float u = clampf(lon / kTwoPi, 0.0f, 0.99999f);
    const float phi = std::acos(clampf(n.y, -1.0f, 1.0f)); // [0, pi] north->south
    const float v = clampf(phi / kPi, 0.0f, 0.99999f);
    return {u, v};
}

Vec3 equirect_uv_to_dir(float u, float v) {
    const float theta = u * kTwoPi;
    const float phi = clampf(v, 0.0f, 1.0f) * kPi;
    const float sp = std::sin(phi);
    return normalize(Vec3{sp * std::cos(theta), std::cos(phi), sp * std::sin(theta)});
}

const std::vector<LunarCountryPreset>& lunar_country_presets() {
    static const std::vector<LunarCountryPreset> kPresets = {
        { "USA", "美利坚合众国", "United States",      abgr( 52, 118, 212, 255) },
        { "SOV", "苏维埃联盟",   "Soviet Union",       abgr(194,  42,  42, 255) },
        { "GER", "德意志国",     "German Reich",       abgr( 54,  68,  76, 255) },
        { "ENG", "联合王国",     "United Kingdom",     abgr(198,  92, 104, 255) },
        { "FRA", "法兰西共和国", "French Republic",    abgr( 58, 102, 186, 255) },
        { "JAP", "日本帝国",     "Empire of Japan",    abgr(214, 118,  72, 255) },
        { "CHI", "中华民国",     "Republic of China",  abgr(214, 184,  74, 255) },
        { "PRC", "中华苏维埃",   "Chinese Soviet",     abgr(206,  64,  52, 255) },
        { "ITA", "意大利王国",   "Kingdom of Italy",   abgr( 82, 146,  86, 255) },
        { "UNL", "联合国月球署", "UN Lunar Authority", abgr( 72, 186, 204, 255) },
        { "BRA", "巴西合众国",   "Brazil",             abgr( 62, 162, 108, 255) },
        { "",    "无主地（清除）","Unclaimed (Clear)",  abgr(130, 134, 142, 255) }
    };
    return kPresets;
}

const LunarCountryPreset* find_lunar_country_preset(const std::string& tag) {
    for (const auto& p : lunar_country_presets()) {
        if (tag == p.tag) return &p;
    }
    return nullptr;
}

uint32_t lunar_terrain_color_abgr(LunarTerrain t) {
    switch (t) {
        case LunarTerrain::MarePlains:     return abgr( 82,  94, 114, 255);
        case LunarTerrain::LunarHighlands: return abgr(170, 166, 154, 255);
        case LunarTerrain::ImpactCrater:   return abgr(188, 132,  90, 255);
        case LunarTerrain::RilleCanyon:    return abgr(126,  96, 152, 255);
        case LunarTerrain::BasaltRidge:    return abgr(122, 132, 106, 255);
        case LunarTerrain::PolarIce:       return abgr(124, 198, 224, 255);
        default:                           return abgr(150, 150, 150, 255);
    }
}

const char* lunar_terrain_loc_key(LunarTerrain t) {
    switch (t) {
        case LunarTerrain::MarePlains:     return "PP_TERRAIN_MARE";
        case LunarTerrain::LunarHighlands: return "PP_TERRAIN_HIGHLANDS";
        case LunarTerrain::ImpactCrater:   return "PP_TERRAIN_CRATER";
        case LunarTerrain::RilleCanyon:    return "PP_TERRAIN_RILLE";
        case LunarTerrain::BasaltRidge:    return "PP_TERRAIN_RIDGE";
        case LunarTerrain::PolarIce:       return "PP_TERRAIN_POLAR_ICE";
        default:                           return "PP_TERRAIN_HIGHLANDS";
    }
}

LunarTopology::LunarTopology() {
    generate(0x19690720ULL);
}

void LunarTopology::generate(uint64_t topology_seed) {
    topology_seed_ = topology_seed;
    uint64_t rng = topology_seed ^ 0xA5A55A5A12345678ULL;

    // 1. Initialize 32 Strategic States
    states_.clear();
    states_.resize(kStateCount);
    for (uint16_t s = 0; s < kStateCount; ++s) {
        auto& st = states_[s];
        st.id = static_cast<uint16_t>(s + 1);
        st.center_dir = latlon_to_dir(kStateSeeds[s].lat_deg, kStateSeeds[s].lon_deg);
        st.placeholder_zh = kStateSeeds[s].zh;
        st.placeholder_en = kStateSeeds[s].en;
    }

    // 2. Place 280 Province sites: first 32 sit near each State center (guaranteeing every state is non-empty),
    // remaining 248 use Golden-Spiral Fibonacci distribution + deterministic jitter for uniform sphere coverage.
    provinces_.clear();
    provinces_.resize(kProvinceCount);
    std::vector<Vec3> sites(kProvinceCount);

    for (uint16_t s = 0; s < kStateCount; ++s) {
        Vec3 jitter{(rand01(rng) - 0.5f) * 0.05f, (rand01(rng) - 0.5f) * 0.05f, (rand01(rng) - 0.5f) * 0.05f};
        sites[s] = normalize(states_[s].center_dir + jitter);
    }

    const int rem = static_cast<int>(kProvinceCount - kStateCount);
    const float golden_angle = kPi * (3.0f - std::sqrt(5.0f));
    for (int i = 0; i < rem; ++i) {
        const float y = 1.0f - (static_cast<float>(i) + 0.5f) / static_cast<float>(rem) * 2.0f;
        const float rad = std::sqrt(std::max(0.0f, 1.0f - y * y));
        const float theta = golden_angle * static_cast<float>(i) + rand01(rng) * 0.14f;
        Vec3 p{std::cos(theta) * rad, y, std::sin(theta) * rad};
        Vec3 jitter{(rand01(rng) - 0.5f) * 0.09f, (rand01(rng) - 0.5f) * 0.09f, (rand01(rng) - 0.5f) * 0.09f};
        sites[static_cast<size_t>(kStateCount + i)] = normalize(p + jitter);
    }

    // Assign each province to its nearest Strategic State (first 32 pinned to their own state)
    std::array<int, kStateCount> state_prov_counter{};
    for (uint16_t i = 0; i < kProvinceCount; ++i) {
        auto& pr = provinces_[i];
        pr.id = static_cast<uint16_t>(i + 1);
        pr.center_dir = sites[i];
        if (i < kStateCount) {
            pr.state_id = static_cast<uint16_t>(i + 1);
        } else {
            float best_dot = -2.0f;
            uint16_t best_st = 1;
            for (uint16_t s = 0; s < kStateCount; ++s) {
                const float d = dot(sites[i], states_[s].center_dir);
                if (d > best_dot) {
                    best_dot = d;
                    best_st = static_cast<uint16_t>(s + 1);
                }
            }
            pr.state_id = best_st;
        }
        auto& st = states_[pr.state_id - 1];
        st.province_ids.push_back(pr.id);
        const int local_idx = state_prov_counter[pr.state_id - 1]++;
        pr.placeholder_zh = st.placeholder_zh + "·" + sector_suffix_zh(local_idx);
        pr.placeholder_en = st.placeholder_en + " " + sector_suffix_en(local_idx);
    }

    // 3. Rasterize 1024x512 equirectangular Province ID map with 3D fBm natural border perturbation!
    // Use 8-octant spatial bucketing so nearest-site lookup stays blazing fast (<35ms total).
    std::array<std::vector<uint16_t>, 8> octant_sites;
    for (uint16_t i = 0; i < kProvinceCount; ++i) {
        const Vec3& s = sites[i];
        // Insert into every octant within angular margin 0.42 so boundary cells never miss a site
        for (int oct = 0; oct < 8; ++oct) {
            const float sx = (oct & 1) ? 1.0f : -1.0f;
            const float sy = (oct & 2) ? 1.0f : -1.0f;
            const float sz = (oct & 4) ? 1.0f : -1.0f;
            if (s.x * sx > -0.45f && s.y * sy > -0.45f && s.z * sz > -0.45f) {
                octant_sites[oct].push_back(i);
            }
        }
    }

    prov_id_map_.assign(static_cast<size_t>(kMapWidth) * static_cast<size_t>(kMapHeight), 1);
    std::vector<Vec3> centroid_acc(kProvinceCount, Vec3{0.0f, 0.0f, 0.0f});
    std::vector<uint32_t> area_acc(kProvinceCount, 0u);

    for (int y = 0; y < kMapHeight; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(kMapHeight);
        const float phi = v * kPi;
        const float sin_p = std::sin(phi);
        const float cos_p = std::cos(phi);
        for (int x = 0; x < kMapWidth; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(kMapWidth);
            const float theta = u * kTwoPi;
            const Vec3 dir{sin_p * std::cos(theta), cos_p, sin_p * std::sin(theta)};

            // Organic HOI4-like border perturbation (continuous on the 3D sphere -> zero seam at dateline/poles!)
            const float wx = (fbm3(dir * 5.2f + Vec3{1.1f, 2.3f, 3.7f}, 3) - 0.5f);
            const float wy = (fbm3(dir * 5.2f + Vec3{-4.2f, 1.9f, 0.8f}, 3) - 0.5f);
            const float wz = (fbm3(dir * 5.2f + Vec3{2.7f, -3.1f, 5.4f}, 3) - 0.5f);
            const Vec3 warped = normalize(dir + Vec3{wx, wy, wz} * 0.135f);

            const int oct = (warped.x >= 0.0f ? 1 : 0) |
                            (warped.y >= 0.0f ? 2 : 0) |
                            (warped.z >= 0.0f ? 4 : 0);
            const auto& bucket = octant_sites[oct];

            float best_dot = -2.0f;
            uint16_t best_idx = 0;
            for (uint16_t idx : bucket) {
                const float d = dot(warped, sites[idx]);
                if (d > best_dot) {
                    best_dot = d;
                    best_idx = idx;
                }
            }
            const uint16_t pid = static_cast<uint16_t>(best_idx + 1);
            prov_id_map_[static_cast<size_t>(y) * static_cast<size_t>(kMapWidth) + static_cast<size_t>(x)] = pid;
            centroid_acc[best_idx] += dir * std::max(0.05f, sin_p);
            area_acc[best_idx] += 1u;
        }
    }

    // 4. Extract 4-neighbor adjacency graph (with horizontal dateline wrap)
    std::vector<std::unordered_set<uint16_t>> adj(kProvinceCount);
    for (int y = 0; y < kMapHeight; ++y) {
        const size_t row = static_cast<size_t>(y) * static_cast<size_t>(kMapWidth);
        for (int x = 0; x < kMapWidth; ++x) {
            const uint16_t a = prov_id_map_[row + static_cast<size_t>(x)];
            const uint16_t b = prov_id_map_[row + static_cast<size_t>((x + 1) % kMapWidth)];
            if (a != b) {
                adj[a - 1].insert(b);
                adj[b - 1].insert(a);
            }
            if (y + 1 < kMapHeight) {
                const uint16_t c = prov_id_map_[row + static_cast<size_t>(kMapWidth) + static_cast<size_t>(x)];
                if (a != c) {
                    adj[a - 1].insert(c);
                    adj[c - 1].insert(a);
                }
            }
        }
    }

    // 5. Finalize province centroids, terrain classification, strategic resources, and initial placeholder landmarks
    for (uint16_t i = 0; i < kProvinceCount; ++i) {
        auto& pr = provinces_[i];
        pr.pixel_area = area_acc[i];
        if (length(centroid_acc[i]) > 1e-4f) {
            pr.center_dir = normalize(centroid_acc[i]);
        }
        pr.lat_deg = std::asin(clampf(pr.center_dir.y, -1.0f, 1.0f)) / kDeg2Rad;
        pr.lon_deg = std::atan2(pr.center_dir.z, pr.center_dir.x) / kDeg2Rad;
        pr.neighbors.assign(adj[i].begin(), adj[i].end());
        std::sort(pr.neighbors.begin(), pr.neighbors.end());

        float mare = 0.0f, crater = 0.0f;
        const float h = sample_lunar_height_and_mare(pr.center_dir, mare, crater);
        const float abs_lat = std::fabs(pr.lat_deg);
        const float rille_n = fbm3(pr.center_dir * 8.4f + Vec3{7.2f, -1.5f, 3.3f}, 3);

        if (abs_lat > 73.0f) {
            pr.terrain = LunarTerrain::PolarIce;
        } else if (crater > 0.36f) {
            pr.terrain = LunarTerrain::ImpactCrater;
        } else if (mare > 0.50f) {
            pr.terrain = (rille_n > 0.66f) ? LunarTerrain::RilleCanyon : LunarTerrain::MarePlains;
        } else if (h > 0.64f) {
            pr.terrain = LunarTerrain::BasaltRidge;
        } else if (rille_n < 0.33f) {
            pr.terrain = LunarTerrain::RilleCanyon;
        } else {
            pr.terrain = LunarTerrain::LunarHighlands;
        }

        // Geologically correlated HOI4-scale strategic resources
        uint64_t prng = topology_seed ^ (static_cast<uint64_t>(pr.id) * 0x9E3779B97F4A7C15ULL);
        auto roll = [&](int lo, int hi) -> int {
            return lo + static_cast<int>(splitmix64(prng) % static_cast<uint64_t>(hi - lo + 1));
        };
        switch (pr.terrain) {
            case LunarTerrain::MarePlains:
                pr.resources = {roll(6, 16), roll(5, 14), roll(0, 2), roll(2, 6), roll(4, 8)};
                break;
            case LunarTerrain::PolarIce:
                pr.resources = {roll(1, 5), roll(2, 6), roll(10, 22), roll(2, 5), roll(8, 16)};
                break;
            case LunarTerrain::ImpactCrater:
                pr.resources = {roll(3, 8), roll(6, 15), roll(1, 5), roll(7, 18), roll(3, 7)};
                break;
            case LunarTerrain::RilleCanyon:
                pr.resources = {roll(5, 13), roll(4, 10), roll(2, 7), roll(6, 14), roll(2, 5)};
                break;
            case LunarTerrain::BasaltRidge:
                pr.resources = {roll(2, 6), roll(8, 18), roll(0, 2), roll(4, 10), roll(7, 15)};
                break;
            case LunarTerrain::LunarHighlands:
            default:
                pr.resources = {roll(2, 7), roll(3, 9), roll(0, 3), roll(3, 8), roll(5, 11)};
                break;
        }
        pr.resources.helium3     = std::max(0, pr.resources.helium3);
        pr.resources.titanium    = std::max(0, pr.resources.titanium);
        pr.resources.water_ice   = std::max(0, pr.resources.water_ice);
        pr.resources.rare_earths = std::max(0, pr.resources.rare_earths);
        pr.resources.solar_flux  = std::max(1, pr.resources.solar_flux);
    }

    // 6. Compute dominant terrain for each State & place iconic 3D lunar installations on ALL 32 state capitals
    //    spanning every hemisphere (nearside maria, farside highlands, equator & poles)!
    for (size_t s = 0; s < states_.size(); ++s) {
        auto& st = states_[s];
        std::array<int, static_cast<size_t>(LunarTerrain::Count)> counts{};
        for (uint16_t pid : st.province_ids) {
            counts[static_cast<size_t>(provinces_[pid - 1].terrain)]++;
        }
        int best_c = -1;
        LunarTerrain best_t = LunarTerrain::LunarHighlands;
        for (size_t t = 0; t < counts.size(); ++t) {
            if (counts[t] > best_c) {
                best_c = counts[t];
                best_t = static_cast<LunarTerrain>(t);
            }
        }
        st.dominant_terrain = best_t;
        if (!st.province_ids.empty()) {
            auto& cap = provinces_[st.province_ids[0] - 1];
            const uint32_t kind_idx = static_cast<uint32_t>(s % 4u);
            if (kind_idx == 0u)      cap.landmark = LunarLandmarkKind::Lander;
            else if (kind_idx == 1u) cap.landmark = LunarLandmarkKind::OutpostDome;
            else if (kind_idx == 2u) cap.landmark = LunarLandmarkKind::MassDriver;
            else                     cap.landmark = LunarLandmarkKind::LunarRover;
        }
    }

    mark_dirty();
}

uint16_t LunarTopology::lookup_province_dir(const Vec3& unit_dir) const {
    const Vec2 uv = dir_to_equirect_uv(unit_dir);
    return lookup_province_uv(uv.x, uv.y);
}

uint16_t LunarTopology::lookup_province_uv(float u, float v) const {
    if (prov_id_map_.empty()) return 0;
    float uw = u - std::floor(u);
    if (uw < 0.0f) uw += 1.0f;
    const int x = std::clamp(static_cast<int>(uw * static_cast<float>(kMapWidth)), 0, kMapWidth - 1);
    const int y = std::clamp(static_cast<int>(clampf(v, 0.0f, 0.99999f) * static_cast<float>(kMapHeight)), 0, kMapHeight - 1);
    return prov_id_map_[static_cast<size_t>(y) * static_cast<size_t>(kMapWidth) + static_cast<size_t>(x)];
}

const LunarProvince* LunarTopology::province(uint16_t id) const {
    if (id == 0 || id > provinces_.size()) return nullptr;
    return &provinces_[id - 1];
}

LunarProvince* LunarTopology::province_mut(uint16_t id) {
    if (id == 0 || id > provinces_.size()) return nullptr;
    return &provinces_[id - 1];
}

const LunarState* LunarTopology::state(uint16_t id) const {
    if (id == 0 || id > states_.size()) return nullptr;
    return &states_[id - 1];
}

LunarState* LunarTopology::state_mut(uint16_t id) {
    if (id == 0 || id > states_.size()) return nullptr;
    return &states_[id - 1];
}

bool LunarTopology::claim_province(uint16_t prov_id, const std::string& tag, uint32_t color_abgr) {
    LunarProvince* pr = province_mut(prov_id);
    if (!pr) return false;
    if (tag.empty()) {
        return clear_province_owner(prov_id);
    }
    pr->owner_tag = tag;
    if (color_abgr != 0) {
        pr->owner_color_abgr = color_abgr;
    } else if (const auto* preset = find_lunar_country_preset(tag)) {
        pr->owner_color_abgr = preset->color_abgr;
    } else {
        pr->owner_color_abgr = hash_tag_color_abgr(tag);
    }
    if (pr->landmark == LunarLandmarkKind::None) {
        // Auto-place a small lander/outpost marker on newly claimed capital province of a state
        if (const LunarState* st = state(pr->state_id)) {
            if (!st->province_ids.empty() && st->province_ids[0] == prov_id) {
                pr->landmark = LunarLandmarkKind::OutpostDome;
            }
        }
    }
    mark_dirty();
    return true;
}

int LunarTopology::claim_state(uint16_t state_id, const std::string& tag, uint32_t color_abgr) {
    const LunarState* st = state(state_id);
    if (!st) return 0;
    int changed = 0;
    for (uint16_t pid : st->province_ids) {
        if (claim_province(pid, tag, color_abgr)) ++changed;
    }
    return changed;
}

bool LunarTopology::clear_province_owner(uint16_t prov_id) {
    LunarProvince* pr = province_mut(prov_id);
    if (!pr) return false;
    pr->owner_tag.clear();
    pr->owner_color_abgr = 0;
    mark_dirty();
    return true;
}

int LunarTopology::clear_state_owner(uint16_t state_id) {
    const LunarState* st = state(state_id);
    if (!st) return 0;
    int changed = 0;
    for (uint16_t pid : st->province_ids) {
        if (clear_province_owner(pid)) ++changed;
    }
    return changed;
}

bool LunarTopology::set_province_custom_name(uint16_t prov_id, const std::string& custom_name) {
    LunarProvince* pr = province_mut(prov_id);
    if (!pr) return false;
    pr->custom_name = custom_name;
    mark_dirty();
    return true;
}

bool LunarTopology::set_state_custom_name(uint16_t state_id, const std::string& custom_name) {
    LunarState* st = state_mut(state_id);
    if (!st) return false;
    st->custom_name = custom_name;
    mark_dirty();
    return true;
}

std::string LunarTopology::display_province_name(uint16_t prov_id, bool is_zh) const {
    const LunarProvince* pr = province(prov_id);
    if (!pr) return {};
    if (!pr->custom_name.empty()) return pr->custom_name;
    if (using_generated_names_) {
        const std::string& g = is_zh ? pr->generated_zh : pr->generated_en;
        if (!g.empty()) return g;
    }
    return is_zh ? pr->placeholder_zh : pr->placeholder_en;
}

std::string LunarTopology::display_state_name(uint16_t state_id, bool is_zh) const {
    const LunarState* st = state(state_id);
    if (!st) return {};
    if (!st->custom_name.empty()) return st->custom_name;
    if (using_generated_names_) {
        const std::string& g = is_zh ? st->generated_zh : st->generated_en;
        if (!g.empty()) return g;
    }
    return is_zh ? st->placeholder_zh : st->placeholder_en;
}

LunarCountryStats LunarTopology::compute_country_stats(const std::string& tag) const {
    LunarCountryStats out{};
    if (tag.empty()) return out;
    for (const auto& pr : provinces_) {
        if (pr.owner_tag == tag) {
            out.provinces++;
            out.resources.helium3     += pr.resources.helium3;
            out.resources.titanium    += pr.resources.titanium;
            out.resources.water_ice   += pr.resources.water_ice;
            out.resources.rare_earths += pr.resources.rare_earths;
            out.resources.solar_flux  += pr.resources.solar_flux;
        }
    }
    for (const auto& st : states_) {
        if (dominant_state_owner(st.id) == tag) {
            out.states_controlled++;
        }
    }
    return out;
}

LunarResources LunarTopology::compute_state_resources(uint16_t state_id) const {
    LunarResources sum{};
    const LunarState* st = state(state_id);
    if (!st) return sum;
    for (uint16_t pid : st->province_ids) {
        const auto& r = provinces_[pid - 1].resources;
        sum.helium3     += r.helium3;
        sum.titanium    += r.titanium;
        sum.water_ice   += r.water_ice;
        sum.rare_earths += r.rare_earths;
        sum.solar_flux  += r.solar_flux;
    }
    return sum;
}

std::string LunarTopology::dominant_state_owner(uint16_t state_id) const {
    const LunarState* st = state(state_id);
    if (!st || st->province_ids.empty()) return {};
    std::unordered_map<std::string, int> counts;
    for (uint16_t pid : st->province_ids) {
        const auto& owner = provinces_[pid - 1].owner_tag;
        if (!owner.empty()) counts[owner]++;
    }
    std::string best;
    int best_n = 0;
    for (const auto& kv : counts) {
        if (kv.second > best_n) {
            best_n = kv.second;
            best = kv.first;
        }
    }
    if (best_n * 2 >= static_cast<int>(st->province_ids.size())) {
        return best;
    }
    return {};
}

void LunarTopology::reset_to_default() {
    naming_seed_ = topology_seed_;
    using_generated_names_ = false;
    for (auto& pr : provinces_) {
        pr.owner_tag.clear();
        pr.owner_color_abgr = 0;
        pr.custom_name.clear();
        pr.generated_zh.clear();
        pr.generated_en.clear();
    }
    for (auto& st : states_) {
        st.custom_name.clear();
        st.generated_zh.clear();
        st.generated_en.clear();
    }
    mark_dirty();
}

std::string LunarTopology::serialize_json(double ephemeris_sim_time) const {
    try {
        nlohmann::json root;
        root["schema_version"] = 2;
        root["topology_seed"] = topology_seed_;
        root["naming_seed"] = naming_seed_;
        root["using_generated_names"] = using_generated_names_;
        root["ephemeris_sim_time"] = ephemeris_sim_time;

        nlohmann::json provs = nlohmann::json::object();
        for (const auto& pr : provinces_) {
            if (pr.owner_tag.empty() && pr.custom_name.empty() &&
                pr.generated_zh.empty() && pr.generated_en.empty()) {
                continue;
            }
            nlohmann::json entry = nlohmann::json::object();
            if (!pr.owner_tag.empty()) {
                entry["owner"] = pr.owner_tag;
                entry["color"] = pr.owner_color_abgr;
            }
            if (!pr.custom_name.empty())  entry["custom_name"] = pr.custom_name;
            if (!pr.generated_zh.empty()) entry["gen_zh"] = pr.generated_zh;
            if (!pr.generated_en.empty()) entry["gen_en"] = pr.generated_en;
            provs[std::to_string(pr.id)] = std::move(entry);
        }
        root["provinces"] = std::move(provs);

        nlohmann::json sts = nlohmann::json::object();
        for (const auto& st : states_) {
            if (st.custom_name.empty() && st.generated_zh.empty() && st.generated_en.empty()) continue;
            nlohmann::json entry = nlohmann::json::object();
            if (!st.custom_name.empty())  entry["custom_name"] = st.custom_name;
            if (!st.generated_zh.empty()) entry["gen_zh"] = st.generated_zh;
            if (!st.generated_en.empty()) entry["gen_en"] = st.generated_en;
            sts[std::to_string(st.id)] = std::move(entry);
        }
        root["states"] = std::move(sts);
        return root.dump(2);
    } catch (...) {
        return {};
    }
}

bool LunarTopology::deserialize_json(const std::string& json_utf8, double* out_ephemeris_sim_time) {
    try {
        nlohmann::json root = nlohmann::json::parse(json_utf8);
        if (!root.is_object()) return false;

        reset_to_default();
        if (out_ephemeris_sim_time) {
            *out_ephemeris_sim_time = 0.0;
            if (root.contains("ephemeris_sim_time") && root["ephemeris_sim_time"].is_number()) {
                const double t = root["ephemeris_sim_time"].get<double>();
                if (std::isfinite(t) && t >= 0.0) *out_ephemeris_sim_time = t;
            }
        }

        if (root.contains("naming_seed") && root["naming_seed"].is_number_unsigned()) {
            naming_seed_ = root["naming_seed"].get<uint64_t>();
        }
        if (root.contains("using_generated_names") && root["using_generated_names"].is_boolean()) {
            using_generated_names_ = root["using_generated_names"].get<bool>();
        }

        if (root.contains("provinces") && root["provinces"].is_object()) {
            for (const auto& kv : root["provinces"].items()) {
                const int pid_i = std::stoi(kv.key());
                if (pid_i <= 0 || pid_i > static_cast<int>(provinces_.size())) continue;
                auto& pr = provinces_[static_cast<size_t>(pid_i - 1)];
                const auto& e = kv.value();
                if (e.contains("owner") && e["owner"].is_string()) {
                    pr.owner_tag = e["owner"].get<std::string>();
                    if (e.contains("color") && e["color"].is_number_unsigned()) {
                        pr.owner_color_abgr = e["color"].get<uint32_t>();
                    } else if (const auto* preset = find_lunar_country_preset(pr.owner_tag)) {
                        pr.owner_color_abgr = preset->color_abgr;
                    } else {
                        pr.owner_color_abgr = hash_tag_color_abgr(pr.owner_tag);
                    }
                }
                if (e.contains("custom_name") && e["custom_name"].is_string()) pr.custom_name = e["custom_name"].get<std::string>();
                if (e.contains("gen_zh") && e["gen_zh"].is_string())           pr.generated_zh = e["gen_zh"].get<std::string>();
                if (e.contains("gen_en") && e["gen_en"].is_string())           pr.generated_en = e["gen_en"].get<std::string>();
            }
        }

        if (root.contains("states") && root["states"].is_object()) {
            for (const auto& kv : root["states"].items()) {
                const int sid_i = std::stoi(kv.key());
                if (sid_i <= 0 || sid_i > static_cast<int>(states_.size())) continue;
                auto& st = states_[static_cast<size_t>(sid_i - 1)];
                const auto& e = kv.value();
                if (e.contains("custom_name") && e["custom_name"].is_string()) st.custom_name = e["custom_name"].get<std::string>();
                if (e.contains("gen_zh") && e["gen_zh"].is_string())           st.generated_zh = e["gen_zh"].get<std::string>();
                if (e.contains("gen_en") && e["gen_en"].is_string())           st.generated_en = e["gen_en"].get<std::string>();
            }
        }
        mark_dirty();
        return true;
    } catch (...) {
        return false;
    }
}

bool LunarTopology::save_json(const std::string& path) const {
    try {
        const std::string dump = serialize_json(0.0);
        if (dump.empty()) return false;
        const std::filesystem::path p = std::filesystem::u8path(path);
        std::error_code ec;
        if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(dump.data(), static_cast<std::streamsize>(dump.size()));
        return out.good();
    } catch (...) {
        return false;
    }
}

bool LunarTopology::load_json(const std::string& path) {
    try {
        const std::filesystem::path p = std::filesystem::u8path(path);
        std::ifstream in(p, std::ios::binary);
        if (!in) return false;
        const std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        return deserialize_json(raw, nullptr);
    } catch (...) {
        return false;
    }
}

} // namespace pp
