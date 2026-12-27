#pragma once

#include "analysis.hpp"

namespace rules {

void check_word_repeat(const Sentence& sentence, std::vector<Match>& matches);
void check_repeated_beginnings(const Document& document, std::vector<Match>& matches);

}  // namespace rules
