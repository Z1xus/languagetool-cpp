#pragma once

#include <filesystem>
#include <memory>
#include <vector>

#include "analysis.hpp"
#include "dictionary.hpp"
#include "speller.hpp"

class SpellingRule {
 public:
  SpellingRule(const std::filesystem::path& data, const Speller& speller, const Tagger& tagger, const Synthesizer& synthesizer);
  ~SpellingRule();
  void check(const Document& document, std::vector<Match>& matches) const;

 private:
  struct State;
  std::unique_ptr<State> state_;
};
