#include "segmentation.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <pugixml.hpp>
#include <ranges>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>

#include "regex.hpp"
#include "rules_text.hpp"

namespace {

using Pieces = std::vector<std::string_view>;

constexpr std::size_t max_cached_splits = 1 << 16;

std::string bounded_repeats(std::string_view pattern) {
  static const Regex star(R"((?<!\\)\*)");
  static const Regex plus(R"((?<![\\?*+])\+)");
  return plus.replace_all(star.replace_all(pattern, "{0,100}"), "{1,100}");
}

std::string_view fixed_ending(std::string_view pattern) {
  std::size_t start = 0;
  int depth = 0;
  bool in_class = false;
  for (std::size_t i = 0; i < pattern.size(); ++i) {
    const char c = pattern[i];
    if (c == '\\') {
      ++i;
    } else if (in_class) {
      in_class = c != ']';
    } else if (c == '[') {
      in_class = true;
    } else if (c == '|' && depth == 0) {
      return {};
    } else if (std::string_view("()?*+{}").contains(c)) {
      depth += (c == '(') - (c == ')');
      start = i + 1;
    }
  }
  return pattern.substr(start);
}

std::string break_pattern(const std::string& before, const std::string& after) {
  if (before.empty()) return "(?=" + after + ")";
  return "(?>" + before + ")(?:(?=" + after + ")|(*SKIP)(*FAIL))";
}

std::string exception_pattern(std::string_view before, const std::string& after) {
  static constexpr std::string_view word_boundary = "\\b";
  std::string pattern;
  // pcre2 jit misses matches of variable-length lookbehinds that end with an assertion
  if (fixed_ending(before).ends_with(word_boundary)) {
    pattern += word_boundary;
    before.remove_suffix(word_boundary.size());
  }
  if (const std::string_view ending = fixed_ending(before); !ending.empty()) pattern += "(?<=" + std::string(ending) + ")";
  if (!after.empty()) pattern += "(?=" + after + ")";
  if (!before.empty()) pattern += "(?<=" + bounded_repeats(before) + ")";
  return pattern;
}

struct BreakRule {
  Regex position;
  std::optional<Regex> exceptions;
};

std::vector<BreakRule> read_break_rules(const std::filesystem::path& path, std::string_view language) {
  pugi::xml_document document;
  if (!document.load_file(path.c_str())) throw std::runtime_error("cannot read " + path.string());
  const pugi::xml_node body = document.child("srx").child("body");
  std::vector<BreakRule> rules;
  std::string exceptions;
  for (const pugi::xml_node map : body.child("maprules").children("languagemap")) {
    if (!Regex(map.attribute("languagepattern").value()).matches(language)) continue;
    const pugi::xml_node rule_set =
        body.child("languagerules").find_child_by_attribute("languagerule", "languagerulename", map.attribute("languagerulename").value());
    for (const pugi::xml_node rule : rule_set.children("rule")) {
      const std::string before = rule.child_value("beforebreak");
      const std::string after = rule.child_value("afterbreak");
      if (rule.attribute("break").value() != std::string_view("no")) {
        rules.push_back({.position = Regex(break_pattern(before, after)), .exceptions = {}});
        if (!exceptions.empty()) rules.back().exceptions.emplace("\\G(?:" + exceptions + ")");
        continue;
      }
      if (!exceptions.empty()) exceptions += '|';
      exceptions += exception_pattern(before, after);
    }
  }
  return rules;
}

class BreakSearch {
 public:
  BreakSearch(const BreakRule& rule, std::string_view text) : rule_(&rule), text_(text) { advance_from(0); }

  std::size_t position() const { return position_; }
  bool exhausted() const { return position_ == std::string_view::npos; }
  bool is_exception() const { return rule_->exceptions && rule_->exceptions->find(text_, position_); }

  void cut(std::size_t end) {
    if (start_ < end) advance_from(end);
  }

  void advance_past(std::size_t end) {
    while (position_ <= end) advance_from(start_ == position_ ? position_ + 1 : position_);
  }

 private:
  void advance_from(std::size_t from) {
    if (from <= text_.size() && rule_->position.find(text_, from, groups_)) {
      std::tie(start_, position_) = groups_[0];
    } else {
      start_ = position_ = std::string_view::npos;
    }
  }

  const BreakRule* rule_;
  std::string_view text_;
  Regex::Groups groups_;
  std::size_t start_ = 0;
  std::size_t position_ = 0;
};

std::size_t apostrophe_size(std::string_view text) { return text.starts_with('\'') ? 1 : text.starts_with("’") ? 3 : 0; }

bool contains_apostrophe(std::string_view text) { return text.contains('\'') || text.contains("’"); }

bool is_variation_selector(std::string_view token) {
  return token.size() == 3 && token.starts_with("\xEF\xB8") && static_cast<unsigned char>(token[2]) <= 0x8F;
}

std::string_view span(std::string_view first, std::string_view last) {
  return {first.data(), static_cast<std::size_t>(last.data() + last.size() - first.data())};
}

bool is_sentence_punctuation(std::string_view token) { return token.size() == 1 && std::string_view(".,;:!?").contains(token[0]); }

bool may_follow_url(std::string_view token) {
  static constexpr std::array<std::string_view, 9> marks{"\"", "»", "«", "‘", "’", "“", "”", "'", "."};
  return rules::is_whitespace(token) || std::ranges::contains(marks, token);
}

struct TextHash {
  using is_transparent = void;
  std::size_t operator()(std::string_view text) const { return std::hash<std::string_view>()(text); }
};

}  // namespace

struct Segmenter::State {
  State(const std::filesystem::path& data, const Tagger& tagger)
      : tagger(tagger), break_rules(read_break_rules(data / "resource/segment.srx", "en_two")) {}

  bool is_tagged(std::string_view word) const {
    std::string normalized;
    for (std::size_t i = 0; i < word.size();) {
      if (const std::size_t size = apostrophe_size(word.substr(i))) {
        normalized += '\'';
        i += size;
      } else if (word.substr(i).starts_with("\u00AD")) {
        i += 2;
      } else {
        normalized += word[i++];
      }
    }
    return std::ranges::any_of(tagger.tag(intern(normalized)), [](const Reading& reading) { return reading.tag != Symbol::none; });
  }

  void add_word(std::string_view word, Pieces& pieces) const {
    while (word.starts_with('-')) {
      pieces.push_back(word.substr(0, 1));
      word.remove_prefix(1);
    }
    const std::size_t core_size = word.find_last_not_of('-') + 1;
    const std::string_view core = word.substr(0, core_size);
    if (core.contains('-') || contains_apostrophe(core)) {
      add_compound(core, pieces);
    } else if (!core.empty()) {
      pieces.push_back(core);
    }
    for (std::size_t i = core_size; i < word.size(); ++i) pieces.push_back(word.substr(i, 1));
  }

  void add_compound(std::string_view word, Pieces& pieces) const {
    if (is_tagged(word) || unsplit_names.matches(word)) {
      pieces.push_back(word);
      return;
    }
    std::size_t start = 0;
    for (std::size_t i = 0; i < word.size();) {
      const std::size_t size = apostrophe_size(word.substr(i));
      if (size == 0) {
        ++i;
        continue;
      }
      if (i > start) pieces.push_back(word.substr(start, i - start));
      pieces.push_back(word.substr(i, size));
      start = i += size;
    }
    if (start < word.size()) pieces.push_back(word.substr(start));
  }

  Pieces split(std::string_view token) const {
    Pieces pieces;
    if (contains_apostrophe(token)) {
      Regex::Groups groups;
      for (const Regex& contraction : contractions) {
        if (!contraction.find(token, 0, groups)) continue;
        for (const auto [start, end] : groups | std::views::drop(1)) add_word(token.substr(start, end - start), pieces);
        return pieces;
      }
    }
    add_word(token, pieces);
    return pieces;
  }

  void add_token(std::string_view token, Pieces& pieces) {
    if (!token.contains('-') && !contains_apostrophe(token)) {
      pieces.push_back(token);
      return;
    }
    auto known = split_sizes.find(token);
    if (known == split_sizes.end()) {
      if (split_sizes.size() >= max_cached_splits) split_sizes.clear();
      known = split_sizes.try_emplace(std::string(token)).first;
      for (const std::string_view piece : split(token)) known->second.push_back(piece.size());
    }
    for (const std::size_t size : known->second) {
      pieces.push_back(token.substr(0, size));
      token.remove_prefix(size);
    }
  }

  Pieces split_words(std::string_view sentence) {
    Pieces pieces;
    Regex::Groups groups;
    for (std::size_t position = 0; word_or_character.find(sentence, position, groups); position = groups[0].second) {
      const std::string_view token = sentence.substr(position, groups[0].second - position);
      if (!pieces.empty() && is_variation_selector(token)) {
        pieces.back() = span(pieces.back(), token);
      } else {
        add_token(token, pieces);
      }
    }
    return pieces;
  }

  Pieces join_emails(std::string_view sentence, const Pieces& pieces) const {
    Pieces joined;
    Regex::Groups groups;
    std::size_t position = 0;
    std::size_t next = 0;
    for (std::size_t from = 0; email.find(sentence, from, groups); from = groups[0].second) {
      const auto [start, end] = groups[0];
      for (; position < end; position += pieces[next++].size()) {
        if (position < start) joined.push_back(pieces[next]);
        if (position == start) joined.push_back(sentence.substr(start, end - start));
      }
    }
    joined.append_range(pieces | std::views::drop(next));
    return joined;
  }

  bool url_starts_at(const Pieces& pieces, std::size_t i) const {
    const auto is = [&](std::size_t offset, std::string_view text) { return i + offset < pieces.size() && pieces[i + offset] == text; };
    const auto is_domain = [&](std::size_t offset) { return domain.matches(pieces[i + offset]); };
    if ((is(0, "http") || is(0, "https") || is(0, "ftp")) && is(1, ":") && is(2, "/") && is(3, "/")) return true;
    if (!is(1, ".")) return false;
    if (is(0, "www")) return true;
    if (is(3, "/")) return is_domain(0) && is_domain(2);
    return is(3, ".") && is(5, "/") && is_domain(0) && is_domain(2) && is_domain(4);
  }

  bool url_ends_at(const Pieces& pieces, std::size_t i, std::optional<std::string_view> quote) const {
    const std::string_view token = pieces[i];
    if (rules::is_whitespace(token) || token == ")" || token == "]" || !url_characters.matches(token)) return true;
    if (i + 1 == pieces.size()) return token == "." || token == quote;
    return may_follow_url(pieces[i + 1]) && (is_sentence_punctuation(token) || token == quote);
  }

  Pieces join_urls(const Pieces& pieces) const {
    Pieces joined;
    std::optional<std::size_t> url_start;
    std::optional<std::string_view> quote;
    for (std::size_t i = 0; i < pieces.size(); ++i) {
      if (!url_start && url_starts_at(pieces, i)) {
        url_start = i;
        if (i > 0) quote = pieces[i - 1];
      } else if (!url_start) {
        joined.push_back(pieces[i]);
      } else if (url_ends_at(pieces, i, quote)) {
        joined.push_back(span(pieces[*url_start], pieces[i - 1]));
        joined.push_back(pieces[i]);
        url_start.reset();
        quote.reset();
      }
    }
    if (url_start) joined.push_back(span(pieces[*url_start], pieces.back()));
    return joined;
  }

  const Tagger& tagger;
  std::vector<BreakRule> break_rules;
  Regex word_or_character{
      R"([±§©@€£¥$\p{L}\d\-\u0300-\u036F\u00A8°%‰‱&\uFFFD\u00AD\u00AC\uFF0C\uFF1F'’]+|[^±§©@€£¥$\p{L}\d\-\u0300-\u036F\u00A8°%‰‱&\uFFFD\u00AD\u00AC\uFF0C\uFF1F'’])"};
  std::array<Regex, 4> contractions{
      Regex(R"(^(fo['’]c['’]sle|rec['’][ds]|OK['’]d|cc['’][ds]|DJ['’][d]|[pd]m['’]d|rsvp['’]d)$)", Regex::Case::insensitive),
      Regex("^(['’]?)(are|is|were|was|do|does|did|have|has|had|wo|would|ca|could|sha|should|must|ai|ought|might|need|may|am|dare|das|dass|"
            "hai|"
            "used|use)(n['’]t)$",
            Regex::Case::insensitive),
      Regex("^(.+)(['’]m|['’]re|['’]ll|['’]ve|['’]d|['’]s)(['’-]?)$", Regex::Case::insensitive),
      Regex("^(['’]t)(was|were|is)$", Regex::Case::insensitive),
  };
  Regex unsplit_names{"mers-cov|mcgraw-hill|sars-cov-2|sars-cov|ph-metre|ph-metres|anti-ivg|anti-uv|anti-vih|al-qaida",
                      Regex::Case::insensitive};
  Regex email{
      R"((?<!:)@?\b[a-zA-Z0-9.!#$%&'*+/=?^_`{|}~-]+@((\[[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}\])|(([a-zA-Z\-0-9]+\.)+[a-zA-Z]{2,}))\b)"};
  Regex domain{"[a-zA-Z0-9][a-zA-Z0-9-]+"};
  Regex url_characters{"[a-zA-ZÄÖÜäöü0-9/%$-_.+!*'(),?#~]+"};
  std::unordered_map<std::string, std::vector<std::size_t>, TextHash, std::equal_to<>> split_sizes;
};

Segmenter::Segmenter(const std::filesystem::path& data, const Tagger& tagger) : state_(std::make_unique<State>(data, tagger)) {}

Segmenter::~Segmenter() = default;

std::vector<std::string_view> Segmenter::sentences(std::string_view text) const {
  std::vector<BreakSearch> searches;
  for (const BreakRule& rule : state_->break_rules) searches.emplace_back(rule, text);
  Pieces sentences;
  std::size_t start = 0;
  while (start < text.size()) {
    const auto next = std::ranges::min_element(searches, {}, &BreakSearch::position);
    if (next->exhausted()) {
      sentences.push_back(text.substr(start));
      break;
    }
    const std::size_t end = next->position();
    if (end > start && !next->is_exception()) {
      sentences.push_back(text.substr(start, end - start));
      start = end;
      for (BreakSearch& search : searches) search.cut(end);
    }
    for (BreakSearch& search : searches) search.advance_past(end);
  }
  return sentences;
}

std::vector<std::string_view> Segmenter::tokens(std::string_view sentence) const {
  Pieces pieces = state_->split_words(sentence);
  if (sentence.contains('@')) pieces = state_->join_emails(sentence, pieces);
  if (sentence.contains('/') || sentence.contains("www.")) pieces = state_->join_urls(pieces);
  return pieces;
}
