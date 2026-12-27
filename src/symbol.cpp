#include "symbol.hpp"

#include <deque>
#include <string>
#include <unordered_map>

namespace {

struct Table {
  std::deque<std::string> texts{std::string{}};
  std::unordered_map<std::string_view, Symbol> symbols;
};

Table& table() {
  static Table instance;
  return instance;
}

}  // namespace

Symbol intern(std::string_view text) {
  auto& [texts, symbols] = table();
  if (const auto found = symbols.find(text); found != symbols.end()) return found->second;
  const auto symbol = static_cast<Symbol>(texts.size());
  symbols.emplace(texts.emplace_back(text), symbol);
  return symbol;
}

std::string_view view(Symbol symbol) { return table().texts[static_cast<std::uint32_t>(symbol)]; }

std::uint32_t symbol_count() { return static_cast<std::uint32_t>(table().texts.size()); }
