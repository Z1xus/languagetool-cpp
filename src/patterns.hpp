#pragma once

#include <filesystem>
#include <memory>
#include <vector>

#include "analysis.hpp"
#include "dictionary.hpp"

class Disambiguator {
 public:
  Disambiguator(const std::filesystem::path& data, const Tagger& tagger, const Synthesizer& synthesizer, const Speller& speller);
  ~Disambiguator();
  void disambiguate(Sentence& sentence) const;

 private:
  struct State;
  std::unique_ptr<State> state_;
};

class PatternRules {
 public:
  PatternRules(const std::filesystem::path& data, const Tagger& tagger, const Synthesizer& synthesizer, const Speller& speller);
  ~PatternRules();
  void check(const Document& document, std::vector<Match>& matches) const;

 private:
  struct State;
  std::unique_ptr<State> state_;
};
