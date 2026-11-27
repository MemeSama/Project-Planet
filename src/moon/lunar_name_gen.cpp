#include "moon/lunar_name_gen.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <unordered_set>

namespace pp {

namespace {

uint64_t next_u64(uint64_t& s) {
    uint64_t z = (s += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

float next_f01(uint64_t& s) {
    return static_cast<float>((next_u64(s) >> 40) & 0xFFFFFFu) / 16777216.0f;
}

std::string roman_numeral(int n) {
    static constexpr const char* kRomans[] = {
        "I", "II", "III", "IV", "V", "VI", "VII", "VIII", "IX", "X",
        "XI", "XII", "XIII", "XIV", "XV", "XVI", "XVII", "XVIII", "XIX", "XX"
    };
    if (n >= 1 && n <= 20) return kRomans[n - 1];
    return std::to_string(n);
}

std::string clean_spaces(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    bool prev_space = true;
    for (char c : in) {
        if (c == ' ' || c == '\t') {
            if (!prev_space) {
                out.push_back(' ');
                prev_space = true;
            }
        } else {
            out.push_back(c);
            prev_space = false;
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

void add_rules(std::unordered_map<std::string, std::vector<LunarNameGenerator::WeightedOption>>& dst,
               const std::string& key,
               const std::vector<std::string>& items,
               float weight = 1.0f) {
    auto& vec = dst[key];
    for (const auto& s : items) {
        vec.push_back({s, weight});
    }
}

} // namespace

LunarNameGenerator::LunarNameGenerator() {
    init_builtin_defaults();
}

const char* LunarNameGenerator::terrain_pack_key(LunarTerrain t) {
    switch (t) {
        case LunarTerrain::MarePlains:     return "mare_plains";
        case LunarTerrain::LunarHighlands: return "lunar_highlands";
        case LunarTerrain::ImpactCrater:   return "impact_crater";
        case LunarTerrain::RilleCanyon:    return "rille_canyon";
        case LunarTerrain::BasaltRidge:    return "basalt_ridge";
        case LunarTerrain::PolarIce:       return "polar_ice";
        default:                           return "lunar_highlands";
    }
}

void LunarNameGenerator::init_builtin_defaults() {
    packs_.clear();

    // Shared RimWorld-style symbol dictionary across all lunar packs
    auto& common = packs_["common"];
    add_rules(common.rules_zh, "dir", {
        "东", "西", "南", "北", "上", "下", "内", "外", "远", "近", "新", "古", "高", "深"
    });
    add_rules(common.rules_zh, "adj", {
        "寂静", "苍白", "玄武", "银灰", "霜陨", "微光", "暗影", "沉星", "孤月", "碎石",
        "冷铁", "辉光", "长夜", "晨昏", "曙光", "荒寂", "碧落", "尘雾", "寒潮", "赤铜",
        "青冥", "星尘", "沧溟", "天穹", "幽谷", "凛霜", "白曜", "玄晶", "铁砧", "明镜"
    });
    add_rules(common.rules_zh, "pioneer", {
        "阿波罗", "嫦娥", "玉兔", "加加林", "科罗廖夫", "冯布劳恩", "钱学森", "开普勒",
        "伽利略", "第谷", "哥白尼", "拉格朗日", "卡西尼", "赫歇尔", "哈勃", "祖冲之",
        "张衡", "郭守敬", "齐奥尔科夫", "奥尔德林", "阿姆斯特朗", "列昂诺夫", "瓦伦蒂娜",
        "特斯拉", "欧拉", "高斯", "牛顿", "麦哲伦", "万户", "羲和", "望舒", "桂宫"
    });
    add_rules(common.rules_zh, "myth", {
        "广寒", "清虚", "婵娟", "望舒", "寒蟾", "吴刚", "玄菟", "太阴", "塞勒涅",
        "阿尔忒弥斯", "赫卡忒", "许珀里翁", "普罗米修斯", "伊卡洛斯", "代达罗斯", "阿特拉斯"
    });
    add_rules(common.rules_zh, "code", {
        "甲", "乙", "丙", "丁", "戊", "己", "庚", "辛", "壬", "癸", "零一", "零二", "零三", "零七", "十一"
    });

    add_rules(common.rules_en, "dir", {
        "North", "South", "East", "West", "Upper", "Lower", "Inner", "Outer", "Far", "Near", "New", "Old"
    });
    add_rules(common.rules_en, "adj", {
        "Silent", "Ashen", "Basalt", "Silver", "Frost", "Glimmer", "Umbral", "Starfall", "Solitary", "Regolith",
        "Coldiron", "Luminous", "Longnight", "Terminator", "Dawn", "Barren", "Dust", "Obsidian", "Pale", "Radiant",
        "Cinder", "Iron", "Crystal", "Lunar", "Twilight", "Gilded", "Shattered", "Veiled", "Sunken", "Quiet"
    });
    add_rules(common.rules_en, "pioneer", {
        "Apollo", "Chang'e", "Yutu", "Gagarin", "Korolev", "Tsiolkovsky", "Qian", "Kepler",
        "Galileo", "Tycho", "Copernicus", "Lagrange", "Cassini", "Herschel", "Hubble", "Zu",
        "Zhang", "Guo", "Aldrin", "Armstrong", "Leonov", "Tereshkova", "Euler", "Gauss",
        "Newton", "Brahe", "Halley", "Sagan", "Lovell", "Collins", "Komarov", "Wanhu"
    });
    add_rules(common.rules_en, "myth", {
        "Selene", "Artemis", "Cynthia", "Phoebe", "Hyperion", "Prometheus", "Icarus", "Daedalus",
        "Atlas", "Guanghan", "Wangshu", "Luna", "Hecate", "Endymion", "Orion", "Aether"
    });
    add_rules(common.rules_en, "code", {
        "Alpha", "Beta", "Gamma", "Delta", "Epsilon", "Zeta", "Sigma", "Omega", "Prime", "Seven", "Nine"
    });

    // 1. Mare Plains
    {
        auto& p = packs_["mare_plains"];
        add_rules(p.rules_zh, "root", {
            "[adj][mare_noun]", "[dir][pioneer][mare_noun]", "[myth][mare_noun]",
            "[pioneer]玄海[sub]", "[adj]月海[code]区"
        });
        add_rules(p.rules_zh, "mare_noun", {"月海", "玄原", "熔岩坪", "暗原", "静滩", "玄湾", "尘海", "银原"});
        add_rules(p.rules_zh, "sub", {"平滩", "矿原", "前哨坪", "着陆原", "氦原"});

        add_rules(p.rules_en, "root", {
            "[adj] [mare_noun]", "[pioneer] [mare_noun]", "[dir] [myth] [mare_noun]",
            "Mare [pioneer]", "Sinus [adj]"
        });
        add_rules(p.rules_en, "mare_noun", {"Mare", "Flats", "Basalt Plain", "Lava Sea", "Bay", "Expanse", "Steppe", "Lowlands"});
    }

    // 2. Lunar Highlands
    {
        auto& p = packs_["lunar_highlands"];
        add_rules(p.rules_zh, "root", {
            "[adj][high_noun]", "[pioneer][high_noun]", "[dir][adj][high_noun]", "[myth]高地[code]"
        });
        add_rules(p.rules_zh, "high_noun", {"高地", "白台地", "古原", "斜长岩坪", "星台", "丘陵", "高原", "苍原"});

        add_rules(p.rules_en, "root", {
            "[adj] [high_noun]", "[pioneer] [high_noun]", "[dir] [pioneer] Uplands", "Terra [myth]"
        });
        add_rules(p.rules_en, "high_noun", {"Highlands", "Plateau", "Terrae", "Uplands", "Tableland", "Heights", "Downs"});
    }

    // 3. Impact Crater
    {
        auto& p = packs_["impact_crater"];
        add_rules(p.rules_zh, "root", {
            "[pioneer][crater_noun]", "[adj][crater_noun]", "[dir][pioneer]环壁", "[myth][crater_noun]"
        });
        add_rules(p.rules_zh, "crater_noun", {"环形山", "陨击坑", "深坑", "撞击盆", "辐射坑", "环壁", "天坑", "焦坑"});

        add_rules(p.rules_en, "root", {
            "[pioneer] [crater_noun]", "[adj] [crater_noun]", "[dir] [pioneer] Rim", "[myth] [crater_noun]"
        });
        add_rules(p.rules_en, "crater_noun", {"Crater", "Basin", "Caldera", "Ringwall", "Impact", "Hollow", "Pit"});
    }

    // 4. Rille Canyon
    {
        auto& p = packs_["rille_canyon"];
        add_rules(p.rules_zh, "root", {
            "[adj][rille_noun]", "[pioneer][rille_noun]", "[dir][adj]月溪", "[myth]裂隙"
        });
        add_rules(p.rules_zh, "rille_noun", {"月溪", "大裂谷", "地堑", "熔岩管", "深沟", "暗峡", "断层带", "幽涧"});

        add_rules(p.rules_en, "root", {
            "[pioneer] [rille_noun]", "[adj] [rille_noun]", "Rima [pioneer]", "Vallis [myth]"
        });
        add_rules(p.rules_en, "rille_noun", {"Rille", "Canyon", "Trench", "Chasma", "Rift", "Gorge", "Fissure"});
    }

    // 5. Basalt Ridge
    {
        auto& p = packs_["basalt_ridge"];
        add_rules(p.rules_zh, "root", {
            "[adj][ridge_noun]", "[pioneer][ridge_noun]", "[dir][myth]山脉", "[pioneer]皱脊"
        });
        add_rules(p.rules_zh, "ridge_noun", {"山脉", "玄武脊", "皱脊", "断崖", "孤峰", "绝壁", "天脊", "铁岭"});

        add_rules(p.rules_en, "root", {
            "Montes [pioneer]", "[adj] [ridge_noun]", "[pioneer] [ridge_noun]", "Dorsum [myth]"
        });
        add_rules(p.rules_en, "ridge_noun", {"Ridge", "Mountains", "Massif", "Escarpment", "Peaks", "Spire", "Crags"});
    }

    // 6. Polar Ice
    {
        auto& p = packs_["polar_ice"];
        add_rules(p.rules_zh, "root", {
            "[adj][ice_noun]", "[pioneer][ice_noun]", "[myth]极冠", "永夜[ice_noun]"
        });
        add_rules(p.rules_zh, "ice_noun", {"冰原", "永暗坑", "霜井", "极冠", "寒潭", "永昼峰", "冻原", "冰脊"});

        add_rules(p.rules_en, "root", {
            "[adj] [ice_noun]", "[pioneer] [ice_noun]", "Eternal [ice_noun]", "[myth] Polar Shelf"
        });
        add_rules(p.rules_en, "ice_noun", {"Icefield", "Frostwell", "Shadow Pit", "Polar Cap", "Glacier", "Permafrost", "Peak of Light"});
    }

    // 7. Strategic State pack
    {
        auto& p = packs_["state"];
        add_rules(p.rules_zh, "root", {
            "[myth][state_noun]", "[pioneer][state_noun]", "[adj][state_noun]", "[dir][pioneer]特区"
        });
        add_rules(p.rules_zh, "state_noun", {"盆地", "战略区", "月区", "高原区", "采矿带", "前哨区", "环带", "大区"});

        add_rules(p.rules_en, "root", {
            "[myth] [state_noun]", "[pioneer] [state_noun]", "[adj] [state_noun]", "[dir] [pioneer] Sector"
        });
        add_rules(p.rules_en, "state_noun", {"Basin", "Reach", "Sector", "Expanse", "Quadrant", "Dominion", "Marches", "District"});
    }
}

bool LunarNameGenerator::load_rulepacks_json(const std::string& json_path) {
    try {
        std::ifstream in(std::filesystem::u8path(json_path), std::ios::binary);
        if (!in) return false;
        nlohmann::json root = nlohmann::json::parse(in);
        if (!root.is_object() || !root.contains("packs") || !root["packs"].is_object()) {
            return false;
        }
        auto parse_lang = [](const nlohmann::json& jlang,
                             std::unordered_map<std::string, std::vector<WeightedOption>>& dst) {
            if (!jlang.is_object()) return;
            for (const auto& kv : jlang.items()) {
                if (!kv.value().is_array()) continue;
                std::vector<WeightedOption> opts;
                for (const auto& item : kv.value()) {
                    if (item.is_string()) {
                        opts.push_back({item.get<std::string>(), 1.0f});
                    } else if (item.is_object() && item.contains("text") && item["text"].is_string()) {
                        float w = item.value("weight", 1.0f);
                        opts.push_back({item["text"].get<std::string>(), std::max(0.01f, w)});
                    }
                }
                if (!opts.empty()) dst[kv.key()] = std::move(opts);
            }
        };

        for (const auto& pkv : root["packs"].items()) {
            if (!pkv.value().is_object()) continue;
            auto& pack = packs_[pkv.key()];
            if (pkv.value().contains("zh")) parse_lang(pkv.value()["zh"], pack.rules_zh);
            if (pkv.value().contains("en")) parse_lang(pkv.value()["en"], pack.rules_en);
        }
        loaded_external_ = true;
        return true;
    } catch (...) {
        return false;
    }
}

std::string LunarNameGenerator::expand_recursive(
    const std::unordered_map<std::string, std::vector<WeightedOption>>& local,
    const std::unordered_map<std::string, std::vector<WeightedOption>>& shared,
    const std::string& expr,
    uint64_t& rng,
    int depth) const {
    if (depth > 8) return expr;

    std::string out;
    out.reserve(expr.size() + 16);
    size_t i = 0;
    while (i < expr.size()) {
        if (expr[i] == '[') {
            const size_t close = expr.find(']', i + 1);
            if (close != std::string::npos) {
                const std::string sym = expr.substr(i + 1, close - i - 1);
                const std::vector<WeightedOption>* pool = nullptr;
                auto lit = local.find(sym);
                if (lit != local.end() && !lit->second.empty()) {
                    pool = &lit->second;
                } else {
                    auto sit = shared.find(sym);
                    if (sit != shared.end() && !sit->second.empty()) {
                        pool = &sit->second;
                    }
                }
                if (pool) {
                    float total_w = 0.0f;
                    for (const auto& opt : *pool) total_w += std::max(0.01f, opt.weight);
                    float pick = next_f01(rng) * total_w;
                    const std::string* chosen = &(*pool)[0].text;
                    for (const auto& opt : *pool) {
                        pick -= std::max(0.01f, opt.weight);
                        if (pick <= 0.0f) {
                            chosen = &opt.text;
                            break;
                        }
                    }
                    out += expand_recursive(local, shared, *chosen, rng, depth + 1);
                } else {
                    out += sym;
                }
                i = close + 1;
                continue;
            }
        }
        out.push_back(expr[i]);
        ++i;
    }
    return out;
}

std::string LunarNameGenerator::expand_rule(const std::string& pack_key,
                                            const std::string& start_symbol,
                                            bool is_zh,
                                            uint64_t seed) const {
    static const std::unordered_map<std::string, std::vector<WeightedOption>> kEmpty;
    auto pit = packs_.find(pack_key);
    auto cit = packs_.find("common");
    const auto& local = (pit != packs_.end()) ? (is_zh ? pit->second.rules_zh : pit->second.rules_en) : kEmpty;
    const auto& shared = (cit != packs_.end()) ? (is_zh ? cit->second.rules_zh : cit->second.rules_en) : kEmpty;
    uint64_t rng = seed ^ (is_zh ? 0x243F6A8885A308D3ULL : 0x13198A2E03707344ULL);
    const std::string expanded = expand_recursive(local, shared, "[" + start_symbol + "]", rng, 0);
    return clean_spaces(expanded);
}

void LunarNameGenerator::generate_all(LunarTopology& topo, uint64_t campaign_seed) const {
    std::unordered_set<std::string> used_zh;
    std::unordered_set<std::string> used_en;

    auto gen_unique = [&](const std::string& pack, bool is_zh, uint64_t base_seed,
                          std::unordered_set<std::string>& used) -> std::string {
        for (uint64_t attempt = 0; attempt < 24; ++attempt) {
            std::string candidate = expand_rule(pack, "root", is_zh,
                base_seed ^ (attempt * 0x9E3779B97F4A7C15ULL));
            if (!candidate.empty() && used.insert(candidate).second) {
                return candidate;
            }
        }
        std::string base = expand_rule(pack, "root", is_zh, base_seed);
        for (int n = 2; n < 64; ++n) {
            std::string suffixed = is_zh ? (base + "·" + roman_numeral(n)) : (base + " " + roman_numeral(n));
            if (used.insert(suffixed).second) return suffixed;
        }
        return base;
    };

    // 1. Generate names for ALL lunar states (works for any count / non-contiguous state IDs from states/*.txt!)
    std::vector<uint16_t> sids;
    sids.reserve(topo.states().size());
    for (const auto& st : topo.states()) sids.push_back(st.id);
    for (uint16_t sid : sids) {
        if (LunarState* st = topo.state_mut(sid)) {
            const uint64_t sseed = campaign_seed ^ (static_cast<uint64_t>(sid) * 0xBF58476D1CE4E5B9ULL);
            st->generated_zh = gen_unique("state", true, sseed, used_zh);
            st->generated_en = gen_unique("state", false, sseed, used_en);
        }
    }

    // 2. Generate names for ALL lunar provinces using terrain-specific RimWorld rulepacks
    std::vector<uint16_t> pids;
    pids.reserve(topo.provinces().size());
    for (const auto& pr : topo.provinces()) pids.push_back(pr.id);
    for (uint16_t pid : pids) {
        if (LunarProvince* pr = topo.province_mut(pid)) {
            const char* pkey = terrain_pack_key(pr->terrain);
            const uint64_t pseed = campaign_seed ^ (static_cast<uint64_t>(pid) * 0x94D049BB133111EBULL) ^ 0x4C554E4152ULL;
            pr->generated_zh = gen_unique(pkey, true, pseed, used_zh);
            pr->generated_en = gen_unique(pkey, false, pseed, used_en);
        }
    }

    topo.set_naming_seed(campaign_seed);
    topo.set_using_generated_names(true);
}

void LunarNameGenerator::restore_placeholder_names(LunarTopology& topo) {
    topo.set_using_generated_names(false);
}

} // namespace pp
