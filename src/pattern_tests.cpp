#include "pattern_tests.hpp"

#include <algorithm>
#include <optional>
#include <set>

#include "unicode.hpp"

namespace {

constexpr std::size_t longest_tested_text = 250;
constexpr std::size_t row_limit = 16384;
constexpr char32_t widest_expanded_range = 10;

using Values = std::set<std::string>;

struct TooComplex {};

std::vector<char32_t> decode(std::string_view text) {
  std::vector<char32_t> characters;
  characters.reserve(text.size());
  for (std::size_t i = 0; i < text.size();) {
    const auto lead = static_cast<unsigned char>(text[i]);
    const std::size_t length = lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
    char32_t character = length == 1 ? lead : lead & (0x7F >> length);
    for (std::size_t k = 1; k < length && i + k < text.size(); ++k)
      character = (character << 6) | (static_cast<unsigned char>(text[i + k]) & 0x3F);
    characters.push_back(character);
    i += length;
  }
  return characters;
}

std::string encode(char32_t character) {
  std::string encoded;
  append_utf8(encoded, character);
  return encoded;
}

class PossibleValues {
 public:
  explicit PossibleValues(std::string_view pattern) : text_(decode(pattern)) {}

  std::optional<Values> parse() {
    try {
      auto values = disjunction();
      if (position_ != text_.size()) return std::nullopt;
      return values;
    } catch (const TooComplex&) {
      return std::nullopt;
    }
  }

 private:
  bool at_end() const { return position_ == text_.size(); }
  char32_t peek() const { return at_end() ? U'\0' : text_[position_]; }
  bool take(char32_t expected) {
    if (at_end() || text_[position_] != expected) return false;
    ++position_;
    return true;
  }

  Values disjunction() {
    auto values = concatenation();
    while (take(U'|')) values.merge(concatenation());
    return values;
  }

  Values concatenation() {
    Values values{""};
    while (!at_end() && peek() != U'|' && peek() != U')') {
      const auto next = postfix();
      Values joined;
      for (const auto& left : values) {
        for (const auto& right : next) joined.insert(left + right);
      }
      if (joined.size() > 4096) throw TooComplex{};
      values = std::move(joined);
    }
    return values;
  }

  Values postfix() {
    auto values = atom();
    if (take(U'?')) values.insert("");
    return values;
  }

  Values atom() {
    const char32_t current = text_[position_++];
    switch (current) {
      case U'(':
        return group();
      case U'[':
        return character_class();
      case U'\\':
        return {escape()};
      case U'.':
      case U'?':
      case U'$':
      case U'^':
      case U'{':
      case U'}':
      case U'*':
      case U'+':
        throw TooComplex{};
      default:
        break;
    }
    if (peek() == U'*' || peek() == U'+' || peek() == U'{') throw TooComplex{};
    return {encode(current)};
  }

  Values group() {
    if (take(U'?') && !take(U':')) throw TooComplex{};
    auto values = disjunction();
    if (!take(U')')) throw TooComplex{};
    return values;
  }

  std::string escape() {
    if (at_end()) throw TooComplex{};
    const char32_t escaped = text_[position_++];
    const bool alphanumeric =
        (escaped >= U'0' && escaped <= U'9') || (escaped >= U'a' && escaped <= U'z') || (escaped >= U'A' && escaped <= U'Z');
    if (alphanumeric) throw TooComplex{};
    return encode(escaped);
  }

  Values character_class() {
    if (peek() == U'^' || peek() == U']') throw TooComplex{};
    Values values;
    char32_t previous = 0;
    while (!take(U']')) {
      if (at_end() || peek() == U'[' || peek() == U'&') throw TooComplex{};
      if (peek() == U'\\') {
        ++position_;
        const auto escaped = escape();
        values.insert(escaped);
        previous = decode(escaped)[0];
        continue;
      }
      const char32_t current = text_[position_++];
      if (current == U'-' && previous != 0 && peek() != U']') {
        const char32_t last = peek() == U'\\' ? throw TooComplex{} : text_[position_++];
        if (last < previous || last - previous > widest_expanded_range) throw TooComplex{};
        for (char32_t character = previous; character <= last; ++character) values.insert(encode(character));
        previous = 0;
      } else {
        values.insert(encode(current));
        previous = current;
      }
    }
    return values;
  }

  std::vector<char32_t> text_;
  std::size_t position_ = 0;
};

}  // namespace

Symbol fold(Symbol symbol) {
  static std::vector<Symbol> folded;
  const auto index = static_cast<std::size_t>(symbol);
  if (index >= folded.size()) folded.resize(std::max<std::size_t>(index + 1, symbol_count()), Symbol::none);
  if (folded[index] == Symbol::none && symbol != Symbol::none) {
    const auto result = intern(lowercase(uppercase(view(symbol))));
    folded[index] = result;
  }
  return folded[index];
}

SymbolTest SymbolTests::add(std::string_view pattern, Syntax syntax, Regex::Case mode) {
  std::string key(pattern);
  key += syntax == Syntax::regex ? 'r' : 'l';
  key += mode == Regex::Case::sensitive ? 's' : 'i';
  if (const auto found = known_.find(key); found != known_.end()) return found->second;

  const auto literal = [&](std::string_view text) {
    const Symbol symbol = intern(text);
    return mode == Regex::Case::sensitive ? SymbolTest{SymbolTest::Kind::exact, static_cast<std::uint32_t>(symbol)}
                                          : SymbolTest{SymbolTest::Kind::folded, static_cast<std::uint32_t>(fold(symbol))};
  };
  const auto define = [&](Definition definition) {
    definitions_.push_back(std::move(definition));
    return SymbolTest{SymbolTest::Kind::memoized, static_cast<std::uint32_t>(definitions_.size() - 1)};
  };

  SymbolTest test;
  if (syntax == Syntax::literal) {
    test = literal(pattern);
  } else if (const auto values = PossibleValues(pattern).parse()) {
    if (values->size() == 1) {
      test = literal(*values->begin());
    } else {
      std::vector<Symbol> symbols;
      for (const auto& value : *values) symbols.push_back(static_cast<Symbol>(literal(value).value));
      std::ranges::sort(symbols);
      symbols.erase(std::unique(symbols.begin(), symbols.end()), symbols.end());
      test = define({mode, std::move(symbols), nullptr});
    }
  } else {
    test = define({mode, {}, std::make_unique<Regex>(pattern, mode)});
  }
  known_.emplace(std::move(key), test);
  return test;
}

void SymbolTests::finish() {
  known_ = {};
  row_words_ = 2 * (definitions_.size() / 64 + 1);
}

const SymbolRow* SymbolTests::row(Symbol symbol) const {
  const auto index = static_cast<std::size_t>(symbol);
  if (index >= rows_.size()) rows_.resize(std::max<std::size_t>(index + 1, symbol_count()));
  if (!rows_[index]) {
    auto& bits = bits_.emplace_back(row_words_);
    rows_[index] = &storage_.emplace_back(symbol, fold(symbol), bits.data());
  }
  return rows_[index];
}

void SymbolTests::trim() const {
  if (storage_.size() < row_limit) return;
  rows_.clear();
  storage_.clear();
  bits_.clear();
}

bool SymbolTests::evaluate(std::uint32_t test, const SymbolRow& row) const {
  const auto& definition = definitions_[test];
  const auto text = view(row.symbol);
  if (text.size() > longest_tested_text && utf16_length(text) > longest_tested_text) return false;
  if (definition.regex) return definition.regex->matches(text);
  return std::ranges::binary_search(definition.values, definition.mode == Regex::Case::sensitive ? row.symbol : row.folded);
}

std::vector<SymbolTest> SymbolTests::literals(SymbolTest test) const {
  if (test.kind == SymbolTest::Kind::exact || test.kind == SymbolTest::Kind::folded) return {test};
  std::vector<SymbolTest> literals;
  if (test.kind == SymbolTest::Kind::memoized) {
    const auto& definition = definitions_[test.value];
    const auto kind = definition.mode == Regex::Case::sensitive ? SymbolTest::Kind::exact : SymbolTest::Kind::folded;
    for (const Symbol value : definition.values) literals.push_back({kind, static_cast<std::uint32_t>(value)});
  }
  return literals;
}
