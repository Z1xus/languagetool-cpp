#pragma once

#include <filesystem>
#include <vector>

#include "pattern_model.hpp"

std::vector<GrammarRule> load_grammar(const std::filesystem::path& data, PatternTests& tests);
DisambiguationRules load_disambiguation(const std::filesystem::path& data, PatternTests& tests);
