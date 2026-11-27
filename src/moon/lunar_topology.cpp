#include "moon/lunar_topology.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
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

const char* lunar_terrain_csv_name(LunarTerrain t) {
    switch (t) {
        case LunarTerrain::MarePlains:     return "mare";
        case LunarTerrain::LunarHighlands: return "highlands";
        case LunarTerrain::ImpactCrater:   return "crater";
        case LunarTerrain::RilleCanyon:    return "rille";
        case LunarTerrain::BasaltRidge:    return "ridge";
        case LunarTerrain::PolarIce:       return "polar_ice";
        default:                           return "highlands";
    }
}

LunarTerrain parse_lunar_terrain_csv_name(const std::string& name) {
    std::string low;
    low.reserve(name.size());
    for (char c : name) {
        if (!std::isspace(static_cast<unsigned char>(c))) {
            low.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
    }
    if (low == "mare" || low == "mare_plains" || low == "plains" || low == "flatlands") {
        return LunarTerrain::MarePlains;
    }
    if (low == "crater" || low == "impact_crater" || low == "desert" || low == "wasteland") {
        return LunarTerrain::ImpactCrater;
    }
    if (low == "rille" || low == "rille_canyon" || low == "canyon" || low == "marsh" || low == "urban" || low == "jungle") {
        return LunarTerrain::RilleCanyon;
    }
    if (low == "ridge" || low == "basalt_ridge" || low == "forest" || low == "woods") {
        return LunarTerrain::BasaltRidge;
    }
    if (low == "polar_ice" || low == "polar" || low == "ice" || low == "glacier" || low == "tundra" || low == "snow" || low == "arctic") {
        return LunarTerrain::PolarIce;
    }
    return LunarTerrain::LunarHighlands;
}

namespace {

uint32_t pack_rgb_key(uint8_t r, uint8_t g, uint8_t b) {
    return (static_cast<uint32_t>(r) << 16) | (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
}

void assign_unique_province_rgb(uint16_t id, std::unordered_set<uint32_t>& used_keys,
                                uint8_t& out_r, uint8_t& out_g, uint8_t& out_b) {
    uint64_t s = static_cast<uint64_t>(id) * 0x9E3779B97F4A7C15ULL + 0x517CC1B727220A95ULL;
    for (int attempt = 0; attempt < 256; ++attempt) {
        const uint64_t h = splitmix64(s);
        const uint8_t r = static_cast<uint8_t>(24u + (h & 0xDFu));
        const uint8_t g = static_cast<uint8_t>(24u + ((h >> 8) & 0xDFu));
        const uint8_t b = static_cast<uint8_t>(24u + ((h >> 16) & 0xDFu));
        const uint32_t k = pack_rgb_key(r, g, b);
        if (k != 0u && used_keys.insert(k).second) {
            out_r = r; out_g = g; out_b = b;
            return;
        }
    }
    out_r = static_cast<uint8_t>((id & 0xFFu) | 1u);
    out_g = static_cast<uint8_t>(((id >> 8) & 0xFFu) + 32u);
    out_b = 128u;
    used_keys.insert(pack_rgb_key(out_r, out_g, out_b));
}

bool read_u16_le(const uint8_t* p, uint16_t& out) {
    out = static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
    return true;
}

bool read_u32_le(const uint8_t* p, uint32_t& out) {
    out = static_cast<uint32_t>(p[0]) |
          (static_cast<uint32_t>(p[1]) << 8) |
          (static_cast<uint32_t>(p[2]) << 16) |
          (static_cast<uint32_t>(p[3]) << 24);
    return true;
}

std::string path_to_utf8_str(const std::filesystem::path& p) {
    const auto u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

// Pure C++20 uncompressed BI_RGB BMP reader (8-bit paletted/grayscale, 24-bit RGB, 32-bit BGRA).
// Always outputs top-down tightly packed RGB24 (`out_w * out_h * 3` bytes).
bool read_bmp_rgb24(const std::filesystem::path& path,
                    int& out_w,
                    int& out_h,
                    std::vector<uint8_t>& out_rgb,
                    std::string* out_err) {
    auto fail = [&](const std::string& msg) {
        if (out_err) *out_err = msg;
        return false;
    };
    std::ifstream in(path, std::ios::binary);
    if (!in) return fail("Failed to open BMP: " + path_to_utf8_str(path));
    const std::vector<uint8_t> raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (raw.size() < 54u) return fail("BMP file too small: " + path_to_utf8_str(path));
    if (raw[0] != 'B' || raw[1] != 'M') return fail("Invalid BMP signature: " + path_to_utf8_str(path));

    uint32_t pixel_offset = 0, dib_size = 0, compression = 0, colors_used = 0;
    uint32_t w_u = 0, h_u = 0;
    uint16_t planes = 0, bpp = 0;
    read_u32_le(&raw[10], pixel_offset);
    read_u32_le(&raw[14], dib_size);
    read_u32_le(&raw[18], w_u);
    read_u32_le(&raw[22], h_u);
    read_u16_le(&raw[26], planes);
    read_u16_le(&raw[28], bpp);
    read_u32_le(&raw[30], compression);
    if (dib_size >= 40u) read_u32_le(&raw[46], colors_used);

    const int32_t width = static_cast<int32_t>(w_u);
    const int32_t height_signed = static_cast<int32_t>(h_u);
    const bool top_down = (height_signed < 0);
    const int32_t height = top_down ? -height_signed : height_signed;
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384) {
        return fail("Unsupported BMP dimensions");
    }
    if (compression != 0u && !(compression == 3u && bpp == 32u)) {
        return fail("Compressed BMP is not supported (use uncompressed 24-bit or 8-bit BI_RGB BMP)");
    }
    if (bpp != 24u && bpp != 32u && bpp != 8u) {
        return fail("Unsupported BMP bit depth (expected 8, 24, or 32 bpp)");
    }

    const size_t bytes_per_px = bpp / 8u;
    const size_t row_stride = ((static_cast<size_t>(width) * bytes_per_px + 3u) / 4u) * 4u;
    if (pixel_offset >= raw.size() ||
        static_cast<size_t>(pixel_offset) + row_stride * static_cast<size_t>(height) > raw.size()) {
        return fail("Truncated BMP pixel data");
    }

    // Optional 8-bit palette
    std::array<uint8_t, 256 * 3> pal{};
    for (int i = 0; i < 256; ++i) {
        pal[static_cast<size_t>(i) * 3u + 0u] = static_cast<uint8_t>(i);
        pal[static_cast<size_t>(i) * 3u + 1u] = static_cast<uint8_t>(i);
        pal[static_cast<size_t>(i) * 3u + 2u] = static_cast<uint8_t>(i);
    }
    if (bpp == 8u) {
        const size_t pal_off = 14u + static_cast<size_t>(dib_size);
        const size_t pal_cnt = (colors_used > 0u && colors_used <= 256u) ? colors_used : 256u;
        if (pal_off + pal_cnt * 4u <= raw.size()) {
            for (size_t i = 0; i < pal_cnt; ++i) {
                pal[i * 3u + 0u] = raw[pal_off + i * 4u + 2u]; // R
                pal[i * 3u + 1u] = raw[pal_off + i * 4u + 1u]; // G
                pal[i * 3u + 2u] = raw[pal_off + i * 4u + 0u]; // B
            }
        }
    }

    out_w = width;
    out_h = height;
    out_rgb.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 3u);
    for (int y = 0; y < height; ++y) {
        const int src_y = top_down ? y : (height - 1 - y);
        const uint8_t* src_row = raw.data() + pixel_offset + static_cast<size_t>(src_y) * row_stride;
        uint8_t* dst_row = out_rgb.data() + static_cast<size_t>(y) * static_cast<size_t>(width) * 3u;
        if (bpp == 24u) {
            for (int x = 0; x < width; ++x) {
                dst_row[x * 3 + 0] = src_row[x * 3 + 2]; // R
                dst_row[x * 3 + 1] = src_row[x * 3 + 1]; // G
                dst_row[x * 3 + 2] = src_row[x * 3 + 0]; // B
            }
        } else if (bpp == 32u) {
            for (int x = 0; x < width; ++x) {
                dst_row[x * 3 + 0] = src_row[x * 4 + 2]; // R
                dst_row[x * 3 + 1] = src_row[x * 4 + 1]; // G
                dst_row[x * 3 + 2] = src_row[x * 4 + 0]; // B
            }
        } else {
            for (int x = 0; x < width; ++x) {
                const uint8_t idx = src_row[x];
                dst_row[x * 3 + 0] = pal[static_cast<size_t>(idx) * 3u + 0u];
                dst_row[x * 3 + 1] = pal[static_cast<size_t>(idx) * 3u + 1u];
                dst_row[x * 3 + 2] = pal[static_cast<size_t>(idx) * 3u + 2u];
            }
        }
    }
    return true;
}

bool write_bmp_rgb24(const std::filesystem::path& path,
                     int w,
                     int h,
                     const std::vector<uint8_t>& rgb_top_down,
                     std::string* out_err) {
    auto fail = [&](const std::string& msg) {
        if (out_err) *out_err = msg;
        return false;
    };
    if (w <= 0 || h <= 0 || rgb_top_down.size() < static_cast<size_t>(w) * static_cast<size_t>(h) * 3u) {
        return fail("Invalid RGB buffer for BMP write");
    }
    const size_t row_stride = ((static_cast<size_t>(w) * 3u + 3u) / 4u) * 4u;
    const uint32_t img_bytes = static_cast<uint32_t>(row_stride * static_cast<size_t>(h));
    const uint32_t file_size = 54u + img_bytes;

    uint8_t hdr[54]{};
    hdr[0] = 'B'; hdr[1] = 'M';
    auto put32 = [&](size_t off, uint32_t v) {
        hdr[off + 0] = static_cast<uint8_t>(v & 0xFFu);
        hdr[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
        hdr[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
        hdr[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    };
    auto put16 = [&](size_t off, uint16_t v) {
        hdr[off + 0] = static_cast<uint8_t>(v & 0xFFu);
        hdr[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    };
    put32(2, file_size);
    put32(10, 54u);
    put32(14, 40u);
    put32(18, static_cast<uint32_t>(w));
    put32(22, static_cast<uint32_t>(h)); // Standard bottom-up BMP (100% HOI4 compatible)
    put16(26, 1u);
    put16(28, 24u);
    put32(30, 0u);
    put32(34, img_bytes);
    put32(38, 2835u);
    put32(42, 2835u);

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return fail("Failed creating BMP: " + path_to_utf8_str(path));
    out.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
    std::vector<uint8_t> row_buf(row_stride, 0u);
    for (int y = h - 1; y >= 0; --y) {
        const uint8_t* src = rgb_top_down.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 3u;
        for (int x = 0; x < w; ++x) {
            row_buf[x * 3 + 0] = src[x * 3 + 2]; // B
            row_buf[x * 3 + 1] = src[x * 3 + 1]; // G
            row_buf[x * 3 + 2] = src[x * 3 + 0]; // R
        }
        out.write(reinterpret_cast<const char*>(row_buf.data()), static_cast<std::streamsize>(row_stride));
    }
    return out.good() ? true : fail("Failed writing BMP rows");
}

std::string ascii_lower(const std::string& s) {
    std::string out = s;
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string trim_ws(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1u]))) --b;
    return s.substr(a, b - a);
}

std::vector<std::string> tokenize_state_txt(const std::string& text) {
    std::vector<std::string> toks;
    size_t i = 0;
    const size_t n = text.size();
    if (n >= 3u && static_cast<unsigned char>(text[0]) == 0xEFu &&
        static_cast<unsigned char>(text[1]) == 0xBBu &&
        static_cast<unsigned char>(text[2]) == 0xBFu) {
        i = 3u;
    }
    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (std::isspace(c)) { ++i; continue; }
        if (c == '#') { while (i < n && text[i] != '\n') ++i; continue; }
        if (c == '{' || c == '}' || c == '=') { toks.emplace_back(1, static_cast<char>(c)); ++i; continue; }
        if (c == '"') {
            ++i;
            std::string s;
            while (i < n && text[i] != '"') {
                if (text[i] == '\\' && i + 1u < n) ++i;
                s.push_back(text[i++]);
            }
            if (i < n && text[i] == '"') ++i;
            toks.push_back(std::move(s));
            continue;
        }
        size_t s0 = i;
        while (i < n) {
            const unsigned char c2 = static_cast<unsigned char>(text[i]);
            if (std::isspace(c2) || c2 == '#' || c2 == '{' || c2 == '}' || c2 == '=' || c2 == '"') break;
            ++i;
        }
        toks.push_back(text.substr(s0, i - s0));
    }
    return toks;
}

LunarResources roll_geological_resources(uint64_t seed, uint16_t prov_id, LunarTerrain terrain) {
    uint64_t prng = seed ^ (static_cast<uint64_t>(prov_id) * 0x9E3779B97F4A7C15ULL);
    auto roll = [&](int lo, int hi) -> int {
        return lo + static_cast<int>(splitmix64(prng) % static_cast<uint64_t>(hi - lo + 1));
    };
    LunarResources r{};
    switch (terrain) {
        case LunarTerrain::MarePlains:     r = {roll(6, 16), roll(5, 14), roll(0, 2),  roll(2, 6),  roll(4, 8)};  break;
        case LunarTerrain::PolarIce:       r = {roll(1, 5),  roll(2, 6),  roll(10, 22),roll(2, 5),  roll(8, 16)}; break;
        case LunarTerrain::ImpactCrater:   r = {roll(3, 8),  roll(6, 15), roll(1, 5),  roll(7, 18), roll(3, 7)};  break;
        case LunarTerrain::RilleCanyon:    r = {roll(5, 13), roll(4, 10), roll(2, 7),  roll(6, 14), roll(2, 5)};  break;
        case LunarTerrain::BasaltRidge:    r = {roll(2, 6),  roll(8, 18), roll(0, 2),  roll(4, 10), roll(7, 15)}; break;
        case LunarTerrain::LunarHighlands:
        default:                           r = {roll(2, 7),  roll(3, 9),  roll(0, 3),  roll(3, 8),  roll(5, 11)}; break;
    }
    r.helium3     = std::max(0, r.helium3);
    r.titanium    = std::max(0, r.titanium);
    r.water_ice   = std::max(0, r.water_ice);
    r.rare_earths = std::max(0, r.rare_earths);
    r.solar_flux  = std::max(1, r.solar_flux);
    return r;
}

std::string slugify_filename(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            out.push_back(c);
        } else if (c == ' ' || c == '-' || c == '_') {
            if (!out.empty() && out.back() != '_') out.push_back('_');
        }
    }
    if (out.empty()) out = "Lunar_State";
    return out;
}

} // namespace

LunarTopology::LunarTopology() {
    init_default_country_roster();
    generate(0x19690720ULL);
}

void LunarTopology::init_default_country_roster() {
    std::vector<LunarCountryDef> defaults;
    for (const auto& p : lunar_country_presets()) {
        if (!p.tag || !p.tag[0]) continue;
        LunarCountryDef d{};
        d.tag = p.tag;
        d.name_utf8 = p.name_zh ? p.name_zh : p.tag;
        d.name_en = p.name_en ? p.name_en : p.tag;
        d.color_abgr = p.color_abgr;
        d.has_history = true;
        defaults.push_back(std::move(d));
    }
    set_country_roster(std::move(defaults));
}

void LunarTopology::set_country_roster(std::vector<LunarCountryDef> roster) {
    country_roster_.clear();
    country_tag_index_.clear();
    country_roster_.reserve(roster.size());
    for (auto& c : roster) {
        if (c.tag.empty()) continue;
        if (country_tag_index_.count(c.tag)) continue;
        if (c.name_utf8.empty()) c.name_utf8 = c.tag;
        if (c.name_en.empty()) c.name_en = c.name_utf8;
        if (c.color_abgr == 0u) c.color_abgr = hash_tag_color_abgr(c.tag);
        country_tag_index_[c.tag] = country_roster_.size();
        country_roster_.push_back(std::move(c));
    }
    // Refresh active colors of any already-claimed provinces to match the active mod's exact palette
    bool updated_any = false;
    for (auto& pr : provinces_) {
        if (!pr.owner_tag.empty()) {
            const uint32_t col = resolve_country_color_abgr(pr.owner_tag);
            if (pr.owner_color_abgr != col) {
                pr.owner_color_abgr = col;
                updated_any = true;
            }
        }
    }
    if (updated_any) mark_dirty();
}

const LunarCountryDef* LunarTopology::find_country(const std::string& tag) const {
    auto it = country_tag_index_.find(tag);
    if (it == country_tag_index_.end() || it->second >= country_roster_.size()) return nullptr;
    return &country_roster_[it->second];
}

uint32_t LunarTopology::resolve_country_color_abgr(const std::string& tag) const {
    if (tag.empty()) return 0u;
    if (const auto* c = find_country(tag)) return c->color_abgr;
    if (const auto* p = find_lunar_country_preset(tag)) return p->color_abgr;
    return hash_tag_color_abgr(tag);
}

std::string LunarTopology::resolve_country_display_name(const std::string& tag, bool is_zh) const {
    if (tag.empty()) return {};
    if (const auto* c = find_country(tag)) {
        if (is_zh) return !c->name_utf8.empty() ? c->name_utf8 : tag;
        return !c->name_en.empty() ? c->name_en : (!c->name_utf8.empty() ? c->name_utf8 : tag);
    }
    if (const auto* p = find_lunar_country_preset(tag)) {
        return is_zh ? p->name_zh : p->name_en;
    }
    return tag;
}

void LunarTopology::rebuild_id_indices() {
    max_prov_id_ = 0;
    for (const auto& pr : provinces_) {
        if (pr.id > max_prov_id_) max_prov_id_ = pr.id;
    }
    prov_idx_lut_.assign(static_cast<size_t>(max_prov_id_) + 1u, UINT32_MAX);
    for (size_t i = 0; i < provinces_.size(); ++i) {
        prov_idx_lut_[provinces_[i].id] = static_cast<uint32_t>(i);
    }

    max_state_id_ = 0;
    for (const auto& st : states_) {
        if (st.id > max_state_id_) max_state_id_ = st.id;
    }
    state_idx_lut_.assign(static_cast<size_t>(max_state_id_) + 1u, UINT32_MAX);
    for (size_t i = 0; i < states_.size(); ++i) {
        state_idx_lut_[states_[i].id] = static_cast<uint32_t>(i);
    }
}

float LunarTopology::sample_height_at_dir(const Vec3& unit_dir, float& out_mare, float& out_crater) const {
    const float proc_h = sample_lunar_height_and_mare(unit_dir, out_mare, out_crater);
    if (!has_custom_heightmap()) return proc_h;
    const Vec2 uv = dir_to_equirect_uv(unit_dir);
    const float fx = (uv.x - std::floor(uv.x)) * static_cast<float>(heightmap_w_);
    const float fy = clampf(uv.y, 0.0f, 0.99999f) * static_cast<float>(heightmap_h_ - 1);
    const int x0 = ((static_cast<int>(std::floor(fx)) % heightmap_w_) + heightmap_w_) % heightmap_w_;
    const int x1 = (x0 + 1) % heightmap_w_;
    const int y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, heightmap_h_ - 1);
    const int y1 = std::min(heightmap_h_ - 1, y0 + 1);
    const float tx = fx - std::floor(fx);
    const float ty = fy - std::floor(fy);
    const float h00 = heightmap_[static_cast<size_t>(y0) * heightmap_w_ + x0];
    const float h10 = heightmap_[static_cast<size_t>(y0) * heightmap_w_ + x1];
    const float h01 = heightmap_[static_cast<size_t>(y1) * heightmap_w_ + x0];
    const float h11 = heightmap_[static_cast<size_t>(y1) * heightmap_w_ + x1];
    return lerpf(lerpf(h00, h10, tx), lerpf(h01, h11, tx), ty);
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

    map_width_ = kMapWidth;
    map_height_ = kMapHeight;
    loaded_from_files_ = false;
    heightmap_.clear();
    heightmap_w_ = 0;
    heightmap_h_ = 0;

    // Assign deterministic unique HOI4 provinces.bmp RGB keys & state loc keys
    std::unordered_set<uint32_t> used_rgb;
    for (auto& pr : provinces_) {
        assign_unique_province_rgb(pr.id, used_rgb, pr.def_r, pr.def_g, pr.def_b);
    }
    for (auto& st : states_) {
        st.loc_key = "PP_MOON_STATE_" + std::to_string(st.id);
    }

    rebuild_id_indices();
    mark_dirty();
}

bool LunarTopology::load_from_hoi4_map_files(const std::string& provinces_bmp_path,
                                             const std::string& definition_csv_path,
                                             const std::vector<std::string>& state_txt_paths,
                                             const std::string& heightmap_bmp_path,
                                             const LocResolverFn& loc_resolver,
                                             std::string* out_err) {
    auto fail = [&](const std::string& msg) {
        if (out_err) *out_err = msg;
        return false;
    };
    if (provinces_bmp_path.empty() || definition_csv_path.empty()) {
        return fail("Missing provinces.bmp or definition.csv path");
    }

    // 1. Parse HOI4-format definition.csv (`id;r;g;b;type;coastal;terrain;continent`)
    struct CsvProvDef {
        uint16_t id = 0;
        uint8_t r = 0, g = 0, b = 0;
        bool playable = true;
        LunarTerrain terrain = LunarTerrain::LunarHighlands;
    };
    std::unordered_map<uint32_t, uint16_t> rgb_to_id;
    std::unordered_map<uint16_t, CsvProvDef> defs_by_id;
    {
        std::ifstream in(std::filesystem::u8path(definition_csv_path), std::ios::binary);
        if (!in) return fail("Failed opening definition.csv: " + definition_csv_path);
        std::string line;
        bool first_line = true;
        while (std::getline(in, line)) {
            if (first_line) {
                first_line = false;
                if (line.size() >= 3u && static_cast<unsigned char>(line[0]) == 0xEFu &&
                    static_cast<unsigned char>(line[1]) == 0xBBu &&
                    static_cast<unsigned char>(line[2]) == 0xBFu) {
                    line.erase(0, 3u);
                }
            }
            if (!line.empty() && line.back() == '\r') line.pop_back();
            line = trim_ws(line);
            if (line.empty() || line[0] == '#') continue;

            std::vector<std::string> cols;
            size_t pos = 0;
            while (pos <= line.size()) {
                size_t semi = line.find(';', pos);
                if (semi == std::string::npos) {
                    cols.push_back(trim_ws(line.substr(pos)));
                    break;
                }
                cols.push_back(trim_ws(line.substr(pos, semi - pos)));
                pos = semi + 1u;
            }
            if (cols.size() < 4u) continue;
            char* endp = nullptr;
            const long id_l = std::strtol(cols[0].c_str(), &endp, 10);
            if (!endp || *endp != '\0' || id_l <= 0 || id_l > 65535) continue;
            const long r_l = std::strtol(cols[1].c_str(), nullptr, 10);
            const long g_l = std::strtol(cols[2].c_str(), nullptr, 10);
            const long b_l = std::strtol(cols[3].c_str(), nullptr, 10);
            if (r_l < 0 || r_l > 255 || g_l < 0 || g_l > 255 || b_l < 0 || b_l > 255) continue;

            CsvProvDef def{};
            def.id = static_cast<uint16_t>(id_l);
            def.r = static_cast<uint8_t>(r_l);
            def.g = static_cast<uint8_t>(g_l);
            def.b = static_cast<uint8_t>(b_l);
            if (cols.size() >= 5u) {
                const std::string tp = ascii_lower(cols[4]);
                if (tp == "sea" || tp == "lake") def.playable = false;
            }
            if (cols.size() >= 7u && !cols[6].empty()) {
                def.terrain = parse_lunar_terrain_csv_name(cols[6]);
            }
            const uint32_t rgbk = pack_rgb_key(def.r, def.g, def.b);
            if (def.playable) {
                rgb_to_id[rgbk] = def.id;
                defs_by_id[def.id] = def;
            }
        }
    }
    if (defs_by_id.empty()) {
        return fail("definition.csv contained zero valid playable provinces");
    }

    // 2. Read provinces.bmp (24-bit / 32-bit uncompressed equirectangular BMP, any W x H)
    int w = 0, h = 0;
    std::vector<uint8_t> rgb;
    if (!read_bmp_rgb24(std::filesystem::u8path(provinces_bmp_path), w, h, rgb, out_err)) {
        return false;
    }

    const size_t total_px = static_cast<size_t>(w) * static_cast<size_t>(h);
    std::vector<uint16_t> new_id_map(total_px, 0u);
    size_t matched_px = 0;
    for (size_t i = 0; i < total_px; ++i) {
        const uint32_t k = pack_rgb_key(rgb[i * 3u + 0u], rgb[i * 3u + 1u], rgb[i * 3u + 2u]);
        auto it = rgb_to_id.find(k);
        if (it != rgb_to_id.end()) {
            new_id_map[i] = it->second;
            ++matched_px;
        }
    }
    if (matched_px == 0u) {
        return fail("provinces.bmp matched zero RGB colors from definition.csv");
    }

    // 1-pass anti-alias edge tolerance (fills stray unmapped single border pixels from nearest mapped neighbor)
    if (matched_px < total_px) {
        std::vector<uint16_t> fixed = new_id_map;
        for (int y = 0; y < h; ++y) {
            const size_t row = static_cast<size_t>(y) * static_cast<size_t>(w);
            for (int x = 0; x < w; ++x) {
                if (new_id_map[row + static_cast<size_t>(x)] != 0u) continue;
                const uint16_t cands[4] = {
                    new_id_map[row + static_cast<size_t>((x + w - 1) % w)],
                    new_id_map[row + static_cast<size_t>((x + 1) % w)],
                    (y > 0) ? new_id_map[row - static_cast<size_t>(w) + static_cast<size_t>(x)] : uint16_t{0},
                    (y + 1 < h) ? new_id_map[row + static_cast<size_t>(w) + static_cast<size_t>(x)] : uint16_t{0}
                };
                for (uint16_t c : cands) {
                    if (c != 0u) { fixed[row + static_cast<size_t>(x)] = c; break; }
                }
            }
        }
        new_id_map = std::move(fixed);
    }

    // 3. Accumulate spherical centroids, pixel areas, and 4-neighbor adjacency graph
    uint16_t max_pid = 0;
    for (const auto& kv : defs_by_id) {
        if (kv.first > max_pid) max_pid = kv.first;
    }
    std::vector<Vec3> centroid_acc(static_cast<size_t>(max_pid) + 1u, Vec3{0.0f, 0.0f, 0.0f});
    std::vector<uint32_t> area_acc(static_cast<size_t>(max_pid) + 1u, 0u);
    std::vector<std::unordered_set<uint16_t>> adj(static_cast<size_t>(max_pid) + 1u);

    for (int y = 0; y < h; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(h);
        const float phi = v * kPi;
        const float sin_p = std::sin(phi);
        const float cos_p = std::cos(phi);
        const size_t row = static_cast<size_t>(y) * static_cast<size_t>(w);
        for (int x = 0; x < w; ++x) {
            const uint16_t a = new_id_map[row + static_cast<size_t>(x)];
            if (a != 0u && a <= max_pid) {
                const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(w);
                const float theta = u * kTwoPi;
                const Vec3 dir{sin_p * std::cos(theta), cos_p, sin_p * std::sin(theta)};
                centroid_acc[a] += dir * std::max(0.05f, sin_p);
                area_acc[a] += 1u;
            }
            const uint16_t b = new_id_map[row + static_cast<size_t>((x + 1) % w)];
            if (a != 0u && b != 0u && a != b && a <= max_pid && b <= max_pid) {
                adj[a].insert(b);
                adj[b].insert(a);
            }
            if (y + 1 < h) {
                const uint16_t c = new_id_map[row + static_cast<size_t>(w) + static_cast<size_t>(x)];
                if (a != 0u && c != 0u && a != c && a <= max_pid && c <= max_pid) {
                    adj[a].insert(c);
                    adj[c].insert(a);
                }
            }
        }
    }

    std::vector<LunarProvince> new_provs;
    std::unordered_map<uint16_t, size_t> pid_to_idx;
    std::vector<uint16_t> sorted_pids;
    sorted_pids.reserve(defs_by_id.size());
    for (const auto& kv : defs_by_id) {
        if (area_acc[kv.first] > 0u) sorted_pids.push_back(kv.first);
    }
    std::sort(sorted_pids.begin(), sorted_pids.end());
    if (sorted_pids.empty()) {
        return fail("No provinces with non-zero area found in provinces.bmp");
    }

    new_provs.reserve(sorted_pids.size());
    for (uint16_t pid : sorted_pids) {
        const auto& def = defs_by_id[pid];
        LunarProvince pr{};
        pr.id = pid;
        pr.def_r = def.r;
        pr.def_g = def.g;
        pr.def_b = def.b;
        pr.terrain = def.terrain;
        pr.pixel_area = area_acc[pid];
        if (length(centroid_acc[pid]) > 1e-4f) {
            pr.center_dir = normalize(centroid_acc[pid]);
        }
        pr.lat_deg = std::asin(clampf(pr.center_dir.y, -1.0f, 1.0f)) / kDeg2Rad;
        pr.lon_deg = std::atan2(pr.center_dir.z, pr.center_dir.x) / kDeg2Rad;
        pr.neighbors.assign(adj[pid].begin(), adj[pid].end());
        std::sort(pr.neighbors.begin(), pr.neighbors.end());
        pr.resources = roll_geological_resources(topology_seed_, pid, pr.terrain);
        pid_to_idx[pid] = new_provs.size();
        new_provs.push_back(std::move(pr));
    }

    // 4. Parse HOI4-format history/states/*.txt files
    struct ParsedState {
        uint16_t id = 0;
        std::string name_key;
        std::string owner_tag;
        std::vector<uint16_t> provs;
        LunarResources resources{};
        bool has_resources = false;
    };
    std::vector<ParsedState> parsed_states;
    std::unordered_map<uint16_t, size_t> sid_to_parsed;

    for (const auto& spath : state_txt_paths) {
        std::ifstream in(std::filesystem::u8path(spath), std::ios::binary);
        if (!in) continue;
        const std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const auto toks = tokenize_state_txt(raw);

        int depth = 0;
        bool in_state = false;
        int state_depth = -1;
        int provs_depth = -1;
        int res_depth = -1;
        int hist_depth = -1;
        ParsedState cur{};

        auto commit_state = [&]() {
            if (cur.id == 0u || cur.provs.empty()) return;
            auto it = sid_to_parsed.find(cur.id);
            if (it != sid_to_parsed.end()) {
                parsed_states[it->second] = cur;
            } else {
                sid_to_parsed[cur.id] = parsed_states.size();
                parsed_states.push_back(cur);
            }
        };

        for (size_t i = 0; i < toks.size(); ++i) {
            const std::string& t = toks[i];
            if (t == "{") { ++depth; continue; }
            if (t == "}") {
                if (provs_depth == depth) provs_depth = -1;
                if (res_depth == depth) res_depth = -1;
                if (hist_depth == depth) hist_depth = -1;
                if (in_state && depth == state_depth) {
                    commit_state();
                    cur = ParsedState{};
                    in_state = false;
                    state_depth = -1;
                }
                if (depth > 0) --depth;
                continue;
            }
            if (!in_state && depth == 0 && ascii_lower(t) == "state" &&
                i + 2u < toks.size() && toks[i + 1u] == "=" && toks[i + 2u] == "{") {
                in_state = true;
                cur = ParsedState{};
                depth = 1;
                state_depth = 1;
                i += 2u;
                continue;
            }
            if (!in_state) continue;

            if (provs_depth != -1 && depth == provs_depth) {
                char* endp = nullptr;
                const long v = std::strtol(t.c_str(), &endp, 10);
                if (endp && *endp == '\0' && v > 0 && v <= 65535) {
                    cur.provs.push_back(static_cast<uint16_t>(v));
                }
                continue;
            }

            if (i + 2u < toks.size() && toks[i + 1u] == "=") {
                const std::string k = ascii_lower(t);
                const std::string& v = toks[i + 2u];
                if (v == "{") {
                    ++depth;
                    if (depth == state_depth + 1) {
                        if (k == "provinces") provs_depth = depth;
                        else if (k == "resources") res_depth = depth;
                        else if (k == "history") hist_depth = depth;
                    }
                    i += 2u;
                    continue;
                }
                if (depth == state_depth) {
                    if (k == "id") {
                        const long idv = std::strtol(v.c_str(), nullptr, 10);
                        if (idv > 0 && idv <= 65535) cur.id = static_cast<uint16_t>(idv);
                    } else if (k == "name") {
                        cur.name_key = v;
                    }
                } else if (res_depth != -1 && depth == res_depth) {
                    const int rv = std::max(0, static_cast<int>(std::strtod(v.c_str(), nullptr) + 0.5));
                    cur.has_resources = true;
                    if (k == "helium3" || k == "oil")               cur.resources.helium3 += rv;
                    else if (k == "titanium" || k == "steel")       cur.resources.titanium += rv;
                    else if (k == "water_ice" || k == "rubber")     cur.resources.water_ice += rv;
                    else if (k == "rare_earths" || k == "tungsten" || k == "chromium") cur.resources.rare_earths += rv;
                    else if (k == "solar_flux" || k == "aluminium") cur.resources.solar_flux += rv;
                } else if (hist_depth != -1 && depth == hist_depth) {
                    if (k == "owner" && v.size() == 3u) {
                        std::string up = v;
                        for (char& ch : up) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
                        cur.owner_tag = std::move(up);
                    }
                }
                i += 2u;
            }
        }
    }

    std::sort(parsed_states.begin(), parsed_states.end(), [](const ParsedState& a, const ParsedState& b) {
        return a.id < b.id;
    });

    std::vector<LunarState> new_states;
    std::unordered_set<uint16_t> assigned_pids;
    uint16_t highest_sid = 0;

    for (const auto& ps : parsed_states) {
        LunarState st{};
        st.id = ps.id;
        st.loc_key = ps.name_key.empty() ? ("PP_MOON_STATE_" + std::to_string(ps.id)) : ps.name_key;
        if (ps.id > highest_sid) highest_sid = ps.id;

        std::string resolved_name;
        if (loc_resolver && !st.loc_key.empty()) {
            resolved_name = loc_resolver(st.loc_key);
        }
        if (!resolved_name.empty()) {
            st.placeholder_zh = resolved_name;
            st.placeholder_en = resolved_name;
        } else if (ps.id >= 1 && ps.id <= kStateCount &&
                   (st.loc_key == "PP_MOON_STATE_" + std::to_string(ps.id))) {
            st.placeholder_zh = kStateSeeds[ps.id - 1u].zh;
            st.placeholder_en = kStateSeeds[ps.id - 1u].en;
        } else {
            st.placeholder_zh = st.loc_key;
            st.placeholder_en = st.loc_key;
        }

        Vec3 st_center{0.0f, 0.0f, 0.0f};
        for (uint16_t pid : ps.provs) {
            auto pit = pid_to_idx.find(pid);
            if (pit == pid_to_idx.end()) continue;
            if (!assigned_pids.insert(pid).second) continue;
            auto& pr = new_provs[pit->second];
            pr.state_id = st.id;
            pr.default_owner_tag = ps.owner_tag;
            if (!ps.owner_tag.empty()) {
                pr.owner_tag = ps.owner_tag;
                pr.owner_color_abgr = resolve_country_color_abgr(ps.owner_tag);
            }
            st.province_ids.push_back(pid);
            st_center += pr.center_dir * static_cast<float>(std::max<uint32_t>(1u, pr.pixel_area));
        }
        if (st.province_ids.empty()) continue;
        st.center_dir = (length(st_center) > 1e-4f) ? normalize(st_center) : new_provs[pid_to_idx[st.province_ids[0]]].center_dir;

        // If state defined explicit resources = { ... }, distribute proportionally across its provinces
        if (ps.has_resources && !st.province_ids.empty()) {
            const int npr = static_cast<int>(st.province_ids.size());
            auto dist = [&](int total, int idx) -> int {
                return (total / npr) + ((idx < (total % npr)) ? 1 : 0);
            };
            for (int i = 0; i < npr; ++i) {
                auto& pr = new_provs[pid_to_idx[st.province_ids[static_cast<size_t>(i)]]];
                pr.resources.helium3     = dist(ps.resources.helium3, i);
                pr.resources.titanium    = dist(ps.resources.titanium, i);
                pr.resources.water_ice   = dist(ps.resources.water_ice, i);
                pr.resources.rare_earths = dist(ps.resources.rare_earths, i);
                pr.resources.solar_flux  = std::max(1, dist(ps.resources.solar_flux, i));
            }
        }

        new_states.push_back(std::move(st));
    }

    // Group any provinces not listed in any state file into a safe fallback state
    std::vector<uint16_t> orphans;
    for (const auto& pr : new_provs) {
        if (pr.state_id == 0u) orphans.push_back(pr.id);
    }
    if (!orphans.empty()) {
        LunarState fb{};
        fb.id = static_cast<uint16_t>(highest_sid + 1u);
        fb.loc_key = "PP_MOON_STATE_" + std::to_string(fb.id);
        fb.placeholder_zh = "月面未编区";
        fb.placeholder_en = "Unassigned Lunar Sector";
        Vec3 cacc{0.0f, 0.0f, 0.0f};
        for (uint16_t pid : orphans) {
            auto& pr = new_provs[pid_to_idx[pid]];
            pr.state_id = fb.id;
            fb.province_ids.push_back(pid);
            cacc += pr.center_dir;
        }
        fb.center_dir = (length(cacc) > 1e-4f) ? normalize(cacc) : Vec3{0.0f, 1.0f, 0.0f};
        new_states.push_back(std::move(fb));
    }

    // Finalize dominant terrain, province placeholder names (honoring PP_MOON_PROV_<id> loc keys!), and landmarks
    for (size_t s = 0; s < new_states.size(); ++s) {
        auto& st = new_states[s];
        std::array<int, static_cast<size_t>(LunarTerrain::Count)> counts{};
        for (size_t li = 0; li < st.province_ids.size(); ++li) {
            auto& pr = new_provs[pid_to_idx[st.province_ids[li]]];
            counts[static_cast<size_t>(pr.terrain)]++;

            std::string prov_loc;
            if (loc_resolver) {
                prov_loc = loc_resolver("PP_MOON_PROV_" + std::to_string(pr.id));
            }
            if (!prov_loc.empty()) {
                pr.placeholder_zh = prov_loc;
                pr.placeholder_en = prov_loc;
            } else {
                pr.placeholder_zh = st.placeholder_zh + "·" + sector_suffix_zh(static_cast<int>(li));
                pr.placeholder_en = st.placeholder_en + " " + sector_suffix_en(static_cast<int>(li));
            }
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
            auto& cap = new_provs[pid_to_idx[st.province_ids[0]]];
            const uint32_t kind_idx = static_cast<uint32_t>(s % 4u);
            if (kind_idx == 0u)      cap.landmark = LunarLandmarkKind::Lander;
            else if (kind_idx == 1u) cap.landmark = LunarLandmarkKind::OutpostDome;
            else if (kind_idx == 2u) cap.landmark = LunarLandmarkKind::MassDriver;
            else                     cap.landmark = LunarLandmarkKind::LunarRover;
        }
    }

    // 5. Optional heightmap.bmp override
    std::vector<float> new_hm;
    int new_hm_w = 0, new_hm_h = 0;
    if (!heightmap_bmp_path.empty()) {
        std::vector<uint8_t> hm_rgb;
        std::string hm_err;
        if (read_bmp_rgb24(std::filesystem::u8path(heightmap_bmp_path), new_hm_w, new_hm_h, hm_rgb, &hm_err)) {
            new_hm.resize(static_cast<size_t>(new_hm_w) * static_cast<size_t>(new_hm_h));
            for (size_t i = 0; i < new_hm.size(); ++i) {
                const float lum = (0.299f * hm_rgb[i * 3u + 0u] +
                                   0.587f * hm_rgb[i * 3u + 1u] +
                                   0.114f * hm_rgb[i * 3u + 2u]) / 255.0f;
                new_hm[i] = clampf(lum, 0.0f, 1.0f);
            }
        }
    }

    // Commit atomically!
    provinces_ = std::move(new_provs);
    states_ = std::move(new_states);
    prov_id_map_ = std::move(new_id_map);
    map_width_ = w;
    map_height_ = h;
    heightmap_ = std::move(new_hm);
    heightmap_w_ = new_hm_w;
    heightmap_h_ = new_hm_h;
    loaded_from_files_ = true;
    using_generated_names_ = false;
    rebuild_id_indices();
    mark_dirty();
    return true;
}

bool LunarTopology::export_to_hoi4_map_files(const std::string& map_dir,
                                             const std::string& states_dir,
                                             std::string* out_err) const {
    auto fail = [&](const std::string& msg) {
        if (out_err) *out_err = msg;
        return false;
    };
    if (prov_id_map_.empty() || provinces_.empty() || states_.empty()) {
        return fail("Cannot export empty LunarTopology");
    }

    std::error_code ec;
    const std::filesystem::path mdir = std::filesystem::u8path(map_dir);
    const std::filesystem::path sdir = std::filesystem::u8path(states_dir);
    std::filesystem::create_directories(mdir, ec);
    if (ec) return fail("Failed creating map dir: " + map_dir);
    std::filesystem::create_directories(sdir, ec);
    if (ec) return fail("Failed creating states dir: " + states_dir);

    // Build RGB map from provinces_ def_r/def_g/def_b
    std::vector<uint8_t> rgb(static_cast<size_t>(map_width_) * static_cast<size_t>(map_height_) * 3u, 0u);
    for (size_t i = 0; i < prov_id_map_.size(); ++i) {
        if (const LunarProvince* pr = province(prov_id_map_[i])) {
            rgb[i * 3u + 0u] = pr->def_r;
            rgb[i * 3u + 1u] = pr->def_g;
            rgb[i * 3u + 2u] = pr->def_b;
        }
    }
    if (!write_bmp_rgb24(mdir / "provinces.bmp", map_width_, map_height_, rgb, out_err)) {
        return false;
    }

    // Write HOI4-format definition.csv
    {
        std::ofstream csv(mdir / "definition.csv", std::ios::binary | std::ios::trunc);
        if (!csv) return fail("Failed creating definition.csv");
        csv << "0;0;0;0;land;false;unknown;0\n";
        for (const auto& pr : provinces_) {
            csv << pr.id << ';'
                << static_cast<int>(pr.def_r) << ';'
                << static_cast<int>(pr.def_g) << ';'
                << static_cast<int>(pr.def_b) << ';'
                << "land;false;"
                << lunar_terrain_csv_name(pr.terrain) << ";1\n";
        }
        if (!csv.good()) return fail("Failed writing definition.csv");
    }

    // Write HOI4-format history/states/<id>-<slug>.txt
    for (const auto& st : states_) {
        const std::string fname = std::to_string(st.id) + "-" + slugify_filename(st.placeholder_en) + ".txt";
        std::ofstream sf(sdir / fname, std::ios::binary | std::ios::trunc);
        if (!sf) return fail("Failed creating state file: " + fname);
        const std::string loc_k = st.loc_key.empty() ? ("PP_MOON_STATE_" + std::to_string(st.id)) : st.loc_key;
        const LunarResources sres = compute_state_resources(st.id);
        const std::string dom_owner = dominant_state_owner(st.id);

        sf << "# Project Planet Lunar State #" << st.id << " (" << st.placeholder_zh << " / " << st.placeholder_en << ")\n";
        sf << "state = {\n";
        sf << "\tid = " << st.id << "\n";
        sf << "\tname = \"" << loc_k << "\"\n";
        sf << "\tmanpower = " << (static_cast<int>(st.province_ids.size()) * 1000) << "\n";
        sf << "\tstate_category = lunar_" << lunar_terrain_csv_name(st.dominant_terrain) << "\n";
        sf << "\tresources = {\n";
        sf << "\t\thelium3 = " << sres.helium3 << "\n";
        sf << "\t\ttitanium = " << sres.titanium << "\n";
        sf << "\t\twater_ice = " << sres.water_ice << "\n";
        sf << "\t\trare_earths = " << sres.rare_earths << "\n";
        sf << "\t\tsolar_flux = " << sres.solar_flux << "\n";
        sf << "\t}\n";
        sf << "\thistory = {\n";
        if (!dom_owner.empty()) {
            sf << "\t\towner = " << dom_owner << "\n";
        } else {
            sf << "\t\t# owner = USA  # Uncomment or set any active HOI4/Mod country TAG for starting lunar colonies\n";
        }
        sf << "\t}\n";
        sf << "\tprovinces = {\n\t\t";
        for (size_t i = 0; i < st.province_ids.size(); ++i) {
            if (i > 0u) sf << ' ';
            sf << st.province_ids[i];
        }
        sf << "\n\t}\n";
        sf << "}\n";
        if (!sf.good()) return fail("Failed writing state file: " + fname);
    }
    return true;
}

uint16_t LunarTopology::lookup_province_dir(const Vec3& unit_dir) const {
    const Vec2 uv = dir_to_equirect_uv(unit_dir);
    return lookup_province_uv(uv.x, uv.y);
}

uint16_t LunarTopology::lookup_province_uv(float u, float v) const {
    if (prov_id_map_.empty() || map_width_ <= 0 || map_height_ <= 0) return 0;
    float uw = u - std::floor(u);
    if (uw < 0.0f) uw += 1.0f;
    const int x = std::clamp(static_cast<int>(uw * static_cast<float>(map_width_)), 0, map_width_ - 1);
    const int y = std::clamp(static_cast<int>(clampf(v, 0.0f, 0.99999f) * static_cast<float>(map_height_)), 0, map_height_ - 1);
    return prov_id_map_[static_cast<size_t>(y) * static_cast<size_t>(map_width_) + static_cast<size_t>(x)];
}

const LunarProvince* LunarTopology::province(uint16_t id) const {
    if (id == 0 || id >= prov_idx_lut_.size()) return nullptr;
    const uint32_t idx = prov_idx_lut_[id];
    return (idx < provinces_.size()) ? &provinces_[idx] : nullptr;
}

LunarProvince* LunarTopology::province_mut(uint16_t id) {
    if (id == 0 || id >= prov_idx_lut_.size()) return nullptr;
    const uint32_t idx = prov_idx_lut_[id];
    return (idx < provinces_.size()) ? &provinces_[idx] : nullptr;
}

const LunarState* LunarTopology::state(uint16_t id) const {
    if (id == 0 || id >= state_idx_lut_.size()) return nullptr;
    const uint32_t idx = state_idx_lut_[id];
    return (idx < states_.size()) ? &states_[idx] : nullptr;
}

LunarState* LunarTopology::state_mut(uint16_t id) {
    if (id == 0 || id >= state_idx_lut_.size()) return nullptr;
    const uint32_t idx = state_idx_lut_[id];
    return (idx < states_.size()) ? &states_[idx] : nullptr;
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
    } else {
        pr->owner_color_abgr = resolve_country_color_abgr(tag);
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
        const LunarProvince* pr = province(pid);
        if (!pr) continue;
        const auto& r = pr->resources;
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
        const LunarProvince* pr = province(pid);
        if (pr && !pr->owner_tag.empty()) counts[pr->owner_tag]++;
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
        pr.owner_tag = pr.default_owner_tag;
        pr.owner_color_abgr = pr.owner_tag.empty() ? 0u : resolve_country_color_abgr(pr.owner_tag);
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
            const bool owner_differs = (pr.owner_tag != pr.default_owner_tag);
            if (!owner_differs && pr.owner_tag.empty() && pr.custom_name.empty() &&
                pr.generated_zh.empty() && pr.generated_en.empty()) {
                continue;
            }
            nlohmann::json entry = nlohmann::json::object();
            if (owner_differs || !pr.owner_tag.empty()) {
                entry["owner"] = pr.owner_tag;
                if (!pr.owner_tag.empty()) entry["color"] = pr.owner_color_abgr;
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
                if (pid_i <= 0 || pid_i > 65535) continue;
                LunarProvince* pr = province_mut(static_cast<uint16_t>(pid_i));
                if (!pr) continue;
                const auto& e = kv.value();
                if (e.contains("owner") && e["owner"].is_string()) {
                    pr->owner_tag = e["owner"].get<std::string>();
                    if (pr->owner_tag.empty()) {
                        pr->owner_color_abgr = 0u;
                    } else if (e.contains("color") && e["color"].is_number_unsigned()) {
                        pr->owner_color_abgr = e["color"].get<uint32_t>();
                    } else {
                        pr->owner_color_abgr = resolve_country_color_abgr(pr->owner_tag);
                    }
                }
                if (e.contains("custom_name") && e["custom_name"].is_string()) pr->custom_name = e["custom_name"].get<std::string>();
                if (e.contains("gen_zh") && e["gen_zh"].is_string())           pr->generated_zh = e["gen_zh"].get<std::string>();
                if (e.contains("gen_en") && e["gen_en"].is_string())           pr->generated_en = e["gen_en"].get<std::string>();
            }
        }

        if (root.contains("states") && root["states"].is_object()) {
            for (const auto& kv : root["states"].items()) {
                const int sid_i = std::stoi(kv.key());
                if (sid_i <= 0 || sid_i > 65535) continue;
                LunarState* st = state_mut(static_cast<uint16_t>(sid_i));
                if (!st) continue;
                const auto& e = kv.value();
                if (e.contains("custom_name") && e["custom_name"].is_string()) st->custom_name = e["custom_name"].get<std::string>();
                if (e.contains("gen_zh") && e["gen_zh"].is_string())           st->generated_zh = e["gen_zh"].get<std::string>();
                if (e.contains("gen_en") && e["gen_en"].is_string())           st->generated_en = e["gen_en"].get<std::string>();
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
