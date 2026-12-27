#pragma once

#include <filesystem>
#include <memory>

#include "analysis.hpp"
#include "dictionary.hpp"
#include "speller.hpp"

class Disambiguator {
 public:
  Disambiguator(const std::filesystem::path& data, const Tagger& tagger, const Synthesizer& synthesizer, const Speller& speller);
  ~Disambiguator();
  void disambiguate(Sentence& sentence) const;

 private:
  struct State;
  std::unique_ptr<State> state_;
};
