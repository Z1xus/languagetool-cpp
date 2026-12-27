#pragma once

#include <algorithm>
#include <map>
#include <span>

#include "rules_text.hpp"

namespace rules {

template <typename Value>
class PhraseIndex {
 public:
  using Phrase = std::pair<std::string, Value>;

  class Walk {
   public:
    explicit Walk(std::span<const Phrase> phrases) : candidates_(phrases) {}

    bool finished() const { return candidates_.empty(); }

    const Phrase* phrase() const { return !finished() && candidates_.front().first.size() == length_ ? &candidates_.front() : nullptr; }

    void advance(std::string_view next) {
      const auto continuation = [&](const Phrase& phrase) { return std::string_view(phrase.first).substr(length_, next.size()); };
      candidates_ = std::span<const Phrase>(std::ranges::equal_range(candidates_, next, {}, continuation));
      length_ += next.size();
    }

   private:
    std::span<const Phrase> candidates_;
    std::size_t length_ = 0;
  };

  explicit PhraseIndex(const std::map<std::string, Value>& phrases) : phrases_(phrases.begin(), phrases.end()) {}

  Walk start(std::string_view first) const {
    Walk walk(phrases_);
    walk.advance(first);
    return walk;
  }

  Walk start(Symbol first) const {
    return walks_.get(first, [&](std::string_view text) { return start(text); });
  }

  std::span<const Phrase> phrases() const { return phrases_; }

 private:
  std::vector<Phrase> phrases_;
  mutable SymbolMemo<Walk> walks_;
};

}  // namespace rules
