#include "selection.hpp"

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <wayland-client.h>

#include <array>
#include <cerrno>
#include <stdexcept>
#include <string_view>
#include <system_error>

#include "ext-data-control-v1.h"

using namespace std::chrono_literals;

namespace {

constexpr auto selection_lifetime = 5min;
constexpr auto cleared_lifetime = 10s;
constexpr auto transfer_timeout = 2s;
constexpr std::array<std::string_view, 3> text_types{"text/plain;charset=utf-8", "UTF8_STRING", "text/plain"};

struct Offer {
  ext_data_control_offer_v1* handle;
  std::size_t best_type = text_types.size();
};

struct HeldText {
  std::string text;
  Selection::Clock::time_point selected;
  std::optional<Selection::Clock::time_point> cleared;
};

struct Transfer {
  Descriptor pipe;
  HeldText held;
};

struct DisplayCloser {
  void operator()(wl_display* display) const { wl_display_disconnect(display); }
};

}  // namespace

Descriptor::~Descriptor() {
  if (number_ >= 0) close(number_);
}

struct Selection::State {
  std::unique_ptr<wl_display, DisplayCloser> display{wl_display_connect(nullptr)};
  wl_seat* seat = nullptr;
  ext_data_control_manager_v1* manager = nullptr;
  std::optional<Offer> offer;
  std::optional<Transfer> transfer;
  std::optional<HeldText> held;
  bool finished = false;

  void bind(wl_registry* registry, std::uint32_t name, std::string_view interface) {
    if (interface == wl_seat_interface.name && !seat) {
      seat = static_cast<wl_seat*>(wl_registry_bind(registry, name, &wl_seat_interface, 1));
    } else if (interface == ext_data_control_manager_v1_interface.name) {
      manager = static_cast<ext_data_control_manager_v1*>(wl_registry_bind(registry, name, &ext_data_control_manager_v1_interface, 1));
    }
  }

  void announce(ext_data_control_offer_v1* handle) {
    static constexpr ext_data_control_offer_v1_listener listener{
        .offer = [](void* data, ext_data_control_offer_v1*, const char* type) { static_cast<State*>(data)->add_type(type); }};
    discard_offer();
    offer = Offer{handle};
    ext_data_control_offer_v1_add_listener(handle, &listener, this);
  }

  void add_type(std::string_view type) {
    for (std::size_t i = 0; offer && i < offer->best_type; ++i) {
      if (type == text_types[i]) offer->best_type = i;
    }
  }

  void discard_offer() {
    if (offer) ext_data_control_offer_v1_destroy(offer->handle);
    offer.reset();
  }

  void select(ext_data_control_offer_v1* handle) {
    if (handle && offer && offer->best_type < text_types.size()) {
      start_transfer();
    } else {
      mark_cleared();
    }
    discard_offer();
  }

  void mark_cleared() {
    auto* const newest = transfer ? &transfer->held : held ? &*held : nullptr;
    if (newest && !newest->cleared) newest->cleared = Clock::now();
  }

  void start_transfer() {
    std::array<int, 2> ends;
    if (pipe2(ends.data(), O_CLOEXEC) < 0) throw std::system_error(errno, std::generic_category(), "pipe");
    Descriptor read_end(ends[0]);
    const Descriptor write_end(ends[1]);
    fcntl(read_end.number(), F_SETFL, O_NONBLOCK);
    ext_data_control_offer_v1_receive(offer->handle, text_types[offer->best_type].data(), write_end.number());
    transfer.reset();
    transfer.emplace(std::move(read_end), HeldText{{}, Clock::now(), {}});
  }

  void abandon_transfer() {
    transfer.reset();
    held.reset();
  }

  void read_transfer() {
    std::array<char, 65536> chunk;
    const auto size = read(transfer->pipe.number(), chunk.data(), chunk.size());
    if (size < 0) {
      if (errno != EAGAIN && errno != EINTR) abandon_transfer();
      return;
    }
    auto& text = transfer->held.text;
    if (size > 0) {
      text.append(chunk.data(), static_cast<std::size_t>(size));
      if (text.size() > text_limit) abandon_transfer();
      return;
    }
    if (text.empty()) {
      transfer.reset();
      mark_cleared();
      return;
    }
    held = std::move(transfer->held);
    transfer.reset();
  }

  [[noreturn]] static void fail_connection() { throw std::runtime_error("The Wayland connection closed"); }
};

Selection::Selection() : state_(std::make_unique<State>()) {
  static constexpr wl_registry_listener registry_listener{
      .global = [](void* data, wl_registry* registry, std::uint32_t name, const char* interface,
                   std::uint32_t) { static_cast<State*>(data)->bind(registry, name, interface); },
      .global_remove = [](void*, wl_registry*, std::uint32_t) {}};
  static constexpr ext_data_control_device_v1_listener device_listener{
      .data_offer = [](void* data, ext_data_control_device_v1*,
                       ext_data_control_offer_v1* offer) { static_cast<State*>(data)->announce(offer); },
      .selection = [](void* data, ext_data_control_device_v1*, ext_data_control_offer_v1*) { static_cast<State*>(data)->discard_offer(); },
      .finished = [](void* data, ext_data_control_device_v1*) { static_cast<State*>(data)->finished = true; },
      .primary_selection = [](void* data, ext_data_control_device_v1*,
                              ext_data_control_offer_v1* offer) { static_cast<State*>(data)->select(offer); }};

  auto* const display = state_->display.get();
  if (!display) throw std::runtime_error("Can't connect to Wayland");
  wl_registry_add_listener(wl_display_get_registry(display), &registry_listener, state_.get());
  if (wl_display_roundtrip(display) < 0) State::fail_connection();
  if (!state_->seat || !state_->manager) throw std::runtime_error("The compositor doesn't support ext_data_control_v1");
  auto* const device = ext_data_control_manager_v1_get_data_device(state_->manager, state_->seat);
  ext_data_control_device_v1_add_listener(device, &device_listener, state_.get());
}

Selection::~Selection() = default;

void Selection::prepare_poll() {
  auto* const display = state_->display.get();
  while (wl_display_prepare_read(display) != 0) {
    if (wl_display_dispatch_pending(display) < 0) State::fail_connection();
  }
  if (wl_display_flush(display) < 0 && errno != EAGAIN) State::fail_connection();
}

int Selection::display_descriptor() const { return wl_display_get_fd(state_->display.get()); }

int Selection::transfer_descriptor() const { return state_->transfer ? state_->transfer->pipe.number() : -1; }

std::optional<Selection::Clock::time_point> Selection::transfer_deadline() const {
  if (!state_->transfer) return std::nullopt;
  return state_->transfer->held.selected + transfer_timeout;
}

void Selection::finish_poll(short display_events, short transfer_events) {
  if (transfer_events) state_->read_transfer();
  if (state_->transfer && Clock::now() >= *transfer_deadline()) state_->abandon_transfer();

  auto* const display = state_->display.get();
  if (display_events) {
    if (wl_display_read_events(display) < 0) State::fail_connection();
  } else {
    wl_display_cancel_read(display);
  }
  if (wl_display_dispatch_pending(display) < 0 || state_->finished) State::fail_connection();
}

std::string Selection::take() {
  const auto held = std::exchange(state_->held, std::nullopt);
  const auto now = Clock::now();
  if (!held || now - held->selected > selection_lifetime) return {};
  if (held->cleared && now - *held->cleared > cleared_lifetime) return {};
  return held->text;
}
