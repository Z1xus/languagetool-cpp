#include "pattern_view.hpp"

#include <algorithm>

Symbol sentence_end_tag() {
  static const Symbol tag = intern("SENT_END");
  return tag;
}

Symbol paragraph_end_tag() {
  static const Symbol tag = intern("PARA_END");
  return tag;
}

bool is_real_tag(Symbol tag) { return tag != Symbol::none && tag != sentence_end_tag() && tag != paragraph_end_tag(); }

void SentenceView::assign(const Sentence& sentence) {
  tokens_.clear();
  for (const auto position : sentence.words) tokens_.push_back(&sentence.tokens[position]);
  refresh_all();
}

void SentenceView::assign_raw(const Sentence& sentence) {
  tokens_.clear();
  for (const auto& token : sentence.raw_tokens) {
    if (!token.whitespace || token.sentence_start || token.sentence_end || token.paragraph_end) tokens_.push_back(&token);
  }
  refresh_all();
}

void SentenceView::refresh_all() {
  unknown_tag_ = tests_->tags.row(unknown_name_);
  if (words_.size() < tokens_.size()) words_.resize(tokens_.size());
  for (std::size_t position = 0; position < tokens_.size(); ++position) refresh(position);
}

void SentenceView::refresh(std::size_t position) {
  const Token& token = *tokens_[position];
  auto& word = words_[position];
  word.token = &token;
  word.text = tests_->words.row(token.text);
  word.readings.clear();
  for (const auto& reading : token.readings) {
    word.readings.push_back({reading.lemma == Symbol::none ? word.text : tests_->words.row(reading.lemma),
                             reading.tag == Symbol::none ? nullptr : tests_->tags.row(reading.tag)});
  }
  if (word.readings.empty()) word.readings.push_back({word.text, nullptr});
  word.chunks.clear();
  for (const Symbol chunk : token.chunks) word.chunks.push_back(tests_->chunks.row(chunk));
  word.tagged = token.linebreak || std::ranges::any_of(token.readings, is_real_tag, &Reading::tag);
}
