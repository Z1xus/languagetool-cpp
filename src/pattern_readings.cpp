#include "pattern_readings.hpp"

#include <algorithm>

#include "pattern_view.hpp"

namespace {

bool has_tag(const std::vector<Reading>& readings, Symbol tag) { return std::ranges::contains(readings, tag, &Reading::tag); }

void restore_end(Token& token, Symbol tag) {
  if (!has_tag(token.readings, tag)) add_reading(token, {token.readings[0].lemma, tag});
}

Symbol lemma_for(const Token& token, Symbol tag) {
  Symbol lemma = Symbol::none;
  for (const auto& reading : token.readings) {
    if (reading.tag == tag && reading.lemma != Symbol::none) lemma = reading.lemma;
  }
  return view(lemma).empty() ? token.readings[0].lemma : lemma;
}

}  // namespace

bool has_tag_like(const Token& token, const Regex& tag) {
  return std::ranges::any_of(token.readings,
                             [&](const Reading& reading) { return reading.tag != Symbol::none && tag.matches(view(reading.tag)); });
}

void add_reading(Token& token, Reading reading) {
  if (token.readings.back().tag == Symbol::none) token.readings.pop_back();
  token.readings.push_back(reading);
}

void remove_reading(Token& token, Symbol text, Reading removed) {
  const bool ends_sentence = has_tag(token.readings, sentence_end_tag());
  const bool ends_paragraph = has_tag(token.readings, paragraph_end_tag());
  const bool any_lemma = view(removed.lemma).empty();
  const bool any_tag = view(removed.tag).empty();
  const bool any_text = view(text).empty();
  if ((any_lemma && any_tag && any_text) || (!any_text && text != token.text)) return;
  std::erase_if(token.readings, [&](const Reading& reading) {
    return (any_lemma || reading.lemma == removed.lemma) && (any_tag || reading.tag == removed.tag);
  });
  if (token.readings.empty()) token.readings.push_back({});
  if (ends_sentence) restore_end(token, sentence_end_tag());
  if (ends_paragraph) restore_end(token, paragraph_end_tag());
}

void remove_tags(Token& token, const Regex& tag) {
  const auto readings = token.readings;
  for (const auto& reading : readings) {
    if (reading.tag != Symbol::none && tag.matches(view(reading.tag))) remove_reading(token, token.text, reading);
  }
}

void replace_readings(Token& token, std::vector<Reading> readings) {
  const bool ends_sentence = has_tag(token.readings, sentence_end_tag());
  const bool ends_paragraph = has_tag(token.readings, paragraph_end_tag());
  token.readings = std::move(readings);
  if (ends_sentence) restore_end(token, sentence_end_tag());
  if (ends_paragraph) restore_end(token, paragraph_end_tag());
}

void keep_tags(Token& token, const TagChoice& choice) {
  if (!choice.regex) return;
  std::vector<Reading> kept;
  std::ranges::copy_if(token.readings, std::back_inserter(kept),
                       [&](const Reading& reading) { return reading.tag != Symbol::none && choice.regex->matches(view(reading.tag)); });
  if (kept.empty()) {
    for (const auto& reading : token.readings) {
      if (reading.tag == Symbol::none) continue;
      const bool own_lemma = reading.tag == choice.tag && !view(reading.lemma).empty();
      kept.push_back({own_lemma ? reading.lemma : token.readings[0].lemma, choice.tag});
    }
  }
  for (const Symbol tag : {sentence_end_tag(), paragraph_end_tag()}) {
    if (has_tag(token.readings, tag)) kept.push_back({token.readings[0].lemma, tag});
  }
  if (!kept.empty()) replace_readings(token, std::move(kept));
}

void set_tag(Token& token, Symbol tag) { replace_readings(token, {{lemma_for(token, tag), tag}}); }

Reading completed_reading(const Token& token, Symbol text, Reading reading) {
  if (reading.lemma == Symbol::none) reading.lemma = text == Symbol::none ? token.text : text;
  return reading;
}
