#include "spelling.hpp"

#include <algorithm>
#include <array>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "regex.hpp"
#include "rules_text.hpp"
#include "spelling_tables.hpp"
#include "unicode.hpp"

namespace {

using Words = std::vector<std::string>;
using WordTable = std::unordered_map<std::string_view, std::vector<std::string_view>>;

constexpr std::string_view rule_id = "MORFOLOGIK_RULE_EN_US";
constexpr int rule_priority = -10;
constexpr std::size_t max_checked_length = 200;
constexpr int min_frequency_of_trusted_neighbor = 21;

template <typename Consumer>
void for_each_part(std::string_view text, std::string_view separators, Consumer consume) {
  while (!text.empty()) {
    const std::size_t end = std::min(text.find_first_of(separators), text.size());
    consume(text.substr(0, end));
    text.remove_prefix(std::min(end + 1, text.size()));
  }
}

std::vector<std::string_view> parts_of(std::string_view text, std::string_view separators) {
  std::vector<std::string_view> parts;
  for_each_part(text, separators, [&](std::string_view part) { parts.push_back(part); });
  return parts;
}

WordTable read_table(std::string_view lines) {
  WordTable table;
  for_each_part(lines, "\n", [&](std::string_view line) {
    std::vector<std::string_view> columns = parts_of(line, "\t");
    const std::string_view word = columns.front();
    columns.erase(columns.begin());
    table.emplace(word, std::move(columns));
  });
  return table;
}

void append_from(const WordTable& table, const std::string& word, Words& words) {
  if (const auto found = table.find(word); found != table.end()) words.insert(words.end(), found->second.begin(), found->second.end());
}

void remove_repeated(Words& words) {
  std::unordered_set<std::string> seen;
  std::erase_if(words, [&](const std::string& word) { return !seen.insert(word).second; });
}

bool is_continuation(char byte) { return (byte & 0xC0) == 0x80; }

std::pair<std::string, std::string> split_after_first_character(std::string_view text) {
  std::size_t end = 1;
  while (end < text.size() && is_continuation(text[end])) ++end;
  return {std::string(text.substr(0, end)), std::string(text.substr(end))};
}

std::pair<std::string, std::string> split_before_last_character(std::string_view text) {
  std::size_t start = text.size() - 1;
  while (start > 0 && is_continuation(text[start])) --start;
  return {std::string(text.substr(0, start)), std::string(text.substr(start))};
}

bool is_address(std::string_view word) {
  static const Regex url(R"(([a-zA-Z0-9][a-zA-Z0-9-]+\.)?([a-zA-Z0-9][a-zA-Z0-9-]+)\.([a-zA-Z0-9][a-zA-Z0-9-]+)/.*)");
  static const Regex email(
      R"((?<!:)@?\b[a-zA-Z0-9.!#$%&'*+/=?^_`{|}~-]+@((\[[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}\])|(([a-zA-Z\-0-9]+\.)+[a-zA-Z]{2,}))\b)");
  constexpr std::array<std::string_view, 4> url_starts{"http://", "https://", "ftp://", "www."};
  return std::ranges::any_of(url_starts, [&](std::string_view start) { return word.starts_with(start); }) ||
         (word.contains('/') && url.matches(word)) || (word.contains('@') && email.matches(word));
}

bool is_emoji(std::string_view word) {
  static const Regex plain_text(R"(^[\p{L}\d\p{P}\p{Zs}]+$)");
  constexpr unsigned char first_supplementary_lead = 0xF0;
  return std::ranges::any_of(word, [](unsigned char byte) { return byte >= first_supplementary_lead; }) && !plain_text.matches(word);
}

bool is_punctuation(std::string_view word) {
  static const Regex punctuation(R"([\p{P}'])");
  return punctuation.matches(word);
}

bool is_unlikely_phrase(const std::string& suggestion) {
  static const auto any_case_starts = parts_of(fragments_before_space_ignoring_case, "\t\n");
  static const auto starts = parts_of(fragments_before_space, "\t\n");
  static const auto ends = parts_of(fragments_after_space, "\t\n");
  if (!suggestion.contains(' ')) return false;
  const std::string lower = lowercase(suggestion);
  const auto starts_with = [](const std::string& text, std::string_view fragment) {
    return text.size() > fragment.size() && text.starts_with(fragment) && text[fragment.size()] == ' ';
  };
  const auto ends_with = [&](std::string_view fragment) {
    return suggestion.size() > fragment.size() && suggestion.ends_with(fragment) &&
           suggestion[suggestion.size() - fragment.size() - 1] == ' ';
  };
  return std::ranges::any_of(any_case_starts, [&](std::string_view fragment) { return starts_with(lower, fragment); }) ||
         std::ranges::any_of(starts, [&](std::string_view fragment) { return starts_with(suggestion, fragment); }) ||
         std::ranges::any_of(ends, ends_with);
}

void capitalize_suggestions(Match& match) {
  for (std::string& suggestion : match.suggestions) {
    if (suggestion == lowercase(suggestion)) suggestion = uppercase_first(suggestion);
  }
  remove_repeated(match.suggestions);
}

}  // namespace

struct SpellingRule::State {
  struct Respacing {
    Words suggestions;
    bool moves_space = false;
  };

  State(const std::filesystem::path& data, const Speller& speller, const Tagger& tagger, const Synthesizer& synthesizer)
      : speller(speller), tagger(tagger), synthesizer(synthesizer) {
    const auto english = data / "resource/en";
    const auto add_lines = [](const std::filesystem::path& path, std::unordered_set<std::string>& words) {
      rules::for_each_entry(path, [&](std::string_view line) { words.emplace(rules::trim(rules::without_comment(line))); });
    };
    for (const auto* name : {"hunspell/ignore.txt", "hunspell/spelling.txt", "hunspell/spelling_custom.txt", "../spelling_global.txt",
                             "multiwords.txt", "hunspell/spelling_en-US.txt"})
      add_lines(english / name, ignored_words);
    for (const auto* name : {"hunspell/prohibit.txt", "hunspell/prohibit_custom.txt"}) add_lines(english / name, prohibited_words);
    rules::for_each_entry(english / "en-US-GB.txt", [&](std::string_view line) {
      const Words variants = rules::split(line, ';');
      american_spellings[lowercase(variants.at(1))] = variants.at(0);
    });
  }

  void check(const Sentence& sentence, std::vector<Match>& found) const {
    bool before_first_word = true;
    for (std::size_t index = 0; index < rules::word_count(sentence); ++index) {
      const Token& token = rules::word(sentence, index);
      if (token.sentence_start) continue;
      if (!token.immunized && !token.ignored_by_speller && !accepted.get(token.text, [&](std::string_view text) { return accepts(text); }))
        check_word(sentence, index, found);
      if (!before_first_word) continue;
      if (!found.empty() && index + 1 < rules::word_count(sentence)) capitalize_suggestions(found.front());
      before_first_word = is_punctuation(view(token.text));
    }
  }

  bool accepts(std::string_view word) const {
    return is_address(word) || ignores(word) || (!speller.misspelled(word) && !prohibited_words.contains(std::string(word)));
  }

  bool ignores(std::string_view word) const {
    static const Regex without_letters(R"(^[^\p{Latin}]+$)");
    if (utf16_length(word) > max_checked_length || without_letters.matches(word) || is_emoji(word)) return true;
    if (word.ends_with('.') && !ignored_words.contains(std::string(word))) word.remove_suffix(1);
    return ignores_in_any_case(word);
  }

  bool ignores_in_any_case(std::string_view word) const {
    return ignored_words.contains(std::string(word)) || utf16_length(word) <= 1 ||
           (!rules::is_mixed_case(word) && ignored_words.contains(lowercase(word)));
  }

  void check_word(const Sentence& sentence, std::size_t index, std::vector<Match>& found) const {
    const Token& token = rules::word(sentence, index);
    if (!found.empty() && found.back().to > token.start) return;
    const std::string word(view(token.text));
    Match match{std::string(rule_id), token.start, token.end, {}, rule_priority};
    std::string before;
    std::string after;
    bool complete = false;

    const auto respace_with = [&](const Token& left, const Token& right, std::string_view neighbor, Respacing respacing) {
      if (respacing.moves_space && !found.empty() && found.back().from == left.start) found.pop_back();
      match.from = left.start;
      match.to = right.end;
      match.suggestions = std::move(respacing.suggestions);
      complete = speller.misspelled(neighbor);
    };
    if (index > 0 && rules::preceded_by_whitespace(token)) {
      const Token& previous = rules::word(sentence, index - 1);
      const std::string_view neighbor = view(previous.text);
      if (Respacing respacing = respace(neighbor, word, neighbor); !respacing.suggestions.empty()) {
        before = std::string(neighbor) + " ";
        respace_with(previous, token, neighbor, std::move(respacing));
      }
    }
    if (match.suggestions.empty() && index + 1 < rules::word_count(sentence) &&
        rules::preceded_by_whitespace(rules::word(sentence, index + 1))) {
      const Token& next = rules::word(sentence, index + 1);
      const std::string_view neighbor = view(next.text);
      if (Respacing respacing = respace(word, neighbor, neighbor); !respacing.suggestions.empty()) {
        after = " " + std::string(neighbor);
        respace_with(token, next, neighbor, std::move(respacing));
      }
    }
    if (!complete) append_word_suggestions(word, std::move(before), after, match.suggestions);
    prefer_known_forms(word, match.suggestions);
    std::erase_if(match.suggestions, is_unlikely_phrase);
    found.push_back(std::move(match));
  }

  Respacing respace(std::string_view left, std::string_view right, std::string_view neighbor) const {
    if (neighbor.empty() || neighbor.find_first_of("0123456789") != neighbor.npos) return {};
    const int neighbor_frequency = speller.frequency(neighbor);
    if (neighbor_frequency >= min_frequency_of_trusted_neighbor) return {};

    Respacing respacing;
    const auto try_split = [&](const std::string& first, const std::string& second) {
      if (speller.misspelled(first) || speller.misspelled(second)) return;
      if (respacing.suggestions.empty()) {
        if (speller.frequency(first) + speller.frequency(second) <= neighbor_frequency) return;
        respacing.moves_space = true;
      }
      respacing.suggestions.push_back(first + " " + second);
    };
    const auto [left_start, left_end] = split_before_last_character(left);
    const std::string longer_right = left_end + std::string(right);
    if (utf16_length(left_start) > 1 && utf16_length(longer_right) > 2) try_split(left_start, longer_right);
    const auto [right_start, right_end] = split_after_first_character(right);
    if (utf16_length(right_end) > 2) try_split(std::string(left) + right_start, right_end);

    const std::string joined = std::string(left) + std::string(right);
    if (right == lowercase(right) && !speller.misspelled(joined) &&
        (!respacing.suggestions.empty() || speller.frequency(joined) >= neighbor_frequency))
      respacing.suggestions.push_back(joined);
    return respacing;
  }

  void append_word_suggestions(std::string word, std::string before, const std::string& after, Words& suggestions) const {
    static const Regex attached_prefix(R"(^(\d[\.,\d]*|\P{L}+)(.*)$)");
    static const Regex attached_symbol(R"(^([\p{C}\-\$%&]+)(.*)$)");
    if (Regex::Groups groups; !attached_symbol.matches(word) && attached_prefix.find(word, 0, groups)) {
      const std::string prefix = word.substr(0, groups[1].second);
      word.erase(0, prefix.size());
      if ((!speller.misspelled(word) || ignores_in_any_case(word)) && !prohibited_words.contains(word)) {
        suggestions.push_back(prefix + " " + word);
        return;
      }
      before = prefix + " ";
    }
    for (const std::string& suggestion : suggestions_for(word)) suggestions.push_back(before + suggestion + after);
  }

  Words suggestions_for(const std::string& word) const {
    static const WordTable only = read_table(only_suggestions);
    Words suggestions;
    append_from(only, word, suggestions);
    if (!suggestions.empty()) return suggestions;

    const std::size_t length = utf16_length(word);
    Words similar = speller.suggest(word);
    const bool only_case_differs =
        !similar.empty() && utf16_length(similar.front()) == length && uppercase(word) == uppercase(similar.front());
    if (length >= 3 && (only_case_differs || similar.empty())) {
      similar.append_range(speller.suggest(word, 2));
      if (length >= 5 && similar.empty()) similar = speller.suggest(word, 3);
    }
    if (similar.empty() && word.contains('-')) suggestions = hyphenated_suggestions(word);
    suggestions.append_range(curated_suggestions(word));
    suggestions.append_range(std::move(similar));
    return without_unwanted(suggestions);
  }

  Words hyphenated_suggestions(const std::string& word) const {
    const Words parts = rules::split(word, '-');
    Words suggestions;
    for (std::size_t corrected = 0; corrected < parts.size(); ++corrected) {
      if (!speller.misspelled(parts[corrected])) continue;
      Words similar = speller.suggest(parts[corrected]);
      if (similar.empty()) similar = speller.suggest(parts[corrected], 2);
      if (similar.empty()) continue;
      std::string suggestion;
      for (std::size_t i = 0; i < parts.size(); ++i) suggestion += (i > 0 ? "-" : "") + (i == corrected ? similar.front() : parts[i]);
      suggestions.push_back(std::move(suggestion));
    }
    return suggestions;
  }

  Words curated_suggestions(const std::string& word) const {
    static const WordTable any_case = read_table(top_suggestions_ignoring_case);
    static const WordTable exact = [] {
      WordTable table = read_table(top_suggestions);
      for (const auto& [wrong, right] : {std::pair{"automize", "automate"}, std::pair{"automized", "automated"},
                                         std::pair{"automizing", "automating"}, std::pair{"automizes", "automates"},
                                         std::pair{"Languagetooler", "LanguageTooler"}, std::pair{"languagetooler", "LanguageTooler"}})
        table[wrong] = {right};
      return table;
    }();
    Words suggestions;
    append_from(exact, word, suggestions);
    append_from(any_case, lowercase(word), suggestions);
    if (!suggestions.empty()) return suggestions;
    if (word.ends_with("ys")) {
      std::string plural = word.substr(0, word.size() - 2) + "ies";
      if (!speller.misspelled_as_one_word(plural)) return {std::move(plural)};
    }
    return {};
  }

  Words without_unwanted(const Words& suggestions) const {
    static const auto never_suggested = parts_of(words_never_suggested, "\t\n") | std::ranges::to<std::unordered_set<std::string>>();
    static const Regex detached_letter(".* (b|c|d|e|f|g|h|j|k|l|m|n|o|p|q|r|s|t|v|w|y|z|ll|ve)");
    Words wanted;
    for (const std::string& suggestion : suggestions) {
      if (prohibited_words.contains(suggestion)) continue;
      const std::string owner = suggestion.ends_with(" s") ? suggestion.substr(0, suggestion.size() - 2) : "";
      if (utf16_length(owner) > 1 && is_proper_noun(owner)) {
        wanted.insert(wanted.begin(), {owner + "'s", owner});
      } else {
        wanted.push_back(suggestion);
      }
    }
    remove_repeated(wanted);
    std::erase_if(wanted, [&](const std::string& suggestion) {
      return never_suggested.contains(lowercase(suggestion)) || (suggestion.contains(' ') && detached_letter.matches(suggestion));
    });
    return wanted;
  }

  bool is_proper_noun(const std::string& word) const {
    static const Symbol proper_noun = intern("NNP");
    return std::ranges::contains(tagger.tag(intern(word)), proper_noun, &Reading::tag);
  }

  void prefer_known_forms(const std::string& word, Words& suggestions) const {
    if (Words forms = irregular_forms(word); !forms.empty()) {
      forms.append_range(std::move(suggestions));
      remove_repeated(forms);
      suggestions = std::move(forms);
    } else if (const auto american = american_spellings.find(lowercase(word)); american != american_spellings.end()) {
      suggestions = {rules::starts_with_uppercase(word) ? uppercase_first(american->second) : american->second};
    }
  }

  Words irregular_forms(const std::string& word) const {
    struct Inflection {
      std::string_view ending;
      std::size_t removed;
      std::string_view tag;
    };
    constexpr std::array<Inflection, 6> inflections{
        {{"ed", 2, "VBD"}, {"ed", 1, "VBD"}, {"s", 1, "NNS"}, {"es", 2, "NNS"}, {"er", 2, "JJR"}, {"est", 3, "JJS"}}};
    for (const auto& [ending, removed, tag] : inflections) {
      if (!word.ends_with(ending)) continue;
      const Symbol lemma = intern(std::string_view(word).substr(0, word.size() - removed));
      Words forms = synthesizer.synthesize(intern(word), {lemma, Symbol::none}, tag, Synthesizer::TagMatch::exact);
      std::erase_if(forms, [&](const std::string& form) {
        return speller.misspelled_as_one_word(form) || form == word || form == "badder" || form == "baddest" || form == "spake";
      });
      if (!forms.empty()) return forms;
    }
    return {};
  }

  const Speller& speller;
  const Tagger& tagger;
  const Synthesizer& synthesizer;
  std::unordered_set<std::string> ignored_words;
  std::unordered_set<std::string> prohibited_words;
  std::unordered_map<std::string, std::string> american_spellings;
  mutable rules::SymbolMemo<bool> accepted;
};

SpellingRule::SpellingRule(const std::filesystem::path& data, const Speller& speller, const Tagger& tagger, const Synthesizer& synthesizer)
    : state_(std::make_unique<State>(data, speller, tagger, synthesizer)) {}
SpellingRule::~SpellingRule() = default;

void SpellingRule::check(const Document& document, std::vector<Match>& matches) const {
  for (const Sentence& sentence : document.sentences) {
    std::vector<Match> found;
    state_->check(sentence, found);
    for (Match& match : found) {
      match.from += sentence.offset;
      match.to += sentence.offset;
      matches.push_back(std::move(match));
    }
  }
}
