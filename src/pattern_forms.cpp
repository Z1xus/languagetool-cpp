#include "pattern_forms.hpp"

#include <algorithm>
#include <set>

#include "pattern_view.hpp"
#include "rules_text.hpp"
#include "unicode.hpp"

namespace {

std::string target_tag(const TokenReference& reference, const Token& original) {
  std::vector<std::string> tags;
  for (const auto& reading : original.readings) {
    if (reading.tag != Symbol::none && reference.tag_regex->matches(view(reading.tag))) tags.emplace_back(view(reading.tag));
  }
  if (!reference.tag_replacement) return tags.empty() ? *reference.tag : tags.back();
  if (reference.static_lemma != Symbol::none) {
    return tags.empty() ? *reference.tag : reference.tag_regex->replace_all(tags.back(), *reference.tag_replacement);
  }
  if (tags.empty()) tags.push_back(*reference.tag);
  std::string joined;
  for (const auto& tag : tags) {
    if (!joined.empty()) joined += '|';
    joined += reference.tag_regex->replace_all(tag, *reference.tag_replacement);
  }
  return joined;
}

bool has_single_form(const Token& token) {
  bool single = false;
  for (const auto& reading : token.readings) {
    if (reading.lemma == Symbol::none) single = !is_real_tag(reading.tag) || view(reading.tag) == "SENT_START";
  }
  return single;
}

std::string skipped_text(TokenReference::Skipped range, std::span<const Token* const> words, int position, int skipped) {
  std::string text;
  if (range == TokenReference::Skipped::none) return text;
  const int end = std::min(position + skipped, static_cast<int>(words.size()));
  for (int next = position + 1; next < end; ++next) {
    const bool leading = next == position + 1 && range == TokenReference::Skipped::following;
    if (words[next]->whitespace_before != Symbol::none && !leading) text += ' ';
    text += view(words[next]->text);
  }
  return text;
}

}  // namespace

std::string convert_case(TokenReference::CaseConversion conversion, std::string text, std::string_view sample) {
  using enum TokenReference::CaseConversion;
  if (text.empty()) return text;
  switch (conversion) {
    case none:
      return text;
    case preserve:
      if (!rules::starts_with_uppercase(sample)) return text;
      return rules::is_all_uppercase(sample) ? uppercase(text) : uppercase_first(text);
    case startlower:
      return rules::uncapitalize(text);
    case startupper:
      return uppercase_first(text);
    case allupper:
      return uppercase(text);
    case alllower:
      return lowercase(text);
    case firstupper:
      return uppercase_first(lowercase(text));
  }
  return text;
}

std::vector<std::string> TokenForms::inflect(const TokenReference& reference, const Token& original, const Token& token) const {
  std::set<std::string> forms;
  const auto add_forms = [&](std::string_view tag, Synthesizer::TagMatch mode) {
    for (const auto& reading : token.readings) forms.insert_range(synthesizer_.synthesize(token.text, reading, tag, mode));
  };
  if (!reference.tag_regex) {
    add_forms(*reference.tag, Synthesizer::TagMatch::exact);
    return {forms.begin(), forms.end()};
  }
  if (has_single_form(token)) {
    forms.emplace(view(token.text));
  } else {
    add_forms(target_tag(reference, original), Synthesizer::TagMatch::regex);
  }
  if (forms.empty()) return {"(" + std::string(view(token.text)) + ")"};
  return {forms.begin(), forms.end()};
}

std::vector<std::string> TokenForms::unchecked_forms(const TokenReference& reference, std::span<const Token* const> words, int position,
                                                     int skipped) const {
  const Token& original = *words[std::clamp(position, 0, static_cast<int>(words.size()) - 1)];
  const bool is_static = reference.static_lemma != Symbol::none;
  std::vector<std::string> forms{""};
  std::string_view sample = view(original.text);
  if (reference.skipped == TokenReference::Skipped::following) {
    if (!is_static) sample = {};
  } else if (is_static) {
    Token token;
    token.text = reference.static_lemma;
    token.readings = {{reference.static_lemma, reference.tag ? intern(*reference.tag) : Symbol::none}};
    forms = reference.tag ? inflect(reference, original, token) : std::vector<std::string>{std::string(view(token.text))};
  } else if (reference.tag) {
    forms = inflect(reference, original, original);
  } else {
    forms = {std::string(sample)};
    if (reference.text_regex) forms[0] = reference.text_regex->replace_all(sample, reference.text_replacement.value_or(""));
  }
  const auto suffix = skipped_text(reference.skipped, words, position, skipped);
  for (auto& form : forms) form = convert_case(reference.conversion, std::move(form), sample) + suffix;
  return forms;
}

std::vector<std::string> TokenForms::forms(const TokenReference& reference, std::span<const Token* const> words, int position,
                                           int skipped) const {
  auto forms = unchecked_forms(reference, words, position, skipped);
  if (!reference.suppress_misspelled) return forms;
  for (auto& form : forms) {
    const auto readings = tagger_.tag(intern(form));
    if (readings.empty() || (readings[0].lemma == Symbol::none && !is_real_tag(readings[0].tag))) form = misspelled_mark;
  }
  return forms;
}
