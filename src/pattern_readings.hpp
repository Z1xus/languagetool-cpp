#pragma once

#include <utility>
#include <vector>

#include "pattern_model.hpp"

bool has_tag_like(const Token& token, const Regex& tag);
void add_reading(Token& token, Reading reading);
void remove_reading(Token& token, Symbol text, Reading removed);
void remove_tags(Token& token, const Regex& tag);
void replace_readings(Token& token, std::vector<Reading> readings);
void keep_tags(Token& token, const TagChoice& choice);
void set_tag(Token& token, Symbol tag);
Reading completed_reading(const Token& token, Symbol text, Reading reading);
