#pragma once

#include "analysis.hpp"

namespace rules {

void check_unpaired_brackets(const Document& document, std::vector<Match>& matches);
void check_unpaired_quotes(const Document& document, std::vector<Match>& matches);

}  // namespace rules
