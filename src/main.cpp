#include <cstdlib>
#include <exception>
#include <filesystem>
#include <print>
#include <stdexcept>
#include <string_view>

#include "service.hpp"

namespace {

std::filesystem::path data_directory() {
  if (const char* const data = std::getenv("LANGUAGETOOL_DATA")) return data;
  if (const char* const data_home = std::getenv("XDG_DATA_HOME"); data_home && *data_home) {
    return std::filesystem::path(data_home) / "languagetool";
  }
  const char* const home = std::getenv("HOME");
  if (!home) throw std::runtime_error("HOME isn't set");
  return std::filesystem::path(home) / ".local/share/languagetool";
}

}  // namespace

int main(int argument_count, char** arguments) {
  try {
    const std::string_view command = argument_count == 2 ? arguments[1] : "";
    if (command == "fix") {
      fix_selection();
      return EXIT_SUCCESS;
    }
    if (command == "correct") return correct_input();
    if (command == "check") return check_input();
    if (command == "daemon") run_daemon(data_directory());
    std::println(stderr, "Usage: languagetool daemon|fix|correct|check");
    return 2;
  } catch (const std::exception& error) {
    std::println(stderr, "{}", error.what());
    return EXIT_FAILURE;
  }
}
