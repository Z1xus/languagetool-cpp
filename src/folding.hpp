#pragma once

#include <string>
#include <string_view>

std::u16string to_utf16(std::string_view text);
std::string to_utf8(std::u16string_view text);

char16_t fold(char16_t unit);
std::string without_diacritics(std::string_view text);
