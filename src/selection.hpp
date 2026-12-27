#pragma once

#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>

inline constexpr std::size_t text_limit = 4 * 1024 * 1024;

class Descriptor {
 public:
  explicit Descriptor(int number) : number_(number) {}
  Descriptor(Descriptor&& other) noexcept : number_(std::exchange(other.number_, -1)) {}
  Descriptor& operator=(Descriptor&& other) noexcept {
    std::swap(number_, other.number_);
    return *this;
  }
  ~Descriptor();
  int number() const { return number_; }

 private:
  int number_;
};

class Selection {
 public:
  using Clock = std::chrono::steady_clock;

  Selection();
  ~Selection();
  void prepare_poll();
  int display_descriptor() const;
  int transfer_descriptor() const;
  std::optional<Clock::time_point> transfer_deadline() const;
  void finish_poll(short display_events, short transfer_events);
  std::string take();

 private:
  struct State;
  std::unique_ptr<State> state_;
};
