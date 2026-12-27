#pragma once

#include <cstddef>
#include <string>
#include <string_view>

int continuation_bytes(char lead);
char32_t next_code_point(std::string_view text, std::size_t& position);
std::size_t next_character(std::string_view text, std::size_t position);
std::size_t previous_character(std::string_view text, std::size_t position);
void append_utf8(std::string& out, char32_t code_point);
std::string replace_invalid_utf8(std::string_view text);

std::string uppercase(std::string_view text);
std::string lowercase(std::string_view text);
std::string uppercase_first(std::string_view text);
std::size_t utf16_length(std::string_view text);
