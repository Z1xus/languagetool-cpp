#pragma once

#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "regex.hpp"
#include "symbol.hpp"

struct SymbolTest {
  enum class Kind : std::uint8_t { always, exact, folded, memoized };
  Kind kind = Kind::always;
  std::uint32_t value = 0;
  bool operator==(const SymbolTest&) const = default;
};

struct SymbolRow {
  Symbol symbol = Symbol::none;
  Symbol folded = Symbol::none;
  std::uint64_t* bits = nullptr;
};

class SymbolTests {
 public:
  enum class Syntax { literal, regex };

  SymbolTest add(std::string_view pattern, Syntax syntax, Regex::Case mode);
  void finish();

  const SymbolRow* row(Symbol symbol) const;
  void trim() const;

  bool matches(SymbolTest test, const SymbolRow& row) const {
    switch (test.kind) {
      case SymbolTest::Kind::always:
        return true;
      case SymbolTest::Kind::exact:
        return static_cast<std::uint32_t>(row.symbol) == test.value;
      case SymbolTest::Kind::folded:
        return static_cast<std::uint32_t>(row.folded) == test.value;
      case SymbolTest::Kind::memoized:
        break;
    }
    std::uint64_t* word = row.bits + 2 * (test.value / 64);
    const std::uint64_t bit = std::uint64_t{1} << (test.value % 64);
    if (!(word[0] & bit)) {
      word[0] |= bit;
      if (evaluate(test.value, row)) word[1] |= bit;
    }
    return word[1] & bit;
  }

  std::vector<SymbolTest> literals(SymbolTest test) const;

 private:
  struct Definition {
    Regex::Case mode;
    std::vector<Symbol> values;
    std::unique_ptr<Regex> regex;
  };

  bool evaluate(std::uint32_t test, const SymbolRow& row) const;

  std::unordered_map<std::string, SymbolTest> known_;
  std::vector<Definition> definitions_;
  std::size_t row_words_ = 0;
  mutable std::vector<const SymbolRow*> rows_;
  mutable std::deque<SymbolRow> storage_;
  mutable std::deque<std::vector<std::uint64_t>> bits_;
};

Symbol fold(Symbol symbol);
