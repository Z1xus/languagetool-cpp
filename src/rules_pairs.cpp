#include "rules_pairs.hpp"

#include <algorithm>
#include <optional>

#include "regex.hpp"
#include "rules_text.hpp"

namespace rules {

namespace {

constexpr std::string_view opening_brackets = "[({";
constexpr std::string_view closing_brackets = "])}";

struct Bracket {
  char symbol;
  std::uint32_t position;
  const Sentence* sentence;
  bool closing() const { return closing_brackets.contains(symbol); }
};

struct PendingBracket {
  char symbol;
  std::size_t match_index;
};

char opening_of(char closing) { return opening_brackets[closing_brackets.find(closing)]; }

std::optional<char> bracket_in(std::string_view text) {
  if (text.size() != 1 || (!opening_brackets.contains(text[0]) && !closing_brackets.contains(text[0]))) return std::nullopt;
  return text[0];
}

bool ends_smiley_or_url(const Sentence& sentence, std::size_t i, char bracket) {
  const auto previous = view(word(sentence, i - 1).text);
  if ((previous.starts_with("http://") || previous.starts_with("https://")) && previous.contains('(')) return true;
  if (bracket != '(' && bracket != ')') return false;
  const auto is_eyes = [](std::string_view text) { return text == ":" || text == ";"; };
  if (i >= 2 && previous == "-" && is_eyes(view(word(sentence, i - 2).text))) return true;
  return is_eyes(previous) && !preceded_by_whitespace(word(sentence, i));
}

bool closes_list_number(const Sentence& sentence, std::size_t i) {
  static const Regex numeral("\\d{1,2}?[a-z']*|M*(D?C{0,3}|C[DM])(L?X{0,3}|X[LC])(V?I{0,3}|I[VX])$", Regex::Case::insensitive);
  const bool number_with_dot = i > 2 && (word(sentence, i - 3).sentence_start || preceded_by_whitespace(word(sentence, i - 2))) &&
                               view(word(sentence, i - 1).text) == "." && numeral.matches(view(word(sentence, i - 2).text));
  return number_with_dot || (i > 1 && numeral.matches(view(word(sentence, i - 1).text)));
}

std::vector<Bracket> unmatched_brackets(const Document& document) {
  std::vector<Bracket> open;
  for (const Sentence& sentence : document.sentences) {
    for (std::size_t i = 1; i < word_count(sentence); ++i) {
      const auto symbol = bracket_in(view(word(sentence, i).text));
      if (!symbol || ends_smiley_or_url(sentence, i, *symbol)) continue;
      const Bracket bracket{*symbol, sentence.offset + word(sentence, i).start, &sentence};
      if (bracket.closing()) {
        if (!open.empty() && open.back().symbol == opening_of(*symbol)) {
          open.pop_back();
          continue;
        }
        if (*symbol == ')' && closes_list_number(sentence, i)) continue;
      }
      open.push_back(bracket);
    }
  }
  return open;
}

bool surround_middle_bracket(const std::vector<Bracket>& brackets) {
  if (brackets.size() <= 2 || brackets.size() % 2 == 0) return false;
  const auto last = closing_brackets.find(brackets.back().symbol);
  return std::ranges::all_of(brackets.begin(), brackets.begin() + brackets.size() / 2,
                             [&](const Bracket& bracket) { return opening_brackets.find(bracket.symbol) == last; });
}

bool ends_list_letter(std::string_view text, std::uint32_t position) {
  const auto is_ascii_letter = [](char character) {
    return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z');
  };
  if (position == 0 || position + 1 >= text.size() || text[position] != ')' || !is_ascii_letter(text[position - 1])) return false;
  return position == 1 || text[position - 2] == '\n';
}

bool ends_like_sentence(const Sentence& sentence) {
  const auto text = trim(sentence.text);
  return text.ends_with('.') || text.ends_with('?') || text.ends_with('!');
}

bool is_one_of(Symbol text, const std::vector<Symbol>& options) { return std::ranges::contains(options, text); }

struct Quote {
  Symbol symbol;
  std::uint32_t from;
  std::uint32_t to;
};

const Symbol double_quote = intern("\"");
const Symbol single_quote = intern("'");
const std::vector<Symbol> opening_quotes = {intern("“"), double_quote, single_quote, intern("‘")};
const std::vector<Symbol> closing_quotes = {intern("”"), double_quote, single_quote, intern("’")};

bool is_symmetric(Symbol quote) { return quote == double_quote || quote == single_quote; }

Symbol opening_of(Symbol closing) { return opening_quotes[std::ranges::find(closing_quotes, closing) - closing_quotes.begin()]; }

bool is_punctuation(Symbol text) {
  const auto character = view(text);
  if (character == "…" || character == "–" || character == "—") return true;
  return character.size() == 1 && std::string_view("!#$%&()*+,-./:;<=>?@[\\]^`{|}~").contains(character);
}

bool ends_clause(Symbol text) {
  const auto character = view(text);
  return character == "?" || character == "." || character == "!" || character == ",";
}

bool starts_word(const Sentence& sentence, std::size_t i) {
  return word(sentence, i - 1).sentence_start || preceded_by_whitespace(word(sentence, i));
}

bool stands_alone(const Sentence& sentence, std::size_t i) {
  const bool last = i + 1 == word_count(sentence);
  if (starts_word(sentence, i) && (last || preceded_by_whitespace(word(sentence, i + 1)))) return true;
  if (last || !is_symmetric(word(sentence, i).text)) return false;
  const Token& next = word(sentence, i + 1);
  return !preceded_by_whitespace(word(sentence, i)) && !preceded_by_whitespace(next) && is_punctuation(word(sentence, i - 1).text) &&
         view(next.text) != "." && is_punctuation(next.text);
}

bool follows_opening_quote(const Sentence& sentence, std::size_t i) {
  for (std::size_t j = i - 1; j > 0; --j) {
    if (word(sentence, j).text == word(sentence, i).text || !is_one_of(word(sentence, j).text, opening_quotes)) return false;
    if (starts_word(sentence, j)) return true;
  }
  return true;
}

bool opens_quotation(const Sentence& sentence, std::size_t i) {
  const Symbol text = word(sentence, i).text;
  if (!is_one_of(text, opening_quotes) || stands_alone(sentence, i)) return false;
  if (!is_symmetric(text) || starts_word(sentence, i)) return true;
  if (i + 1 < word_count(sentence) && !preceded_by_whitespace(word(sentence, i + 1))) {
    const Symbol previous = word(sentence, i - 1).text;
    if (!ends_clause(word(sentence, i + 1).text) && is_punctuation(previous)) return true;
    if (view(previous).ends_with('-')) return true;
  }
  return follows_opening_quote(sentence, i);
}

bool closes_quotation(const Sentence& sentence, std::size_t i, const std::vector<Quote>& open) {
  const Symbol text = word(sentence, i).text;
  if (!is_one_of(text, closing_quotes)) return false;
  return !stands_alone(sentence, i) || (is_symmetric(text) && std::ranges::contains(open, text, &Quote::symbol));
}

bool is_apostrophe(const Token& token) {
  static const std::vector<Symbol> tags = {intern("_apostrophe_contraction_"), intern("POS"), intern("NNP")};
  return std::ranges::any_of(tags, [&](Symbol tag) { return has_tag(token, tag); });
}

bool contains_inches(std::string_view text) {
  for (auto quote = text.find('"', 1); quote != std::string_view::npos; quote = text.find('"', quote + 1)) {
    if (text[quote - 1] >= '0' && text[quote - 1] <= '9') return true;
  }
  return false;
}

}  // namespace

void check_unpaired_brackets(const Document& document, std::vector<Match>& matches) {
  const auto brackets = unmatched_brackets(document);
  if (brackets.empty()) return;
  const auto to_match = [](const Bracket& bracket) {
    return Match{"EN_UNPAIRED_BRACKETS", bracket.position, bracket.position + 1, {}, -1};
  };
  if (surround_middle_bracket(brackets)) {
    const Bracket& middle = brackets[brackets.size() / 2];
    if (!ends_list_letter(document.text, middle.position)) matches.push_back(to_match(middle));
    return;
  }

  std::vector<Match> found;
  std::vector<PendingBracket> pending;
  for (const Bracket& bracket : brackets) {
    if (bracket.closing() && !pending.empty() && pending.back().symbol == opening_of(bracket.symbol) &&
        pending.back().match_index < found.size()) {
      found.erase(found.begin() + static_cast<std::ptrdiff_t>(pending.back().match_index));
      pending.pop_back();
      continue;
    }
    pending.push_back({bracket.symbol, found.size()});
    if (ends_list_letter(document.text, bracket.position)) continue;
    const bool still_being_typed =
        !bracket.closing() && bracket.sentence == &document.sentences.back() && !ends_like_sentence(*bracket.sentence);
    if (!still_being_typed) found.push_back(to_match(bracket));
  }
  std::ranges::move(found, std::back_inserter(matches));
}

void check_unpaired_quotes(const Document& document, std::vector<Match>& matches) {
  std::vector<Quote> open;
  Symbol last_apostrophe = Symbol::none;
  bool after_inches = false;
  const auto report = [&](const Quote& quote) { matches.push_back({"EN_UNPAIRED_QUOTES", quote.from, quote.to, {}, 0}); };
  const auto report_open_from = [&](std::size_t first) {
    while (open.size() > first) {
      report(open.back());
      open.pop_back();
    }
  };

  for (const Sentence& sentence : document.sentences) {
    for (std::size_t i = 1; i < word_count(sentence); ++i) {
      const Token& token = word(sentence, i);
      if (!is_one_of(token.text, opening_quotes) && !is_one_of(token.text, closing_quotes)) continue;
      const bool opens = opens_quotation(sentence, i);
      if (!opens && !closes_quotation(sentence, i, open)) continue;
      if (is_apostrophe(token)) {
        last_apostrophe = token.text;
        continue;
      }
      const Quote quote{token.text, sentence.offset + token.start, sentence.offset + token.end};
      const Symbol opening = opens ? token.text : opening_of(token.text);
      const auto partner = static_cast<std::size_t>(std::ranges::find(open, opening, &Quote::symbol) - open.begin());
      if (opens) {
        if (token.text == double_quote) after_inches = false;
        if (last_apostrophe == token.text) last_apostrophe = Symbol::none;
        report_open_from(partner);
        open.push_back(quote);
        continue;
      }
      const bool inches = token.text == double_quote && contains_inches(sentence.text);
      if (partner < open.size()) {
        report_open_from(partner + 1);
        open.pop_back();
        if (last_apostrophe == opening) last_apostrophe = Symbol::none;
        if (inches) after_inches = true;
      } else if (inches || (token.text == double_quote && after_inches)) {
        after_inches = false;
      } else if (last_apostrophe == token.text) {
        last_apostrophe = Symbol::none;
      } else {
        report(quote);
      }
    }
  }
  report_open_from(0);
}

}  // namespace rules
