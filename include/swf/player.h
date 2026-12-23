#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace swf {

inline constexpr std::string_view kVersion = "0.1.0";

enum class State : std::uint8_t {
  Idle,
  Loaded,
  Running,
};

/// Top-level player object. Owns the loaded movie and drives playback.
class Player {
 public:
  Player() = default;

  /// Returns false when the path is empty.
  bool load(std::string_view path);

  State state() const noexcept { return state_; }
  std::string_view movie_path() const noexcept { return movie_path_; }

 private:
  State state_{State::Idle};
  std::string movie_path_{};
};

}  // namespace swf
