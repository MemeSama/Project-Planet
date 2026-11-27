#pragma once

#include "moon/lunar_topology.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace pp {

// RimWorld-inspired RulePack procedural grammar naming engine for Lunar Provinces & States.
// Supports terrain-specific weighted grammar rules in JSON, deterministic 64-bit campaign seeds,
// automatic collision deduplication, and bilingual (simp_chinese + english) generation.
class LunarNameGenerator {
public:
    struct WeightedOption {
        std::string text;
        float       weight = 1.0f;
    };

    struct RulePack {
        std::unordered_map<std::string, std::vector<WeightedOption>> rules_zh;
        std::unordered_map<std::string, std::vector<WeightedOption>> rules_en;
    };

    LunarNameGenerator();

    // Load or override rulepacks from assets/naming/lunar_rulepacks.json (keeps built-in fallback).
    bool load_rulepacks_json(const std::string& json_path);

    // Deterministically generates unique bilingual names for all 32 states and 280 provinces.
    // Switches topology to generated-name display mode (custom player renames still take priority).
    void generate_all(LunarTopology& topo, uint64_t campaign_seed) const;

    // Revert to curated selenographic placeholder names (clears generated mode without wiping custom names).
    static void restore_placeholder_names(LunarTopology& topo);

    // Expand a single rulepack token tree deterministically (exposed for testing & tooling).
    std::string expand_rule(const std::string& pack_key,
                            const std::string& start_symbol,
                            bool is_zh,
                            uint64_t seed) const;

    bool has_loaded_external_json() const { return loaded_external_; }

private:
    void init_builtin_defaults();
    std::string expand_recursive(const std::unordered_map<std::string, std::vector<WeightedOption>>& local,
                                 const std::unordered_map<std::string, std::vector<WeightedOption>>& shared,
                                 const std::string& expr,
                                 uint64_t& rng,
                                 int depth) const;
    static const char* terrain_pack_key(LunarTerrain t);

    std::unordered_map<std::string, RulePack> packs_;
    bool loaded_external_ = false;
};

} // namespace pp
