#include "dictionary.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <unordered_map>

#include "automaton.hpp"
#include "indefinite_article.hpp"
#include "regex.hpp"
#include "rules_text.hpp"
#include "soros.hpp"
#include "spelling_search.hpp"
#include "unicode.hpp"

namespace {

using ManualReadings = std::unordered_map<std::string, std::vector<Reading>>;
using ManualForms = std::unordered_map<std::string, std::vector<std::string>>;

Symbol symbol_or_none(std::string_view text) { return text.empty() ? Symbol::none : intern(text); }

template <typename Consumer>
void for_each_manual_reading(const std::filesystem::path& path, Consumer consume) {
  rules::for_each_entry(path, [&](std::string_view line) {
    const auto columns = rules::split(rules::without_comment(line), '\t');
    if (columns.size() == 3) consume(columns[0], columns[1], columns[2]);
  });
}

void load_readings(const std::filesystem::path& path, ManualReadings& readings) {
  for_each_manual_reading(path, [&](const std::string& form, const std::string& lemma, const std::string& tag) {
    readings[form].push_back({intern(lemma), intern(tag)});
  });
}

std::string form_key(std::string_view lemma, std::string_view tag) { return std::string(lemma).append("|").append(tag); }

void load_forms(const std::filesystem::path& path, ManualForms& forms) {
  for_each_manual_reading(path, [&](const std::string& form, const std::string& lemma, const std::string& tag) {
    forms[form_key(lemma, tag)].push_back(form);
  });
}

std::string read_file(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) throw std::runtime_error("cannot read " + path.string());
  return {std::istreambuf_iterator<char>(file), {}};
}

}  // namespace

struct Tagger::State {
  explicit State(const std::filesystem::path& english)
      : dictionary(english / "english.dict"), words(Lexicon::from(dictionary, Lexicon::Frequencies::absent)) {
    load_readings(english / "added.txt", added);
    load_readings(english / "added_custom.txt", added);
    load_readings(english / "removed.txt", removed);
    load_readings(english / "removed_custom.txt", removed);
  }

  std::vector<Reading> look_up(const std::string& word) const {
    std::vector<Reading> readings;
    if (const auto found = added.find(word); found != added.end()) readings = found->second;
    for_each_entry(dictionary, word,
                   [&](std::string_view stem, std::string_view tag) { readings.push_back({intern(stem), symbol_or_none(tag)}); });
    if (const auto found = removed.find(word); found != removed.end())
      std::erase_if(readings, [&](const Reading& reading) { return std::ranges::contains(found->second, reading); });
    return readings;
  }

  std::vector<Reading> look_up_any_case(const std::string& word) const {
    std::vector<Reading> readings = look_up(word);
    const std::string lower = lowercase(word);
    if (word != lower && !rules::is_mixed_case(word)) readings.append_range(look_up(lower));
    return readings;
  }

  std::vector<Reading> tag(std::string word) const {
    if (word != "’") word = rules::replace_all(word, "’", "'");
    std::vector<Reading> readings = look_up_any_case(word);
    const bool shouted = rules::is_all_uppercase(word);
    const std::string lower = lowercase(word);
    if (readings.empty() && shouted) readings = look_up(uppercase_first(lower));
    if (readings.empty() && lower.ends_with("in'")) {
      word.back() = shouted ? 'G' : 'g';
      readings = look_up_any_case(word);
    }
    if (readings.empty()) readings.emplace_back();
    return readings;
  }

  Automaton dictionary;
  Lexicon words;
  ReplacementPairs no_replacements;
  ManualReadings added;
  ManualReadings removed;
  mutable std::vector<std::vector<Reading>> tagged;
};

Tagger::Tagger(const std::filesystem::path& data) : state_(std::make_unique<State>(data / "resource/en")) {}
Tagger::~Tagger() = default;

std::vector<Reading> Tagger::tag(Symbol word) const {
  const auto index = static_cast<std::size_t>(word);
  if (index < state_->tagged.size() && !state_->tagged[index].empty()) return state_->tagged[index];
  std::vector<Reading> readings = state_->tag(std::string(view(word)));
  if (index >= state_->tagged.size()) state_->tagged.resize(symbol_count());
  state_->tagged[index] = readings;
  return readings;
}

std::vector<std::string> Tagger::similar_words(std::string_view word) const {
  std::vector<std::string> words;
  SpellingSearch search(state_->words, state_->no_replacements, 1);
  for (Suggestion& suggestion : search.similar_words(word)) words.push_back(std::move(suggestion.text));
  return words;
}

struct Synthesizer::State {
  explicit State(const std::filesystem::path& data)
      : dictionary(data / "resource/en/english_synth.dict"), articles(data), numbers(read_file(data / "resource/en/en.sor"), "en") {
    const auto english = data / "resource/en";
    load_forms(english / "added.txt", added);
    load_forms(english / "removed.txt", removed);
    load_forms(english / "do-not-synthesize.txt", removed);
    rules::for_each_entry(english / "english_tags.txt", [&](std::string_view line) { tags.emplace_back(rules::trim(line)); });
  }

  void append_forms(std::string_view lemma, std::string_view tag, std::string_view determiner, std::vector<std::string>& forms) const {
    static constexpr std::array<std::string_view, 7> never_synthesized{"ne'er", "e'er", "o'er", "ol'", "ma'am", "n't", "informations"};
    const std::string key = form_key(lemma, tag);
    std::vector<std::string> found;
    for_each_entry(dictionary, key, [&](std::string_view form, std::string_view) { found.emplace_back(form); });
    if (const auto manual = added.find(key); manual != added.end()) found.append_range(manual->second);
    const auto unwanted = removed.find(key);
    for (const std::string& form : found) {
      if (unwanted != removed.end() && std::ranges::contains(unwanted->second, form)) continue;
      std::string phrase = std::string(determiner).append(form);
      if (!phrase.starts_with('\'') && !std::ranges::contains(never_synthesized, phrase)) forms.push_back(std::move(phrase));
    }
  }

  std::string with_article(std::string_view word) const {
    switch (articles.article_for(word, false)) {
      case IndefiniteArticle::unknown:
        return std::string(word);
      case IndefiniteArticle::an:
        return "an " + uncapitalized(word);
      case IndefiniteArticle::a:
      case IndefiniteArticle::a_or_an:
        break;
    }
    return "a " + uncapitalized(word);
  }

  static std::string uncapitalized(std::string_view word) {
    return rules::is_capitalized(word) ? rules::uncapitalize(word) : std::string(word);
  }

  const std::vector<std::string_view>& matching_tags(std::string_view pattern) const {
    const auto [entry, inserted] = tags_by_pattern.try_emplace(std::string(pattern));
    if (inserted) {
      const Regex regex(pattern);
      for (const std::string& tag : tags) {
        if (regex.matches(tag)) entry->second.push_back(tag);
      }
    }
    return entry->second;
  }

  Automaton dictionary;
  IndefiniteArticles articles;
  Soros numbers;
  ManualForms added;
  ManualForms removed;
  std::vector<std::string> tags;
  mutable std::unordered_map<std::string, std::vector<std::string_view>> tags_by_pattern;
};

Synthesizer::Synthesizer(const std::filesystem::path& data) : state_(std::make_unique<State>(data)) {}
Synthesizer::~Synthesizer() = default;

std::vector<std::string> Synthesizer::synthesize(Symbol token, Reading reading, std::string_view tag, TagMatch mode) const {
  constexpr std::string_view missing_lemma = "null";
  if (tag == "_spell_number_") return {state_->numbers.spell(view(token))};

  std::vector<std::string> forms;
  if (mode == TagMatch::exact) {
    if (tag == "+INDT") return {state_->with_article(view(token))};
    if (tag == "+DT") return {state_->with_article(view(token)), "the " + State::uncapitalized(view(token))};
    state_->append_forms(reading.lemma == Symbol::none ? missing_lemma : view(reading.lemma), tag, "", forms);
    return forms;
  }

  if (reading.lemma == Symbol::none) return {};
  const std::string_view lemma = view(reading.lemma);
  std::string determiner;
  if (tag.ends_with("\\+INDT")) {
    const std::string phrase = state_->with_article(lemma);
    determiner = phrase.substr(0, phrase.find(' ') + 1);
    tag.remove_suffix(std::string_view("\\+INDT").size());
  } else if (tag.ends_with("\\+DT")) {
    determiner = "the ";
    tag.remove_suffix(std::string_view("\\+DT").size());
  }
  for (const std::string_view match : state_->matching_tags(tag)) state_->append_forms(lemma, match, determiner, forms);
  return forms;
}
