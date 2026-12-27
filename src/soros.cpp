#include "soros.hpp"

#include <algorithm>
#include <array>
#include <span>

#include "rules_text.hpp"

namespace {

using Characters = std::span<const std::string_view>;

constexpr std::array<std::string_view, 4> source_characters{"\\", "\"", ";", "#"};
constexpr std::array<std::string_view, 6> call_characters{"$", "(", ")", "|", "[", "]"};
constexpr std::array<std::string_view, 4> placeholders{"\uE000", "\uE001", "\uE002", "\uE003"};
constexpr std::array<std::string_view, 6> escaped_placeholders{"\uE004", "\uE005", "\uE006", "\uE007", "\uE008", "\uE009"};
constexpr std::string_view call_edge = placeholders[3];
constexpr std::string_view call_pattern =
    "(?:\uE003?(?:\uE000\uE001)+)?(\uE003?\uE000\uE001([^\uE001\uE002]*)\uE002\uE003?)(?:\uE002+\uE003?)?";

constexpr std::string_view common_rules =
    "\"([a-z][-a-z]* )?0+(0|[1-9]\\d*)\" $(\\1\\2);"
    "\"\uE00A(.*)\uE00A(.+)\uE00A(.*)\" \\1\\2\\3;"
    "\"\uE00A.*\uE00A\uE00A.*\"";

std::string translate(std::string text, Characters from, Characters to, std::string_view prefix = {}) {
  for (std::size_t i = 0; i < from.size(); ++i) text = rules::replace_all(text, std::string(prefix).append(from[i]), to[i]);
  return text;
}

std::string without_quotes(std::string_view text) {
  if (text.starts_with('"')) text.remove_prefix(1);
  if (text.ends_with('"')) text.remove_suffix(1);
  return std::string(text);
}

std::string group(std::string_view text, const Regex::Groups& groups, std::size_t index) {
  if (index >= groups.size() || groups[index].first == Regex::unset) return {};
  return std::string(text.substr(groups[index].first, groups[index].second - groups[index].first));
}

std::string rule_source(std::string source, std::string_view language) {
  source = translate(std::move(source), source_characters, placeholders, "\\");
  source = Regex("(^|[\n;])([^\n;#]*#[^\n]*\\[:[^\n:\\]]*:][^\n]*)").replace_all(source, "$1#$2");
  source = Regex("(^|[\n;])#([^\n;#]*#[^\n]*\\[:" + std::string(language) + ":][^\n]*)").replace_all(source, "$1$2");
  source = Regex("(#[^\n]*)?(\n|$)").replace_all(source, ";");
  if (!source.contains("__numbertext__")) source.insert(0, "__numbertext__;");
  return rules::replace_all(source, "__numbertext__", common_rules);
}

std::string compile_replacement(std::string_view text) {
  static const Regex leading_separator("^\\[[$](\\d\\d?|\\([^\\)]+\\))");
  static const Regex separator("\\[([^$\\[\\\\]*)[$](\\d\\d?|\\([^\\)]+\\))");
  static const Regex trailing_separator("\uE00A\\]$");
  static const Regex adjacent_calls("(\\$\\d|\\))\\|\\$");
  static const Regex group_call("\uE000(\\d)");
  static const Regex group_reference("\\\\(\\d)");

  std::string out = translate(without_quotes(text), call_characters, escaped_placeholders, "\\");
  out = leading_separator.replace_all(out, "\\$(\uE00A\uE00A|\\$$1\uE00A");
  out = separator.replace_all(out, "\\$(\uE00A$1\uE00A\\$$2\uE00A");
  out = rules::replace_all(trailing_separator.replace_all(out, "|\uE00A)"), "]", ")");
  out = adjacent_calls.replace_all(out, "$1||\\$");
  out = translate(std::move(out), placeholders, source_characters);
  out = translate(std::move(out), Characters(call_characters).first(placeholders.size()), placeholders);
  out = translate(std::move(out), escaped_placeholders, call_characters);
  out = group_call.replace_all(out, "\uE000\uE001\\$$1\uE002");
  out = group_reference.replace_all(out, "\\$$1");
  return rules::replace_all(out, "\\n", "\n");
}

}  // namespace

Soros::Soros(std::string source, std::string_view language) : call_(call_pattern) {
  const Regex rule("^\\s*(\"[^\"]*\"|[^\\s]*)\\s*(.*[^\\s])?\\s*$");
  const Regex section("^== *(.*[^ ]?) ==$");
  source = rule_source(std::move(source), language);

  std::string prefix;
  Regex::Groups groups;
  for (std::size_t start = 0; start < source.size();) {
    const std::size_t end = std::min(source.find(';', start), source.size());
    const std::string line = source.substr(start, end - start);
    start = end + 1;
    if (section.find(line, 0, groups)) {
      prefix = group(line, groups, 1);
      continue;
    }
    if (line.empty() || !rule.find(line, 0, groups)) continue;
    const std::string replacement = compile_replacement(group(line, groups, 2));
    std::string pattern =
        translate(without_quotes(group(line, groups, 1)), Characters(placeholders).subspan(1), Characters(source_characters).subspan(1));
    pattern = rules::replace_all(std::move(pattern), placeholders[0], "\\\\");
    const bool only_at_start = pattern.starts_with('^');
    if (only_at_start) pattern.erase(0, 1);
    if (!prefix.empty()) pattern.insert(0, prefix + (pattern.empty() ? "" : " "));
    const bool only_at_end = pattern.ends_with('$');
    if (only_at_end) pattern.pop_back();
    rules_.push_back({Regex("^" + pattern + "$"), replacement, only_at_start, only_at_end});
  }
}

std::string Soros::spell(std::string_view input, bool at_start, bool at_end) const {
  for (const Rule& rule : rules_) {
    if ((!at_start && rule.only_at_start) || (!at_end && rule.only_at_end) || !rule.pattern.matches(input)) continue;
    std::string text = rule.pattern.replace_first(input, rule.replacement);
    Regex::Groups groups;
    while (call_.find(text, 0, groups)) {
      const std::string whole = group(text, groups, 0);
      const std::string call = group(text, groups, 1);
      const bool starts = call.starts_with(call_edge) || whole.starts_with(call_edge) || (groups[0].first == 0 && at_start);
      const bool ends = call.ends_with(call_edge) || whole.ends_with(call_edge) || (groups[0].second == text.size() && at_end);
      text.replace(groups[1].first, call.size(), spell(group(text, groups, 2), starts, ends));
    }
    return text;
  }
  return {};
}
