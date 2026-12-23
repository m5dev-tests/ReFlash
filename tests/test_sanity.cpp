#include "swf/player.h"

#include <iostream>
#include <string_view>

namespace {

int failures = 0;

void check(bool condition, std::string_view what) {
  if (!condition) {
    std::cerr << "FAIL: " << what << '\n';
    ++failures;
  }
}

}  // namespace

int main() {
  swf::Player player;
  check(player.state() == swf::State::Idle, "a fresh player is idle");
  check(!player.load(""), "loading an empty path is rejected");
  check(player.state() == swf::State::Idle, "a rejected load leaves the player idle");
  check(player.load("movie.swf"), "loading a path succeeds");
  check(player.state() == swf::State::Loaded, "a loaded player reports Loaded");
  check(player.movie_path() == "movie.swf", "the loaded path is retained");
  check(!swf::kVersion.empty(), "the player reports a version");

  if (failures != 0) {
    std::cerr << failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "all sanity checks passed\n";
  return 0;
}
