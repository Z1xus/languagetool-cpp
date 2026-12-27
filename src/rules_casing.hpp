#pragma once

#include "rules_phrases.hpp"

namespace rules {

void check_sentence_start(const Document& document, std::vector<Match>& matches);

class SpecificCase {
 public:
  explicit SpecificCase(const std::filesystem::path& data);
  void check(const Sentence& sentence, std::vector<Match>& matches) const;

 private:
  PhraseIndex<std::string> proper_spellings_;
};

}  // namespace rules
