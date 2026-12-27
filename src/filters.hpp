#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "analysis.hpp"
#include "dictionary.hpp"
#include "speller.hpp"

struct FilterCall {
  const Sentence& sentence;
  std::uint32_t first_word;
  std::span<const Token* const> pattern_tokens;
  std::span<const int> token_positions;
  std::span<const std::pair<std::string, std::string>> arguments;
};

class RuleFilters {
 public:
  RuleFilters(const std::filesystem::path& data, const Tagger& tagger, const Speller& speller);
  ~RuleFilters();
  static bool supports(std::string_view java_class);
  std::optional<Match> apply(std::string_view java_class, Match match, const FilterCall& call) const;

 private:
  struct State;
  std::unique_ptr<State> state_;
};
