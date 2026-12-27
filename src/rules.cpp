#include "rules.hpp"

#include "rules_casing.hpp"
#include "rules_compounds.hpp"
#include "rules_pairs.hpp"
#include "rules_punctuation.hpp"
#include "rules_repetition.hpp"
#include "rules_replacements.hpp"
#include "rules_word_choice.hpp"

struct CodedRules::State {
  State(const std::filesystem::path& data, const Speller& speller)
      : specific_case(data),
        articles(data),
        compounds(data, speller),
        contractions(data),
        confused_words(data),
        coherency(data),
        diacritics("EN_DIACRITICS_REPLACE_ORTHOGRAPHY", 0, {data / "rules/en/diacritics.txt"}),
        wrong_phrases("EN_SIMPLE_REPLACE", 0, {data / "rules/en/replace.txt", data / "rules/en/replace_custom.txt"}),
        british_phrases("EN_US_SIMPLE_REPLACE", -5, {data / "rules/en/en-US/replace.txt"}) {}

  rules::SpecificCase specific_case;
  rules::ArticleAgreement articles;
  rules::Compounds compounds;
  rules::Contractions contractions;
  rules::ConfusedWords confused_words;
  rules::SpellingCoherency coherency;
  rules::PhraseReplacements diacritics;
  rules::PhraseReplacements wrong_phrases;
  rules::PhraseReplacements british_phrases;
};

CodedRules::CodedRules(const std::filesystem::path& data, const Speller& speller) : state_(std::make_unique<State>(data, speller)) {}

CodedRules::~CodedRules() = default;

void CodedRules::check(const Document& document, std::vector<Match>& matches) const {
  for (const Sentence& sentence : document.sentences) {
    rules::check_comma_whitespace(sentence, matches);
    rules::check_double_punctuation(sentence, matches);
    state_->specific_case.check(sentence, matches);
    rules::check_word_repeat(sentence, matches);
    state_->articles.check(sentence, matches);
    state_->compounds.check(sentence, matches);
    state_->contractions.check(sentence, matches);
    state_->confused_words.check(sentence, matches);
    state_->diacritics.check(sentence, matches);
    state_->wrong_phrases.check(sentence, matches);
    state_->british_phrases.check(sentence, matches);
  }
  rules::check_sentence_start(document, matches);
  rules::check_multiple_whitespace(document, matches);
  rules::check_sentence_whitespace(document, matches);
  rules::check_unpaired_brackets(document, matches);
  rules::check_unpaired_quotes(document, matches);
  rules::check_repeated_beginnings(document, matches);
  state_->coherency.check(document, matches);
}
