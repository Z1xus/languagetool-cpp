#pragma once

#include "dictionary.hpp"
#include "rules_phrases.hpp"

namespace rules {

class Compounds {
 public:
  Compounds(const std::filesystem::path& data, const Speller& speller);
  void check(const Sentence& sentence, std::vector<Match>& matches) const;

 private:
  struct Spelling {
    bool joined;
    bool dashed;
    bool lowercase;
  };
  using Phrase = std::pair<std::string, Spelling>;
  using Words = std::span<const Token* const>;

  static std::map<std::string, Spelling> load(const std::filesystem::path& path);
  std::optional<Match> correct(const Sentence& sentence, Words words, std::uint32_t from, const Phrase& phrase) const;
  std::vector<std::string> corrections(const std::string& original, const Phrase& phrase) const;
  std::string joined(std::string_view original, const Phrase& phrase) const;

  PhraseIndex<Spelling> phrases_;
  const Speller& speller_;
};

}  // namespace rules
