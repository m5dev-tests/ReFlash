#pragma once

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "avm/avm2/interp.h"
#include "render/displaylist.h"

namespace reflash::avm2 {

/// Bridges the render display list to ActionScript 3.
///
/// Responsibilities:
///  * defines `flash.display.{DisplayObject, DisplayObjectContainer, Sprite,
///    MovieClip}` (registered under their simple names, since the VM currently
///    resolves multinames by name only);
///  * wraps `DisplayObject`s in script instances so AS3 can read `x`, `alpha`,
///    call `stop()` and so on;
///  * binds SymbolClass names to abc classes, attaching an instance to every
///    timeline object of that character.
///
/// Native functions are plain function pointers, so exactly one bridge is
/// active at a time; constructing a bridge makes it current and destroying it
/// clears that state.
class DisplayBridge {
 public:
  DisplayBridge(Vm& vm, Stage& stage);
  ~DisplayBridge();

  DisplayBridge(const DisplayBridge&) = delete;
  DisplayBridge& operator=(const DisplayBridge&) = delete;

  /// Installs the display classes, the `root` global and the placement hook.
  void install();

  /// Script instance for `object`, created on demand (cached per object).
  Atom wrap(DisplayObject* object);

  /// Constructs `class_name` and makes it `object`'s script instance.
  Atom attachClass(std::string_view class_name, DisplayObject* object);

  /// Character id to fully-qualified class name, as recorded by SymbolClass.
  void setSymbolClasses(const std::unordered_map<CharacterId, std::string>& bindings);

  /// Attaches the document class (SymbolClass entry with character id 0).
  void bindDocumentClass();

  Stage& stage() noexcept { return stage_; }
  Vm& vm() noexcept { return vm_; }

  /// Display object behind an AS3 value, or nullptr when it is not one.
  static DisplayObject* unwrap(Atom value);

  /// Movie clip behind an AS3 value, or nullptr when it is not a clip.
  static MovieClipObject* unwrapClip(Atom value);

  /// Object the AS3 value was created for (reverse of wrap()).
  static DisplayObjectContainer* unwrapContainer(Atom value);

  /// `flash.display.DisplayObject`, the base class of every display object.
  ClassObject* displayObjectClass() const noexcept { return display_object_class_; }

  /// Makes `instance` the script object of `object` (used by `new Bitmap()`).
  void bindInstance(Atom instance, DisplayObject* object);

 private:
  void onPlaced(DisplayObject& object);
  Atom createWrapper(DisplayObject* object, ClassObject* klass);

  Vm& vm_;
  Stage& stage_;
  ClassObject* display_object_class_{nullptr};
  ClassObject* container_class_{nullptr};
  ClassObject* sprite_class_{nullptr};
  ClassObject* movieclip_class_{nullptr};
  std::unordered_map<DisplayObject*, Atom> wrappers_;
  std::unordered_map<const ScriptObject*, DisplayObject*> by_instance_;
  std::unordered_map<CharacterId, std::string> symbol_classes_;
  std::vector<Atom> roots_;
};

}  // namespace reflash::avm2
