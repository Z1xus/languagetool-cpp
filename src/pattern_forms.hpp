#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "analysis.hpp"
#include "dictionary.hpp"
#include "pattern_model.hpp"

inline constexpr std::string_view misspelled_mark = "<mistake/>";

std::string convert_case(TokenReference::CaseConversion conversion, std::string text, std::string_view sample);

class TokenForms {
 public:
  TokenForms(const Tagger& tagger, const Synthesizer& synthesizer) : tagger_(tagger), synthesizer_(synthesizer) {}

  std::vector<std::string> unchecked_forms(const TokenReference& reference, std::span<const Token* const> words, int position,
                                           int skipped) const;
  std::vector<std::string> forms(const TokenReference& reference, std::span<const Token* const> words, int position, int skipped) const;

 private:
  std::vector<std::string> inflect(const TokenReference& reference, const Token& original, const Token& token) const;

  const Tagger& tagger_;
  const Synthesizer& synthesizer_;
};
