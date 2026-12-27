#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "analysis.hpp"
#include "pattern_tests.hpp"

inline constexpr int unlimited = -1;

struct PatternTests {
  SymbolTests words;
  SymbolTests tags;
  SymbolTests chunks;
};

struct ReadingTest {
  enum class Spacing : std::uint8_t { any, required, forbidden };
  SymbolTest text;
  SymbolTest tag;
  bool has_text = false;
  bool has_tag = false;
  bool inflected = false;
  bool negated = false;
  bool tag_negated = false;
  Spacing spacing = Spacing::any;
};

struct ExceptionTest {
  ReadingTest reading;
  bool next = false;
};

struct TokenReference {
  enum class CaseConversion : std::uint8_t { none, startlower, startupper, allupper, alllower, preserve, firstupper };
  enum class Skipped : std::uint8_t { none, following, all };

  std::optional<std::string> tag;
  std::optional<std::string> tag_replacement;
  std::shared_ptr<const Regex> tag_regex;
  std::shared_ptr<const Regex> text_regex;
  std::optional<std::string> text_replacement;
  Symbol static_lemma = Symbol::none;
  CaseConversion conversion = CaseConversion::none;
  Skipped skipped = Skipped::none;
  bool suppress_misspelled = false;
  bool message_only = false;
  int token = 0;
};

struct ReferencedText {
  TokenReference reference;
  std::string pattern;
  Regex::Case mode = Regex::Case::insensitive;
};

struct PatternElement {
  ReadingTest reading;
  std::optional<SymbolTest> chunk;
  std::vector<ExceptionTest> exceptions;
  std::vector<ReadingTest> previous_exceptions;
  std::vector<PatternElement> all_of;
  std::vector<PatternElement> any_of;
  std::shared_ptr<const ReferencedText> referenced;
  int skip = 0;
  int minimum = 1;
  int maximum = 1;
  bool inside_marker = true;
  bool unified = false;
  bool sentence_start = false;
};

struct TokenPattern {
  std::vector<PatternElement> elements;
  int start_correction = 0;
  int end_correction = 0;
  int optional_count = 0;
  int longest = 0;
  bool starts_sentence = false;
};

struct FilterUse {
  std::string java_class;
  std::vector<std::pair<std::string, std::string>> arguments;
};

inline constexpr std::string_view suggestion_start = "<suggestion>";
inline constexpr std::string_view suggestion_end = "</suggestion>";
inline constexpr std::string_view spelling_check_mark = "<pleasespellme/>";

struct SuggestionText {
  std::string text;
  std::vector<TokenReference> references;
};

struct RegexPattern {
  std::shared_ptr<const Regex> regex;
  std::size_t marked_group = 0;
};

struct GrammarRule {
  std::string id;
  std::string full_id;
  int priority = 0;
  TokenPattern pattern;
  std::optional<RegexPattern> regex;
  std::vector<std::shared_ptr<const TokenPattern>> antipatterns;
  SuggestionText message;
  SuggestionText suggestions;
  std::optional<FilterUse> filter;
  int minimum_previous_matches = 0;
  int distance_tokens = 0;
  bool uses_raw_tags = false;
};

struct TagChoice {
  Symbol tag = Symbol::none;
  std::shared_ptr<const Regex> regex;
};

struct DisambiguationRule {
  enum class Action { add, filter, filterall, ignore_spelling, remove, replace, select, unify };
  std::string full_id;
  TokenPattern pattern;
  std::vector<std::shared_ptr<const TokenPattern>> antipatterns;
  std::optional<FilterUse> filter;
  Action action = Action::replace;
  TagChoice choice;
  std::vector<TagChoice> element_choices;
  std::vector<std::pair<Symbol, Reading>> new_readings;
};

struct DisambiguationRules {
  std::vector<DisambiguationRule> rules;
  std::vector<SymbolTest> agreement_tests;
};
