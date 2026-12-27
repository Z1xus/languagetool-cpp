#pragma once

#include "analysis.hpp"

namespace rules {

void check_comma_whitespace(const Sentence& sentence, std::vector<Match>& matches);
void check_double_punctuation(const Sentence& sentence, std::vector<Match>& matches);
void check_multiple_whitespace(const Document& document, std::vector<Match>& matches);
void check_sentence_whitespace(const Document& document, std::vector<Match>& matches);

}  // namespace rules
