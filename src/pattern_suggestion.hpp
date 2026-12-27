#pragma once

#include <optional>

#include "pattern_matcher.hpp"

struct MatchedWords {
  const Sentence& sentence;
  std::span<const Token* const> words;
  const PatternMatch& match;

  int offset_before_marker(int start_correction) const;
};

class SuggestionWriter {
 public:
  explicit SuggestionWriter(const TokenForms& forms) : forms_(forms) {}

  std::optional<Match> write(const GrammarRule& rule, const MatchedWords& matched) const;

 private:
  std::string expand(const SuggestionText& template_text, const MatchedWords& matched) const;

  const TokenForms& forms_;
};

struct SuggestionCase {
  bool all_uppercase = false;
  bool starts_uppercase = false;
};

std::vector<std::string> extract_suggestions(std::string_view text, std::string_view original, SuggestionCase letter_case);
