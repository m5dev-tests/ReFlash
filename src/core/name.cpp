#include "core/name.h"

namespace reflash {

StringTable::StringTable() : by_id_{std::string{}} {}

StringId StringTable::intern(std::string_view text) {
  const auto existing = by_text_.find(std::string{text});
  if (existing != by_text_.end()) {
    return existing->second;
  }
  const auto id = static_cast<StringId>(by_id_.size());
  by_id_.emplace_back(text);
  by_text_.emplace(by_id_.back(), id);
  return id;
}

StringId StringTable::find(std::string_view text) const {
  const auto found = by_text_.find(std::string{text});
  return found == by_text_.end() ? kInvalidStringId : found->second;
}

std::string_view StringTable::view(StringId id) const {
  if (id == kInvalidStringId || id >= by_id_.size()) {
    return {};
  }
  return by_id_[id];
}

StringTable& globalStrings() {
  static StringTable table;
  return table;
}

}  // namespace reflash
