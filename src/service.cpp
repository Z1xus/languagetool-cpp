#include "service.hpp"

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <format>
#include <optional>
#include <print>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "language_tool.hpp"
#include "selection.hpp"
#include "unicode.hpp"

using namespace std::chrono_literals;

namespace {

using Clock = Selection::Clock;

constexpr std::size_t client_limit = 16;
constexpr auto client_timeout = 10s;
constexpr timeval reply_timeout{.tv_sec = 20, .tv_usec = 0};

enum class Command : char { fix = 'f', correct = 'o', check = 'k' };

[[noreturn]] void fail(const char* action) { throw std::system_error(errno, std::generic_category(), action); }

sockaddr_un socket_address() {
  const char* const directory = std::getenv("XDG_RUNTIME_DIR");
  if (!directory) throw std::runtime_error("XDG_RUNTIME_DIR isn't set");
  const auto path = std::format("{}/languagetool.sock", directory);
  sockaddr_un address{.sun_family = AF_UNIX, .sun_path = {}};
  if (path.size() >= sizeof(address.sun_path)) throw std::runtime_error("XDG_RUNTIME_DIR is too long");
  path.copy(address.sun_path, path.size());
  return address;
}

Descriptor open_socket(int flags) {
  Descriptor socket(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | flags, 0));
  if (socket.number() < 0) fail("socket");
  return socket;
}

bool connect_to(const Descriptor& socket, const sockaddr_un& address) {
  return connect(socket.number(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0;
}

Descriptor listen_for_clients() {
  const auto address = socket_address();
  if (connect_to(open_socket(SOCK_NONBLOCK), address) || errno == EAGAIN) throw std::runtime_error("The daemon is already running");
  if (errno == ECONNREFUSED) unlink(address.sun_path);

  Descriptor listener = open_socket(SOCK_NONBLOCK);
  umask(S_IXUSR | S_IRWXG | S_IRWXO);
  if (bind(listener.number(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) < 0) fail("bind");
  if (listen(listener.number(), client_limit) < 0) fail("listen");
  return listener;
}

std::string frame(std::string_view text) {
  const auto size = static_cast<std::uint32_t>(text.size());
  std::string framed(reinterpret_cast<const char*>(&size), sizeof(size));
  return framed.append(text);
}

std::string describe_matches(const LanguageTool& language_tool, std::string_view text) {
  std::string lines;
  for (const auto& match : language_tool.check(text)) {
    const auto wrong = text.substr(match.from, match.to - match.from);
    const std::string_view right = match.suggestions.empty() ? std::string_view{} : match.suggestions.front();
    lines += std::format("{}-{} {}: '{}' -> '{}'\n", match.from, match.to, match.rule, wrong, right);
  }
  return lines;
}

struct Client {
  enum class Stage { receiving, awaiting_selection, returning_original, replying };

  Descriptor socket;
  Clock::time_point deadline = Clock::now() + client_timeout;
  Stage stage = Stage::receiving;
  std::string request;
  std::string original;
  std::string reply;
  std::size_t sent = 0;

  short awaited_events() const {
    switch (stage) {
      case Stage::receiving:
        return POLLIN;
      case Stage::awaiting_selection:
        return 0;
      case Stage::returning_original:
      case Stage::replying:
        return POLLOUT;
    }
    std::unreachable();
  }

  void send_reply(Stage next, std::string_view text) {
    stage = next;
    reply = frame(text);
    sent = 0;
    deadline = Clock::now() + client_timeout;
  }
};

class Daemon {
 public:
  explicit Daemon(const std::filesystem::path& data) : listener_(listen_for_clients()), language_tool_(data) {}

  [[noreturn]] void run() {
    for (;;) step();
  }

 private:
  void step() {
    selection_.prepare_poll();
    polled_.clear();
    polled_.push_back({selection_.display_descriptor(), POLLIN, 0});
    polled_.push_back({selection_.transfer_descriptor(), POLLIN, 0});
    polled_.push_back({clients_.size() < client_limit ? listener_.number() : -1, POLLIN, 0});
    for (const auto& client : clients_) polled_.push_back({client.socket.number(), client.awaited_events(), 0});
    if (poll(polled_.data(), polled_.size(), milliseconds_to_deadline()) < 0 && errno != EINTR) fail("poll");

    selection_.finish_poll(polled_[0].revents, polled_[1].revents);
    const auto now = Clock::now();
    std::size_t index = 3;
    std::erase_if(clients_, [&](Client& client) { return !advance(client, polled_[index++].revents) || now >= client.deadline; });
    if (polled_[2].revents) accept_client();
  }

  int milliseconds_to_deadline() const {
    auto earliest = selection_.transfer_deadline();
    for (const auto& client : clients_) earliest = std::min(earliest.value_or(client.deadline), client.deadline);
    if (!earliest) return -1;
    return static_cast<int>(std::max(std::chrono::ceil<std::chrono::milliseconds>(*earliest - Clock::now()), 0ms).count());
  }

  void accept_client() {
    Descriptor socket(accept4(listener_.number(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
    if (socket.number() >= 0) clients_.emplace_back(std::move(socket));
  }

  bool advance(Client& client, short events) {
    if (events & (POLLERR | POLLHUP)) return false;
    if (client.stage == Client::Stage::receiving) return !events || receive(client);
    if (client.stage == Client::Stage::awaiting_selection) {
      return_original(client);
      return true;
    }
    return !events || send_some(client);
  }

  bool receive(Client& client) {
    std::array<char, 65536> chunk;
    const auto size = recv(client.socket.number(), chunk.data(), chunk.size(), 0);
    if (size < 0) return errno == EAGAIN || errno == EINTR;
    if (size == 0) return answer(client);
    client.request.append(chunk.data(), static_cast<std::size_t>(size));
    return client.request.size() <= text_limit + sizeof(Command);
  }

  bool answer(Client& client) {
    if (client.request.empty()) return false;
    const auto text = std::string_view(client.request).substr(sizeof(Command));
    switch (static_cast<Command>(client.request.front())) {
      case Command::fix:
        client.stage = Client::Stage::awaiting_selection;
        return_original(client);
        return true;
      case Command::correct:
        client.send_reply(Client::Stage::replying, correct(text));
        return true;
      case Command::check:
        client.send_reply(Client::Stage::replying, describe_matches(language_tool_, replace_invalid_utf8(text)));
        return true;
    }
    return false;
  }

  void return_original(Client& client) {
    if (selection_.transfer_deadline()) return;
    client.original = selection_.take();
    client.send_reply(Client::Stage::returning_original, client.original);
  }

  bool send_some(Client& client) {
    const auto rest = std::string_view(client.reply).substr(client.sent);
    const auto size = send(client.socket.number(), rest.data(), rest.size(), MSG_NOSIGNAL);
    if (size < 0) return errno == EAGAIN || errno == EINTR;
    client.sent += static_cast<std::size_t>(size);
    if (client.sent < client.reply.size()) return true;
    if (client.stage == Client::Stage::replying || client.original.empty()) return false;
    client.send_reply(Client::Stage::replying, correct(client.original));
    return true;
  }

  std::string correct(std::string_view text) const {
    try {
      return language_tool_.correct(replace_invalid_utf8(text));
    } catch (const std::exception&) {
      std::println(stderr, "Can't correct the text. Returned the original.");
      return std::string(text);
    }
  }

  Descriptor listener_;
  Selection selection_;
  LanguageTool language_tool_;
  std::vector<Client> clients_;
  std::vector<pollfd> polled_;
};

std::string read_input() {
  std::string text;
  std::array<char, 65536> chunk;
  for (;;) {
    const auto size = read(STDIN_FILENO, chunk.data(), chunk.size());
    if (size == 0) return text;
    if (size > 0) {
      text.append(chunk.data(), static_cast<std::size_t>(size));
    } else if (errno != EINTR) {
      fail("read");
    }
  }
}

void write_output(std::string_view text) {
  while (!text.empty()) {
    const auto size = write(STDOUT_FILENO, text.data(), text.size());
    if (size >= 0) {
      text.remove_prefix(static_cast<std::size_t>(size));
    } else if (errno != EINTR) {
      fail("write");
    }
  }
}

Descriptor send_request(Command command, std::string_view text) {
  Descriptor socket = open_socket(0);
  if (!connect_to(socket, socket_address())) fail("Can't reach the LanguageTool daemon");
  setsockopt(socket.number(), SOL_SOCKET, SO_RCVTIMEO, &reply_timeout, sizeof(reply_timeout));
  setsockopt(socket.number(), SOL_SOCKET, SO_SNDTIMEO, &reply_timeout, sizeof(reply_timeout));

  std::string request{static_cast<char>(command)};
  request.append(text);
  for (std::string_view rest = request; !rest.empty();) {
    const auto size = send(socket.number(), rest.data(), rest.size(), MSG_NOSIGNAL);
    if (size < 0) break;
    rest.remove_prefix(static_cast<std::size_t>(size));
  }
  shutdown(socket.number(), SHUT_WR);
  return socket;
}

bool receive_exactly(const Descriptor& socket, void* target, std::size_t size) {
  return size == 0 || recv(socket.number(), target, size, MSG_WAITALL) == static_cast<ssize_t>(size);
}

std::optional<std::string> receive_frame(const Descriptor& socket) {
  std::uint32_t size = 0;
  if (!receive_exactly(socket, &size, sizeof(size))) return std::nullopt;
  std::string text(size, '\0');
  if (!receive_exactly(socket, text.data(), size)) return std::nullopt;
  return text;
}

void notify(const char* message) {
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
  posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
  const std::array<const char*, 5> arguments{"notify-send", "--app-name=LanguageTool", "--", message, nullptr};
  if (const int error = posix_spawnp(nullptr, arguments[0], &actions, nullptr, const_cast<char* const*>(arguments.data()), environ)) {
    std::println(stderr, "Can't show a notification: {}", std::strerror(error));
  }
  posix_spawn_file_actions_destroy(&actions);
}

}  // namespace

void run_daemon(const std::filesystem::path& data) {
  prctl(PR_SET_DUMPABLE, 0);
  Daemon(data).run();
}

void fix_selection() {
  try {
    const auto socket = send_request(Command::fix, {});
    const auto original = receive_frame(socket);
    if (!original) throw std::runtime_error("The LanguageTool daemon didn't answer");
    if (original->empty()) {
      notify("No text to correct. Select text first, or undo to get it back.");
      return;
    }
    write_output(receive_frame(socket).value_or(*original));
  } catch (const std::exception& error) {
    notify("LanguageTool isn't running. Undo to get your text back.");
    std::println(stderr, "{}", error.what());
  }
}

int correct_input() {
  const auto text = read_input();
  std::optional<std::string> corrected;
  try {
    corrected = receive_frame(send_request(Command::correct, text));
  } catch (const std::exception& error) {
    std::println(stderr, "{}", error.what());
  }
  write_output(corrected.value_or(text));
  if (corrected) return EXIT_SUCCESS;
  std::println(stderr, "Can't correct the text. Returned the original.");
  return EXIT_FAILURE;
}

int check_input() {
  const auto lines = receive_frame(send_request(Command::check, read_input()));
  if (!lines) throw std::runtime_error("The LanguageTool daemon didn't answer");
  write_output(*lines);
  return EXIT_SUCCESS;
}
