#include "swf/player.h"

#include <string>

namespace swf {

bool Player::load(std::string_view path) {
  if (path.empty()) {
    return false;
  }
  movie_path_ = std::string{path};
  state_ = State::Loaded;
  return true;
}

}  // namespace swf
