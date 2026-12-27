#pragma once

#include <cstdint>
#include <string_view>

enum class Symbol : std::uint32_t { none = 0 };

Symbol intern(std::string_view text);
std::string_view view(Symbol symbol);
std::uint32_t symbol_count();
