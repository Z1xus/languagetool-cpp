#pragma once

#include <unordered_map>

#include "rules_phrases.hpp"

namespace rules {

class PhraseReplacements {
 public:
  PhraseReplacements(std::string rule, int priority, const std::vector<std::filesystem::path>& files);
  void check(const Sentence& sentence, std::vector<Match>& matches) const;

 private:
  using Suggestions = std::vector<std::string>;
  struct Hit {
    const std::pair<std::string, Suggestions>* phrase;
    std::size_t last;
  };

  void replace(const Sentence& sentence, std::size_t first, bool starts_text, const Hit& hit, std::size_t own_matches,
               std::vector<Match>& matches) const;

  std::string rule_;
  int priority_;
  PhraseIndex<Suggestions> phrases_;
};

class Contractions {
 public:
  explicit Contractions(const std::filesystem::path& data);
  void check(const Sentence& sentence, std::vector<Match>& matches) const;

 private:
  std::unordered_map<Symbol, std::vector<std::string>> corrections_;
};

}  // namespace rules
