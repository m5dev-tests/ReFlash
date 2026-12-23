#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "avm/avm2/interp.h"
#include "avm/native/display_natives.h"
#include "render/displaylist.h"

namespace reflash::avm2 {

/// Formatting values carried by a `flash.text.TextFormat` instance.
///
/// Fields stay empty until set, matching AS3 where an unset field is `null` and
/// `setTextFormat` leaves the corresponding property of the field untouched.
struct TextFormatData {
  std::optional<std::string> font;
  std::optional<double> size;
  std::optional<std::uint32_t> color;
  std::optional<bool> bold;
  std::optional<bool> italic;
  std::optional<std::string> align;
};

/// Bridges `flash.text.{TextField, TextFormat}` to the renderer.
///
/// `TextField` extends the display object base, so instances can be added with
/// `root.addChild(...)`. Each instance owns an `EditTextObject` staged in an
/// internal container until a real parent adopts it (the same ownership trick
/// the bitmap bridge uses). Natives are plain function pointers, so exactly one
/// bridge is active at a time.
class TextBridge {
 public:
  TextBridge(Vm& vm, DisplayBridge& display, Stage& stage);
  ~TextBridge();

  TextBridge(const TextBridge&) = delete;
  TextBridge& operator=(const TextBridge&) = delete;

  /// Defines both classes and installs their natives.
  void install();

  /// Creates the display object behind a `new TextField()` instance.
  EditTextObject* createTextField(Atom instance);

  /// Registers the format values behind a `new TextFormat()` instance.
  TextFormatData* createFormat(Atom instance);

  /// Allocates a fresh `TextFormat` script object carrying `data`.
  Atom makeFormatObject(const TextFormatData& data);

  /// Text field behind an AS3 value, or nullptr when it is not one.
  EditTextObject* fieldOf(Atom value) const;
  /// Format values behind an AS3 value, or nullptr when it is not a TextFormat.
  const TextFormatData* formatOf(Atom value) const;

  std::size_t textFieldCount() const noexcept { return fields_.size(); }
  std::size_t formatCount() const noexcept { return formats_.size(); }

  Stage& stage() const noexcept { return stage_; }

 private:
  friend struct TextNatives;

  Vm& vm_;
  DisplayBridge& display_;
  Stage& stage_;
  ClassObject* text_field_class_{nullptr};
  ClassObject* text_format_class_{nullptr};
  std::unordered_map<const ScriptObject*, EditTextObject*> fields_;
  std::unordered_map<const ScriptObject*, TextFormatData> formats_;
  /// Owns fields until `addChild` adopts them.
  DisplayObjectContainer staging_;
  /// Keeps script instances reachable so the GC cannot free an object the
  /// side tables still key on.
  std::vector<Atom> field_atoms_;
  std::vector<Atom> format_atoms_;
};

}  // namespace reflash::avm2
