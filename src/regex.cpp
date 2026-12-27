#define PCRE2_CODE_UNIT_WIDTH 8
#include "regex.hpp"

#include <pcre2.h>

#include <stdexcept>

namespace {

constexpr std::size_t first_jit_stack_bytes = 32 * 1024;
constexpr std::size_t largest_jit_stack_bytes = 1024 * 1024;

struct Translation {
  std::string pattern;
  std::uint32_t options = 0;
};

class JavaPattern {
 public:
  explicit JavaPattern(std::string_view text) : text_(text) {}

  Translation translate() {
    while (position_ < text_.size()) {
      const char current = text_[position_];
      if (current == '\\') {
        escape();
      } else if (class_depth_ > 0) {
        inside_class(current);
      } else if (text_.substr(position_).starts_with("(?")) {
        flags();
      } else {
        outside_class(current);
      }
    }
    return std::move(result_);
  }

 private:
  void copy(std::size_t count) {
    result_.pattern += text_.substr(position_, count);
    position_ += count;
  }

  void named_class(std::string_view name) {
    result_.pattern += class_depth_ > 0 ? "[:" + std::string(name) + ":]" : "[[:" + std::string(name) + ":]]";
  }

  void escape() {
    after_quantifier_ = false;
    const auto rest = text_.substr(position_);
    if (rest.starts_with("\\u")) {
      result_.pattern += "\\x{" + std::string(rest.substr(2, 4)) + "}";
      position_ += 6;
    } else if (rest.starts_with("\\p{Punct}")) {
      named_class("punct");
      position_ += 9;
    } else if (rest.starts_with("\\p{Alpha}")) {
      named_class("alpha");
      position_ += 9;
    } else {
      copy(2);
    }
  }

  void inside_class(char current) {
    if (current == '[') {
      ++class_depth_;
      result_.options |= PCRE2_ALT_EXTENDED_CLASS;
    } else if (current == ']') {
      --class_depth_;
    } else if (text_.substr(position_).starts_with("&&")) {
      result_.options |= PCRE2_ALT_EXTENDED_CLASS;
    }
    copy(1);
  }

  void flags() {
    const auto end = text_.find_first_not_of("imsuU", position_ + 2);
    if (end == std::string_view::npos || (text_[end] != ')' && text_[end] != ':')) {
      copy(2);
      return;
    }
    std::string kept;
    for (const char flag : text_.substr(position_ + 2, end - position_ - 2)) {
      if (flag == 'U')
        result_.options |= PCRE2_UCP;
      else if (flag != 'u')
        kept += flag;
    }
    if (!kept.empty() || text_[end] == ':') result_.pattern += "(?" + kept + text_[end];
    position_ = end + 1;
  }

  void outside_class(char current) {
    if (current == '{' && after_quantifier_) result_.pattern += '\\';
    after_quantifier_ = current == '*';
    if (current == '[') {
      ++class_depth_;
      copy(text_.substr(position_).starts_with("[^") ? 2 : 1);
    } else if (is_repeated_anchor(current)) {
      result_.pattern += "(?:" + std::string(1, current) + ")";
      ++position_;
    } else {
      copy(1);
    }
  }

  bool is_repeated_anchor(char current) const {
    return (current == '$' || current == '^') && position_ + 1 < text_.size() && std::string_view("?*+").contains(text_[position_ + 1]);
  }

  std::string_view text_;
  std::size_t position_ = 0;
  int class_depth_ = 0;
  bool after_quantifier_ = false;
  Translation result_;
};

pcre2_compile_context* compile_context() {
  static const std::unique_ptr<pcre2_compile_context, decltype(&pcre2_compile_context_free)> context(
      [] {
        auto* created = pcre2_compile_context_create(nullptr);
        pcre2_set_newline(created, PCRE2_NEWLINE_ANYCRLF);
        return created;
      }(),
      &pcre2_compile_context_free);
  return context.get();
}

pcre2_match_context* match_context() {
  thread_local const std::unique_ptr<pcre2_jit_stack, decltype(&pcre2_jit_stack_free)> stack(
      pcre2_jit_stack_create(first_jit_stack_bytes, largest_jit_stack_bytes, nullptr), &pcre2_jit_stack_free);
  thread_local const std::unique_ptr<pcre2_match_context, decltype(&pcre2_match_context_free)> context(
      [] {
        auto* created = pcre2_match_context_create(nullptr);
        pcre2_jit_stack_assign(created, nullptr, stack.get());
        return created;
      }(),
      &pcre2_match_context_free);
  return context.get();
}

pcre2_code* compile(const std::string& pattern, std::uint32_t options) {
  int error = 0;
  std::size_t position = 0;
  auto* code = pcre2_compile(reinterpret_cast<PCRE2_SPTR>(pattern.data()), pattern.size(), options, &error, &position, compile_context());
  if (!code) {
    PCRE2_UCHAR message[256];
    pcre2_get_error_message(error, message, sizeof message);
    throw std::runtime_error("regex '" + pattern + "' at " + std::to_string(position) + ": " + reinterpret_cast<char*>(message));
  }
  pcre2_jit_compile(code, PCRE2_JIT_COMPLETE);
  return code;
}

pcre2_match_data* match_data() {
  thread_local std::unique_ptr<pcre2_match_data, decltype(&pcre2_match_data_free)> data(pcre2_match_data_create(64, nullptr),
                                                                                        &pcre2_match_data_free);
  return data.get();
}

int run(const pcre2_code* code, std::string_view text, std::size_t from) {
  return pcre2_match(code, reinterpret_cast<PCRE2_SPTR>(text.data()), text.size(), from, PCRE2_NO_UTF_CHECK, match_data(), match_context());
}

void append_replacement(std::string& out, std::string_view replacement, std::string_view text, const Regex::Groups& groups) {
  for (std::size_t i = 0; i < replacement.size(); ++i) {
    if (replacement[i] == '\\' && i + 1 < replacement.size()) {
      out += replacement[++i];
    } else if (replacement[i] == '$' && i + 1 < replacement.size() && replacement[i + 1] >= '0' && replacement[i + 1] <= '9') {
      const auto group = static_cast<std::size_t>(replacement[++i] - '0');
      if (group < groups.size() && groups[group].first != Regex::unset)
        out += text.substr(groups[group].first, groups[group].second - groups[group].first);
    } else {
      out += replacement[i];
    }
  }
}

}  // namespace

void Regex::Free::operator()(pcre2_real_code_8* code) const { pcre2_code_free(code); }

Regex::Regex(std::string_view java_pattern, Case mode)
    : options_(PCRE2_UTF | PCRE2_NO_UTF_CHECK | (mode == Case::insensitive ? PCRE2_CASELESS : 0)) {
  auto translation = JavaPattern(java_pattern).translate();
  pattern_ = std::move(translation.pattern);
  options_ |= translation.options;
  full_.reset(compile(pattern_, options_ | PCRE2_ANCHORED | PCRE2_ENDANCHORED));
}

const pcre2_code* Regex::search_code() const {
  if (!search_) search_.reset(compile(pattern_, options_));
  return search_.get();
}

bool Regex::matches(std::string_view text) const { return run(full_.get(), text, 0) >= 0; }

bool Regex::find(std::string_view text, std::size_t from) const { return run(search_code(), text, from) >= 0; }

bool Regex::find(std::string_view text, std::size_t from, Groups& groups) const {
  const int count = run(search_code(), text, from);
  if (count < 0) return false;
  const auto* offsets = pcre2_get_ovector_pointer(match_data());
  groups.assign(offsets ? static_cast<std::size_t>(count) : 0, {});
  for (std::size_t i = 0; i < groups.size(); ++i) groups[i] = {offsets[2 * i], offsets[2 * i + 1]};
  return true;
}

std::string Regex::replace_first(std::string_view text, std::string_view java_replacement) const {
  Groups groups;
  if (!find(text, 0, groups)) return std::string(text);
  std::string out(text.substr(0, groups[0].first));
  append_replacement(out, java_replacement, text, groups);
  out += text.substr(groups[0].second);
  return out;
}

std::string Regex::replace_all(std::string_view text, std::string_view java_replacement) const {
  std::string out;
  Groups groups;
  std::size_t position = 0;
  while (position <= text.size() && find(text, position, groups)) {
    out += text.substr(position, groups[0].first - position);
    append_replacement(out, java_replacement, text, groups);
    position = groups[0].second;
    if (groups[0].first == groups[0].second) {
      if (position == text.size()) return out;
      const auto next = position + 1;
      auto stop = next;
      while (stop < text.size() && (static_cast<unsigned char>(text[stop]) & 0xC0) == 0x80) ++stop;
      out += text.substr(position, stop - position);
      position = stop;
    }
  }
  if (position < text.size()) out += text.substr(position);
  return out;
}
