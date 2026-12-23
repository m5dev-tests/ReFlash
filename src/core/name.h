#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "core/gc.h"

namespace reflash {

/// Interned string handle. Zero is reserved as "no string".
using StringId = std::uint32_t;
inline constexpr StringId kInvalidStringId = 0;

/// Process-wide string interning table.
///
/// Property names, native API names and string constants all collapse to a
/// StringId, so hot lookups become integer comparisons while the text stays in
/// one place.
class StringTable {
 public:
  StringTable();

  /// Returns the id for `text`, adding it if needed. Ids are stable for the
  /// lifetime of the table.
  StringId intern(std::string_view text);

  /// Returns kInvalidStringId when `text` was never interned.
  StringId find(std::string_view text) const;

  /// Text for `id`; empty for kInvalidStringId, a placeholder when out of range.
  std::string_view view(StringId id) const;

  std::size_t size() const noexcept { return by_id_.size() - 1; }

 private:
  std::unordered_map<std::string, StringId> by_text_;
  std::vector<std::string> by_id_;  // index 0 is the invalid placeholder
};

StringTable& globalStrings();

/// Heap value holding an interned string (atom kind GcKind::String).
struct StringObject final : GCObject {
  explicit StringObject(StringId id) : GCObject(GcKind::String), id(id) {}
  StringId id;
};

}  // namespace reflash
