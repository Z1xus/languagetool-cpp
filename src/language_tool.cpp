#include "language_tool.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "rules_text.hpp"
#include "unicode.hpp"

namespace {

constexpr int pass_limit = 4;
constexpr std::string_view soft_hyphen = "\u00AD";
constexpr std::string_view typographic_apostrophe = "’";
constexpr std::string_view replacement_character = "\uFFFD";
constexpr std::string_view spelling_rule = "MORFOLOGIK_RULE_EN_US";
constexpr std::string_view number_word_rule = "NUMBERS_IN_WORDS";
constexpr std::string_view repeated_beginning_rule = "ENGLISH_WORD_REPEAT_BEGINNING_RULE";
constexpr std::string_view repeated_space_rule = "WHITESPACE_RULE";

std::size_t valid_sequence_length(std::string_view text) {
  const auto byte = [&](std::size_t i) { return i < text.size() ? static_cast<unsigned char>(text[i]) : 0U; };
  const auto continues = [&](std::size_t i) { return (byte(i) & 0xC0U) == 0x80U; };
  const auto lead = byte(0);
  if (lead < 0x80) return 1;
  if (lead >= 0xC2 && lead <= 0xDF) return continues(1) ? 2 : 0;
  if (lead >= 0xE0 && lead <= 0xEF) {
    if (!continues(1) || !continues(2)) return 0;
    const bool overlong = lead == 0xE0 && byte(1) < 0xA0;
    const bool surrogate = lead == 0xED && byte(1) >= 0xA0;
    return overlong || surrogate ? 0 : 3;
  }
  if (lead >= 0xF0 && lead <= 0xF4) {
    if (!continues(1) || !continues(2) || !continues(3)) return 0;
    const bool overlong = lead == 0xF0 && byte(1) < 0x90;
    const bool beyond_unicode = lead == 0xF4 && byte(1) >= 0x90;
    return overlong || beyond_unicode ? 0 : 4;
  }
  return 0;
}

bool has_tag(const Token& token, Symbol tag) { return std::ranges::contains(token.readings, tag, &Reading::tag); }

void add_reading(Token& token, Reading reading) {
  if (token.readings.back().tag == Symbol::none) token.readings.pop_back();
  token.readings.push_back(reading);
}

void mark_sentence_end(Token& token) {
  static const Symbol tag = intern("SENT_END");
  if (!has_tag(token, tag)) add_reading(token, {token.readings.front().lemma, tag});
  token.sentence_end = true;
}

void mark_paragraph_end(Token& token) {
  static const Symbol tag = intern("PARA_END");
  if (!has_tag(token, tag)) add_reading(token, {token.readings.front().lemma, tag});
  token.paragraph_end = true;
}

void index_words(Sentence& sentence) {
  sentence.words.clear();
  for (std::uint32_t i = 0; i < sentence.tokens.size(); ++i) {
    const auto& token = sentence.tokens[i];
    if (!token.whitespace || token.sentence_start || token.sentence_end || token.paragraph_end) sentence.words.push_back(i);
  }
}

bool is_text_level(const Match& match) {
  static constexpr std::array<std::string_view, 6> rules{"UPPERCASE_SENTENCE_START", repeated_space_rule,  "SENTENCE_WHITESPACE",
                                                         "EN_UNPAIRED_BRACKETS",     "EN_UNPAIRED_QUOTES", repeated_beginning_rule};
  return std::ranges::contains(rules, match.rule) || match.rule.starts_with("EN_WORD_COHERENCY") || match.rule.starts_with("REP_");
}

bool is_pattern_rule(const Match& match) { return match.rule.contains('['); }

std::string_view rule_group(const Match& match) { return std::string_view(match.rule).substr(0, match.rule.find('[')); }

std::vector<Match> keep_first_of_group(std::vector<Match> matches) {
  std::ranges::stable_sort(matches, {}, &Match::from);
  std::vector<Match> kept;
  for (auto& match : matches) {
    const bool repeated =
        !kept.empty() && kept.back().from <= match.to && kept.back().to >= match.from && rule_group(kept.back()) == rule_group(match);
    if (!repeated) kept.push_back(std::move(match));
  }
  return kept;
}

void separate_from_contraction(Match& match, std::string_view wrong) {
  std::vector<std::string> suggestions;
  for (auto& suggestion : match.suggestions) {
    const auto starts_with_any = [&](auto... prefixes) { return (suggestion.starts_with(prefixes) || ...); };
    if (utf16_length(wrong) > 2) {
      if (wrong.starts_with("'") && !starts_with_any("'", "’", " ")) suggestion.insert(0, " ");
      if (wrong.starts_with("n't") && !starts_with_any("n't", "n’t")) suggestion.insert(0, " ");
    }
    if (!std::ranges::contains(suggestions, suggestion)) suggestions.push_back(std::move(suggestion));
  }
  match.suggestions = std::move(suggestions);
}

std::optional<std::string_view> second_word(std::string_view text) {
  const auto space = text.find(' ');
  if (space == std::string_view::npos || space + 1 == text.size()) return std::nullopt;
  return text.substr(space + 1, text.find(' ', space + 1) - space - 1);
}

bool repeats_suggestion(const Match& previous, const Match& match) {
  if (previous.suggestions.empty() || match.suggestions.empty()) return false;
  const std::string_view earlier = previous.suggestions.front();
  const std::string_view later = match.suggestions.front();
  if (match.from == previous.to && earlier.ends_with(",") && later.starts_with(", ")) return true;
  const auto space = later.find(' ');
  return match.from == previous.to + 1 && space != std::string_view::npos && space > 0 && !earlier.starts_with(' ') && second_word(later) &&
         second_word(earlier) == later.substr(0, space);
}

std::vector<Match> remove_overlaps(std::vector<Match> matches, std::string_view text) {
  const auto length = [&](const Match& match) { return utf16_length(text.substr(match.from, match.to - match.from)); };
  std::vector<Match> kept;
  for (auto& match : matches) {
    if (kept.empty() || (match.from >= kept.back().to && !repeats_suggestion(kept.back(), match))) {
      kept.push_back(std::move(match));
    } else if (std::pair(match.priority, length(match)) >= std::pair(kept.back().priority, length(kept.back()))) {
      kept.back() = std::move(match);
    }
  }
  return kept;
}

bool is_ascii_space(char character) { return character == ' ' || (character >= '\t' && character <= '\r'); }

bool looks_like_code(std::string_view text) {
  constexpr std::string_view opening = "\"'([";
  constexpr std::string_view closing = ".,;:!?)]\"'";
  constexpr std::string_view code_characters = "0123456789_/\\@.:=<>(){}[]`#$%&|~^+*";
  text.remove_prefix(std::min(text.find_first_not_of(opening), text.size()));
  text = text.substr(0, text.find_last_not_of(closing) + 1);
  return text.starts_with('-') || text.find_first_of(code_characters) != std::string_view::npos;
}

std::size_t next_character(std::string_view text, std::size_t index) {
  do ++index;
  while (index < text.size() && (static_cast<unsigned char>(text[index]) & 0xC0U) == 0x80U);
  return index;
}

bool is_letter(std::string_view character) { return lowercase(character) != uppercase(character); }

bool contains_letter(std::string_view text) {
  for (std::size_t i = 0; i < text.size(); i = next_character(text, i)) {
    if (is_letter(text.substr(i, next_character(text, i) - i))) return true;
  }
  return false;
}

bool looks_like_name(std::string_view sentence_before, std::string_view word) {
  const auto first_size = next_character(word, 0);
  const auto first = word.substr(0, first_size);
  const auto rest = word.substr(first_size);
  return lowercase(rest) != rest || (lowercase(first) != first && contains_letter(sentence_before));
}

const Sentence& sentence_at(const Document& document, std::uint32_t offset) {
  return *std::prev(std::ranges::upper_bound(document.sentences, offset, {}, &Sentence::offset));
}

std::vector<bool> foreign_sentences(const Document& document, std::span<const Match> matches) {
  std::vector<std::ptrdiff_t> misspelled(document.sentences.size());
  for (const auto& match : matches) {
    if (match.rule == spelling_rule) ++misspelled[&sentence_at(document, match.from) - document.sentences.data()];
  }
  std::vector<bool> foreign;
  for (std::size_t i = 0; i < document.sentences.size(); ++i) {
    const auto words = std::ranges::count_if(document.sentences[i].tokens, [](const Token& token) {
      const auto text = view(token.text);
      return next_character(text, 0) < text.size() && contains_letter(text);
    });
    const bool is_short_selection = document.sentences.size() == 1 && misspelled[i] <= 2;
    foreign.push_back(!is_short_selection && misspelled[i] * 2 > words);
  }
  return foreign;
}

bool changes_name(const Document& document, const Match& match) {
  const auto& sentence = sentence_at(document, match.from);
  const auto before = document.text.substr(sentence.offset, match.from - sentence.offset);
  return looks_like_name(before, document.text.substr(match.from, match.to - match.from));
}

bool is_already_applied(std::string_view text, const Match& match) {
  const std::string_view suggestion = match.suggestions.front();
  return suggestion.size() > match.to - match.from && text.substr(match.from).starts_with(suggestion);
}

bool is_indentation(std::string_view text, const Match& match) {
  return match.rule == repeated_space_rule && (match.from == 0 || text[match.from - 1] == '\n');
}

struct CodeSpan {
  std::size_t from;
  std::size_t to;
};

std::vector<CodeSpan> code_spans(std::string_view text) {
  std::vector<CodeSpan> spans;
  std::size_t position = 0;
  while ((position = text.find('`', position)) != std::string_view::npos) {
    const auto code = std::min(text.find_first_not_of('`', position), text.size());
    const auto fence = text.substr(position, code - position);
    const auto closing_fence = text.find(fence, code);
    if (closing_fence == std::string_view::npos) {
      position = code;
    } else {
      spans.push_back({position, closing_fence + fence.size()});
      position = spans.back().to;
    }
  }
  return spans;
}

std::vector<CodeSpan> code_words(std::string_view text) {
  std::vector<CodeSpan> spans;
  for (std::size_t from = 0; from < text.size();) {
    const auto to = static_cast<std::size_t>(std::ranges::find_if(text.substr(from), is_ascii_space) - text.begin());
    if (looks_like_code(text.substr(from, to - from))) spans.push_back({from, to});
    from = to + 1;
  }
  return spans;
}

bool is_code(std::span<const CodeSpan> spans, const Match& match) {
  const auto span = std::ranges::upper_bound(spans, match.from, {}, &CodeSpan::to);
  return span != spans.end() && span->from < match.to;
}

std::string normalized_text(const Document& document, const Match& match) {
  std::string text(document.text.substr(match.from, match.to - match.from));
  const auto& sentence = sentence_at(document, match.from);
  const auto token = std::ranges::find_if(sentence.tokens, [&](const Token& candidate) {
    return candidate.typographic_apostrophe && candidate.start == match.from - sentence.offset;
  });
  if (token != sentence.tokens.end()) text.replace(0, token->end - token->start, view(token->text));
  return text;
}

std::vector<Match> clean(std::vector<Match> matches, const Document& document) {
  const auto sentence_level = std::ranges::stable_partition(matches, is_text_level);
  auto sentence_matches = keep_first_of_group({std::move_iterator(sentence_level.begin()), std::move_iterator(sentence_level.end())});
  matches.erase(sentence_level.begin(), sentence_level.end());
  std::ranges::move(sentence_matches, std::back_inserter(matches));

  matches = keep_first_of_group(std::move(matches));
  for (auto& match : matches) {
    if (is_pattern_rule(match)) separate_from_contraction(match, normalized_text(document, match));
  }
  return remove_overlaps(std::move(matches), document.text);
}

}  // namespace

std::string replace_invalid_utf8(std::string_view text) {
  std::string valid;
  valid.reserve(text.size());
  while (!text.empty()) {
    const auto size = valid_sequence_length(text);
    valid.append(size ? text.substr(0, size) : replacement_character);
    text.remove_prefix(std::max<std::size_t>(size, 1));
  }
  return valid;
}

LanguageTool::LanguageTool(const std::filesystem::path& data)
    : tagger_(data),
      synthesizer_(data),
      speller_(data),
      segmenter_(data, tagger_),
      chunker_(data),
      disambiguator_(data, tagger_, synthesizer_, speller_),
      pattern_rules_(data, tagger_, synthesizer_, speller_),
      coded_rules_(data, speller_),
      spelling_rule_(data, speller_, tagger_, synthesizer_) {}

Sentence LanguageTool::analyze_sentence(std::string_view text) const {
  static const Symbol sentence_start = intern("SENT_START");
  Sentence sentence{.text = text, .offset = 0, .tokens = {}, .words = {}, .raw_tokens = {}};
  auto& tokens = sentence.tokens;
  for (const auto original : segmenter_.tokens(text)) {
    Token token;
    token.start = static_cast<std::uint32_t>(original.data() - text.data());
    token.end = token.start + static_cast<std::uint32_t>(original.size());
    token.text = original.contains(soft_hyphen) ? intern(rules::replace_all(original, soft_hyphen, "")) : intern(original);
    const auto word = view(token.text);
    if (word.size() > typographic_apostrophe.size() && word.contains(typographic_apostrophe)) {
      token.text = intern(rules::replace_all(word, typographic_apostrophe, "'"));
      token.typographic_apostrophe = true;
    }
    token.whitespace = rules::is_whitespace(view(token.text));
    token.linebreak = std::ranges::contains(std::array<std::string_view, 4>{"\n", "\r\n", "\r", "\n\r"}, view(token.text));
    token.readings = tagger_.tag(token.text);
    if (token.readings.empty()) token.readings.emplace_back();
    tokens.push_back(std::move(token));
  }
  chunker_.add_chunks(tokens);

  for (std::size_t i = 1; i < tokens.size(); ++i) {
    if (rules::is_whitespace(view(tokens[i - 1].text))) tokens[i].whitespace_before = tokens[i - 1].text;
  }

  Token first;
  first.sentence_start = true;
  first.whitespace = true;
  first.readings.push_back({Symbol::none, sentence_start});
  tokens.insert(tokens.begin(), std::move(first));
  const auto last = std::ranges::find_last_if(tokens, [](const Token& token) { return !token.whitespace; });
  auto& sentence_end = last.empty() ? tokens.back() : last.front();
  mark_sentence_end(sentence_end);
  if (&sentence_end == &tokens.back() && sentence_end.linebreak) mark_paragraph_end(sentence_end);

  sentence.raw_tokens = tokens;
  index_words(sentence);
  disambiguator_.disambiguate(sentence);
  return sentence;
}

Document LanguageTool::analyze(std::string_view text) const { return analyze(text, {}); }

Document LanguageTool::analyze(std::string_view text, Document previous) const {
  std::unordered_map<std::string_view, Sentence*> known;
  for (auto& sentence : previous.sentences) {
    if (&sentence != &previous.sentences.back()) known.emplace(sentence.text, &sentence);
  }
  Document document{text, {}};
  std::uint32_t offset = 0;
  for (const auto part : segmenter_.sentences(text)) {
    const auto unchanged = known.extract(part);
    auto& sentence = document.sentences.emplace_back(unchanged ? std::move(*unchanged.mapped()) : analyze_sentence(part));
    sentence.text = part;
    sentence.offset = offset;
    offset += static_cast<std::uint32_t>(part.size());
  }
  if (document.sentences.empty()) return document;
  auto& last = document.sentences.back();
  mark_paragraph_end(last.tokens.back());
  mark_paragraph_end(last.raw_tokens.back());
  index_words(last);
  return document;
}

std::vector<Match> LanguageTool::check_all(const Document& document) const {
  std::vector<Match> matches;
  coded_rules_.check(document, matches);
  pattern_rules_.check(document, matches);
  spelling_rule_.check(document, matches);
  return matches;
}

std::vector<Match> LanguageTool::check(std::string_view text) const {
  const auto document = analyze(text);
  return clean(check_all(document), document);
}

std::string LanguageTool::correct(std::string_view text) const {
  std::string current(text);
  std::unordered_set<std::string> seen;
  Document document;
  for (int pass = 0; pass < pass_limit; ++pass) {
    const auto [source, is_new] = seen.insert(current);
    if (!is_new) break;
    document = analyze(*source, std::move(document));
    const auto all_matches = check_all(document);
    const auto code = code_spans(current);
    const auto words_like_code = code_words(current);
    const auto foreign = foreign_sentences(document, all_matches);
    std::string corrected;
    std::size_t copied = 0;
    for (const auto& match : clean(all_matches, document)) {
      if (match.suggestions.empty() || match.rule == repeated_beginning_rule) continue;
      if (is_already_applied(current, match) || is_indentation(current, match) || is_code(code, match)) continue;
      const bool changes_spelling = match.rule == spelling_rule || rule_group(match) == number_word_rule;
      const auto sentence = &sentence_at(document, match.from) - document.sentences.data();
      if (changes_spelling && (foreign[sentence] || is_code(words_like_code, match) || changes_name(document, match))) continue;
      corrected.append(current, copied, match.from - copied).append(match.suggestions.front());
      copied = match.to;
    }
    corrected.append(current, copied);
    current = std::move(corrected);
  }
  return current;
}
