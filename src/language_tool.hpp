#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "chunker.hpp"
#include "dictionary.hpp"
#include "pattern_disambiguation.hpp"
#include "pattern_rules.hpp"
#include "rules.hpp"
#include "segmentation.hpp"
#include "speller.hpp"
#include "spelling.hpp"

class LanguageTool {
 public:
  explicit LanguageTool(const std::filesystem::path& data);
  Document analyze(std::string_view text) const;
  std::vector<Match> check_all(const Document& document) const;
  std::vector<Match> check(std::string_view text) const;
  std::string correct(std::string_view text) const;

 private:
  Document analyze(std::string_view text, Document previous) const;
  Sentence analyze_sentence(std::string_view text) const;

  Tagger tagger_;
  Synthesizer synthesizer_;
  Speller speller_;
  Segmenter segmenter_;
  Chunker chunker_;
  Disambiguator disambiguator_;
  PatternRules pattern_rules_;
  CodedRules coded_rules_;
  SpellingRule spelling_rule_;
};
