#pragma once

#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include "avm/avm2/interp.h"
#include "avm/native/display_natives.h"
#include "render/displaylist.h"
#include "render/surface.h"

namespace reflash::avm2 {

/// AS3 `BitmapData`: pixels plus the flags AS3 exposes.
///
/// ActionScript works in straight (non-premultiplied) ARGB while the renderer
/// needs premultiplied pixels, so the natives convert at the boundary.
struct BitmapData {
  Surface surface;
  bool transparent{true};
  bool disposed{false};
  /// Bumped on every mutation so the texture cache re-uploads the pixels.
  std::uint32_t version{0};
};

/// Bridges `flash.display.BitmapData` and `flash.display.Bitmap`.
///
/// `Bitmap` extends the display classes, so a script-created bitmap can be
/// added to the display list and rendered like a timeline bitmap. Instances are
/// ordinary script objects whose pixels live in a side table keyed by the
/// object; `unique_ptr` keeps every surface address stable for `Bitmap`s that
/// reference it.
class BitmapBridge {
 public:
  BitmapBridge(Vm& vm, DisplayBridge& display, Stage& stage);
  ~BitmapBridge();

  BitmapBridge(const BitmapBridge&) = delete;
  BitmapBridge& operator=(const BitmapBridge&) = delete;

  /// Defines both classes and installs their natives.
  void install();

  std::size_t bitmapDataCount() const noexcept { return states_.size(); }
  std::size_t bitmapCount() const noexcept { return created_bitmaps_; }

  /// BitmapData behind an AS3 value, or nullptr when it is not one.
  BitmapData* stateOf(Atom value) const;
  const Surface* surfaceOf(Atom value) const;

  Stage& stage() const noexcept { return stage_; }

  /// Creates the pixels behind a `new BitmapData(...)` instance.
  BitmapData* allocate(const ScriptObject* instance, int width, int height, bool transparent,
                       std::uint32_t fill);

  /// Creates the display object behind `new Bitmap(data)` and binds `instance`.
  void attachBitmap(Atom instance, Atom data);
  void setBitmapData(BitmapObject* object, Atom data);
  Atom bitmapDataAtom(Atom instance) const;

 private:
  Vm& vm_;
  DisplayBridge& display_;
  Stage& stage_;
  ClassObject* bitmap_data_class_{nullptr};
  ClassObject* bitmap_class_{nullptr};
  std::unordered_map<const ScriptObject*, std::unique_ptr<BitmapData>> states_;
  /// Owns script-created bitmaps until `addChild` adopts them, so a removed
  /// bitmap is destroyed by its container like any other display object.
  DisplayObjectContainer staging_;
  std::unordered_map<const ScriptObject*, Atom> bitmap_data_atoms_;
  /// Cache keys start past the character ids the timeline uses.
  std::uint16_t next_cache_key_{0x8000};
  std::size_t created_bitmaps_{0};
};

}  // namespace reflash::avm2
