#include "multiwords.hpp"

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <unordered_map>

#include "regex.hpp"
#include "rules_text.hpp"
#include "unicode.hpp"

namespace {

constexpr std::size_t max_phrase_tokens = 20;

struct PhraseTag {
  Symbol plain;
  Symbol opening;
  Symbol closing;
};

struct Phrase {
  std::string text;
  Symbol lemma = Symbol::none;
  const PhraseTag* tag = nullptr;
};

using Phrases = std::unordered_map<std::string, Phrase>;

struct Range {
  std::uint32_t first = 0;
  std::uint32_t last = 0;
  bool empty() const { return first == last; }
};

void add_with_case_variants(Phrases& phrases, std::string_view original, Symbol lemma, const PhraseTag* tag) {
  static const Regex camel_case("[a-z]+[A-Z][A-Za-z]+");
  std::vector<std::string> variants{std::string(original)};
  const auto add_variant = [&](std::string variant) {
    if (variant != original && !phrases.contains(variant)) variants.push_back(std::move(variant));
  };
  if (!camel_case.matches(original)) add_variant(uppercase(original));
  add_variant(uppercase_first(original));
  for (auto& variant : variants) phrases.insert_or_assign(variant, Phrase{variant, lemma, tag});
}

void add_reading(Token& token, Reading reading) {
  if (!token.readings.empty() && token.readings.back().tag == Symbol::none) token.readings.pop_back();
  token.readings.push_back(reading);
}

bool has_reading(const Token& token, Reading reading) { return std::ranges::contains(token.readings, reading); }

void remove_first_tagged(Token& token, Symbol tag) {
  const auto found = std::ranges::find(token.readings, tag, &Reading::tag);
  if (found != token.readings.end()) std::erase(token.readings, Reading(*found));
}

void replace_readings(Token& token, Reading reading) {
  static const Symbol sentence_end = intern("SENT_END");
  static const Symbol paragraph_end = intern("PARA_END");
  token.readings.assign(1, reading);
  if (token.sentence_end) token.readings.push_back({reading.lemma, sentence_end});
  if (token.paragraph_end) token.readings.push_back({reading.lemma, paragraph_end});
}

}  // namespace

struct Multiwords::State {
  std::unordered_map<Symbol, PhraseTag> tags_by_opening;
  std::vector<Phrase> phrases;
  mutable std::vector<std::optional<Range>> ranges_by_first_token;

  explicit State(const std::filesystem::path& data);
  Range narrow(Range range, std::size_t matched, std::string_view next) const;
  Range starting_with(Symbol token) const;
  bool annotate_phrases_at(std::vector<Token>& tokens, std::size_t first) const;
  const Phrase* phrase_ending_at(Range range, std::size_t matched) const;
  std::optional<Reading> longest_opening_at(const std::vector<Token>& tokens, std::size_t first) const;
  void resolve_openings(std::vector<Token>& tokens) const;
};

Multiwords::State::State(const std::filesystem::path& data) {
  Phrases spelling_only;
  rules::for_each_entry(data / "resource/spelling_global.txt", [&](std::string_view line) {
    const auto entry = rules::without_comment(line);
    if (!entry.empty()) add_with_case_variants(spelling_only, entry, Symbol::none, nullptr);
  });

  Phrases tagged;
  rules::for_each_entry(data / "resource/en/multiwords.txt", [&](std::string_view line) {
    const auto entry = rules::without_comment(line);
    if (entry.empty()) return;
    const auto separator = entry.find('\t');
    if (separator == std::string_view::npos) throw std::runtime_error("multiwords.txt: no tag in '" + std::string(entry) + "'");
    const auto tag = std::string(entry.substr(separator + 1));
    const PhraseTag phrase_tag{intern(tag), intern("<" + tag + ">"), intern("</" + tag + ">")};
    const auto text = entry.substr(0, separator);
    add_with_case_variants(tagged, text, intern(text), &tags_by_opening.emplace(phrase_tag.opening, phrase_tag).first->second);
  });

  tagged.merge(spelling_only);
  phrases.reserve(tagged.size());
  for (auto& [text, phrase] : tagged) phrases.push_back(std::move(phrase));
  std::ranges::sort(phrases, {}, &Phrase::text);
}

Range Multiwords::State::narrow(Range range, std::size_t matched, std::string_view next) const {
  const auto same_part = [&](const Phrase& phrase) { return std::string_view(phrase.text).substr(matched, next.size()); };
  const auto found = std::ranges::equal_range(phrases.begin() + range.first, phrases.begin() + range.last, next, {}, same_part);
  return {static_cast<std::uint32_t>(found.begin() - phrases.begin()), static_cast<std::uint32_t>(found.end() - phrases.begin())};
}

Range Multiwords::State::starting_with(Symbol token) const {
  const auto index = static_cast<std::size_t>(token);
  if (index >= ranges_by_first_token.size()) ranges_by_first_token.resize(symbol_count());
  auto& range = ranges_by_first_token[index];
  if (!range) range = narrow({0, static_cast<std::uint32_t>(phrases.size())}, 0, view(token));
  return *range;
}

const Phrase* Multiwords::State::phrase_ending_at(Range range, std::size_t matched) const {
  const Phrase& shortest = phrases[range.first];
  return shortest.text.size() == matched ? &shortest : nullptr;
}

bool Multiwords::State::annotate_phrases_at(std::vector<Token>& tokens, std::size_t first) const {
  bool opened = false;
  Range range = starting_with(tokens[first].text);
  std::size_t matched = view(tokens[first].text).size();
  std::size_t last = first;
  while (!range.empty()) {
    if (const Phrase* phrase = tokens[last].whitespace ? nullptr : phrase_ending_at(range, matched)) {
      if (phrase->tag && first == last) {
        add_reading(tokens[first], {phrase->lemma, phrase->tag->plain});
      } else if (phrase->tag) {
        add_reading(tokens[first], {phrase->lemma, phrase->tag->opening});
        add_reading(tokens[last], {phrase->lemma, phrase->tag->closing});
        opened = true;
      }
      for (std::size_t i = first; i <= last; ++i) tokens[i].ignored_by_speller = true;
    }
    ++last;
    if (last == tokens.size() || last - first == max_phrase_tokens) break;
    if (tokens[last].whitespace && tokens[last - 1].whitespace) continue;
    const std::string_view next = tokens[last].whitespace ? " " : view(tokens[last].text);
    range = narrow(range, matched, next);
    matched += next.size();
  }
  return opened;
}

std::optional<Reading> Multiwords::State::longest_opening_at(const std::vector<Token>& tokens, std::size_t first) const {
  std::optional<Reading> longest;
  std::size_t longest_distance = 0;
  for (const Reading& reading : tokens[first].readings) {
    const auto tag = tags_by_opening.find(reading.tag);
    if (tag == tags_by_opening.end()) continue;
    const Reading closing{reading.lemma, tag->second.closing};
    for (std::size_t distance = 1; first + distance < tokens.size(); ++distance) {
      if (!has_reading(tokens[first + distance], closing)) continue;
      if (distance >= longest_distance) {
        longest_distance = distance;
        longest = reading;
      }
      break;
    }
  }
  return longest;
}

void Multiwords::State::resolve_openings(std::vector<Token>& tokens) const {
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    if (tokens[i].whitespace) continue;
    const auto opening = longest_opening_at(tokens, i);
    if (!opening) continue;
    const PhraseTag& tag = tags_by_opening.at(opening->tag);
    const Reading plain{opening->lemma, tag.plain};
    const Reading closing{opening->lemma, tag.closing};
    if (has_reading(tokens[i], closing)) {
      remove_first_tagged(tokens[i], tag.closing);
      remove_first_tagged(tokens[i], tag.opening);
      add_reading(tokens[i], plain);
      continue;
    }
    replace_readings(tokens[i], plain);
    for (bool closed = false; !closed && ++i < tokens.size();) {
      if (tokens[i].whitespace) continue;
      closed = has_reading(tokens[i], closing);
      replace_readings(tokens[i], plain);
    }
  }
}

Multiwords::Multiwords(const std::filesystem::path& data) : state_(std::make_unique<State>(data)) {}

Multiwords::~Multiwords() = default;

void Multiwords::apply(Sentence& sentence) const {
  auto& tokens = sentence.tokens;
  bool opened = false;
  for (const std::uint32_t word : sentence.words) {
    if (!view(tokens[word].text).empty()) opened |= state_->annotate_phrases_at(tokens, word);
  }
  if (opened) state_->resolve_openings(tokens);
}
