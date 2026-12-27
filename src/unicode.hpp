#pragma once

#include <cstddef>
#include <string>
#include <string_view>

void append_utf8(std::string& out, char32_t code_point);
std::string uppercase(std::string_view text);
std::string lowercase(std::string_view text);
std::string uppercase_first(std::string_view text);
std::size_t utf16_length(std::string_view text);
