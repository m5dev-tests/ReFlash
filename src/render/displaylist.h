#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "render/backend.h"
#include "render/filter.h"
#include "render/rasterizer.h"
#include "render/surface.h"
#include "render/text.h"
#include "swf/action_types.h"
#include "swf/bitmap_tags.h"
#include "swf/display_tags.h"
#include "swf/reader.h"
#include "swf/shape.h"
#include "swf/text_tags.h"
#include "swf/types.h"

namespace reflash {

using CharacterId = std::uint16_t;

/// Characters defined by the SWF, keyed by character id.
///
/// Shapes and sprites are stored by value so a definition stays valid for the
/// whole movie; pointers handed out by find*() live as long as the dictionary.
class CharacterDictionary {
 public:

  /// Process-unique id: two movies can define the same character ids, so
  /// texture cache keys must be namespaced per dictionary.
  std::uint32_t uniqueId() const noexcept { return unique_id_; }

  void addShape(const swf::Shape& shape);
  void addMorphShape(const swf::MorphShape& shape);
  void addSprite(swf::SpriteDefinition sprite);
  void addBitmap(swf::DecodedBitmap bitmap);
  void addFont(swf::Font font);
  void addText(swf::TextDefinition text);
  void addEditText(swf::EditTextDefinition edit);
  void addButton(swf::ButtonDefinition button);
  void addSound(swf::DefineSound sound);
  void addButtonSound(swf::ButtonSoundTag sounds);

  /// Merges a DefineFontInfo*/DefineFontName payload into an existing font.
  void mergeFontInfo(const swf::Font& info);

  const swf::Shape* findShape(CharacterId id) const;
  const swf::MorphShape* findMorphShape(CharacterId id) const;
  const swf::SpriteDefinition* findSprite(CharacterId id) const;
  const Surface* findBitmap(CharacterId id) const;
  const swf::DecodedBitmap* findBitmapInfo(CharacterId id) const;
  const swf::Font* findFont(CharacterId id) const;
  const swf::TextDefinition* findText(CharacterId id) const;
  const swf::EditTextDefinition* findEditText(CharacterId id) const;
  const swf::ButtonDefinition* findButton(CharacterId id) const;
  const swf::DefineSound* findSound(CharacterId id) const;
  const swf::ButtonSoundTag* findButtonSound(CharacterId id) const;

  std::size_t shapeCount() const noexcept { return shapes_.size(); }
  std::size_t spriteCount() const noexcept { return sprites_.size(); }
  std::size_t bitmapCount() const noexcept { return bitmaps_.size(); }
  std::size_t fontCount() const noexcept { return fonts_.size(); }
  std::size_t textCount() const noexcept { return texts_.size(); }
  std::size_t editTextCount() const noexcept { return edit_texts_.size(); }
  std::size_t buttonCount() const noexcept { return buttons_.size(); }
  std::size_t soundCount() const noexcept { return sounds_.size(); }
  std::size_t size() const noexcept {
    return shapes_.size() + sprites_.size() + bitmaps_.size() + fonts_.size() + texts_.size() +
           edit_texts_.size() + buttons_.size() + sounds_.size();
  }
  bool empty() const noexcept { return size() == 0; }

 private:
  std::uint32_t unique_id_{nextUniqueId()};
  static std::uint32_t nextUniqueId();
  std::unordered_map<CharacterId, swf::Shape> shapes_;
  std::unordered_map<CharacterId, swf::MorphShape> morph_shapes_;
  std::unordered_map<CharacterId, swf::SpriteDefinition> sprites_;
  std::unordered_map<CharacterId, swf::DecodedBitmap> bitmaps_;
  std::unordered_map<CharacterId, swf::Font> fonts_;
  std::unordered_map<CharacterId, swf::TextDefinition> texts_;
  std::unordered_map<CharacterId, swf::EditTextDefinition> edit_texts_;
  std::unordered_map<CharacterId, swf::ButtonDefinition> buttons_;
  std::unordered_map<CharacterId, swf::DefineSound> sounds_;
  std::unordered_map<CharacterId, swf::ButtonSoundTag> button_sounds_;
};

/// Converts a SWF MATRIX into stage space (translate in twips becomes pixels).
///
/// SWF maps x' = x*ScaleX + y*RotateSkew1 + TranslateX and
/// y' = x*RotateSkew0 + y*ScaleY + TranslateY, which in Mat2D terms means
/// a=ScaleX, c=RotateSkew1, b=RotateSkew0, d=ScaleY.
Mat2D matrixToMat2D(const swf::Matrix& matrix) noexcept;

/// Converts a CXFORM into the renderer's colour transform.
ColorTransform cxformToColorTransform(const swf::Cxform& cxform) noexcept;

/// SWF blend-mode codes: 0/1 normal, 2 layer, 3 multiply, ... 14 hardlight.
BlendMode blendModeFromCode(std::uint8_t code) noexcept;

/// Concatenates two colour transforms (parent applied around the child).
ColorTransform concatColorTransforms(const ColorTransform& parent,
                                     const ColorTransform& child) noexcept;

/// A node of the display tree.
///
/// Transforms and colour transforms are *local*; rendering concatenates them
/// from the root. Depth is 1-based in SWF terms; children are kept sorted by it.
class DisplayObject;

/// True while `object` is alive. Frame scripts can destroy clips while the
/// engine is still walking them, so post-script code checks before dereferencing.
bool isDisplayObjectAlive(const DisplayObject* object);

/// Aliveness of the specific instance that reported `serial`.
///
/// Addresses are recycled: a frame script can destroy the clip being walked and
/// the allocator can hand the same address to an unrelated object before the walk
/// resumes, so a plain address test would accept the impostor and dispatch the
/// rest of the walk into a different type.
bool isDisplayObjectAlive(const DisplayObject* object, std::uint64_t serial);

class DisplayObject {
 public:
  explicit DisplayObject(CharacterId character_id = 0);
  virtual ~DisplayObject();

  DisplayObject(const DisplayObject&) = delete;
  DisplayObject& operator=(const DisplayObject&) = delete;

  CharacterId characterId() const noexcept { return character_id_; }

  /// Per-instance id, unique for the lifetime of the process. See
  /// isDisplayObjectAlive(object, serial).
  std::uint64_t serial() const noexcept { return serial_; }

  std::int32_t depth() const noexcept { return depth_; }
  void setDepth(std::int32_t depth) noexcept { depth_ = depth; }

  const std::string& name() const noexcept { return name_; }
  void setName(std::string name) { name_ = std::move(name); }

  const Mat2D& transform() const noexcept { return transform_; }
  void setTransform(const Mat2D& transform) noexcept { transform_ = transform; }

  const ColorTransform& colorTransform() const noexcept { return color_; }
  void setColorTransform(const ColorTransform& color) noexcept { color_ = color; }

  BlendMode blendMode() const noexcept { return blend_; }
  void setBlendMode(BlendMode blend) noexcept { blend_ = blend; }

  bool visible() const noexcept { return visible_; }
  void setVisible(bool visible) noexcept { visible_ = visible; }

  /// Morph ratio from the placement record: 0 draws the start shape, 1 the end.
  float ratio() const noexcept { return ratio_; }
  void setRatio(float ratio) noexcept { ratio_ = ratio; }

  std::uint16_t clipDepth() const noexcept { return clip_depth_; }
  void setClipDepth(std::uint16_t clip_depth) noexcept { clip_depth_ = clip_depth; }

  /// Filters applied to this object's whole subtree (PlaceObject3 FILTERLIST).
  const std::vector<swf::Filter>& filters() const noexcept { return filters_; }
  void setFilters(std::vector<swf::Filter> filters);

  /// Bumped whenever the filter list changes, so cached filtered textures know
  /// to re-render.
  std::uint32_t filterVersion() const noexcept { return filter_version_; }

  /// Stable texture key for the filtered composite (0 until first needed).
  std::uint16_t filterCacheKey() const noexcept;

  DisplayObject* parent() const noexcept { return parent_; }

  /// Dictionary the object's characters come from. Clips loaded with
  /// loadMovie() draw from their own movie, so rendering resolves shapes and
  /// text through this instead of the stage's dictionary.
  const CharacterDictionary* dictionary() const noexcept { return dictionary_; }
  void setDictionary(const CharacterDictionary* dictionary) noexcept {
    dictionary_ = dictionary;
  }

  virtual bool isContainer() const noexcept { return false; }
  virtual bool isMovieClip() const noexcept { return false; }
  virtual bool isShape() const noexcept { return false; }
  virtual bool isBitmap() const noexcept { return false; }
  virtual bool isText() const noexcept { return false; }
  virtual bool isButton() const noexcept { return false; }
  virtual bool isEditText() const noexcept { return false; }

  /// Advances this object's own timeline by one frame (containers only).
  virtual void advanceFrame() {}

  /// Notified when a child leaves the display list, before it is destroyed, so
  /// script objects can drop the references they hold to it.
  using DetachHook = std::function<void(DisplayObject&)>;
  void setDetachHook(const DetachHook* hook) noexcept { detach_hook_ = hook; }
  const DetachHook* detachHook() const noexcept { return detach_hook_; }

  /// False while the object was placed during the current tick; such children
  /// are skipped once so they display their own frame 1 for a full frame.
  bool isFresh() const noexcept { return fresh_; }
  void markFresh() noexcept { fresh_ = true; }
  void clearFresh() noexcept { fresh_ = false; }

  /// True for clips a script created (attachMovie, createEmptyMovieClip,
  /// duplicateMovieClip, loadMovie into a level). Only those can be removed
  /// with removeMovieClip; timeline instances survive it.
  bool isScriptCreated() const noexcept { return script_created_; }
  void markScriptCreated() noexcept { script_created_ = true; }

 protected:
  friend class DisplayObjectContainer;

  CharacterId character_id_{0};
  std::uint64_t serial_{0};
  std::int32_t depth_{0};
  std::string name_;
  Mat2D transform_{};
  ColorTransform color_{};
  BlendMode blend_{BlendMode::Normal};
  bool visible_{true};
  std::uint16_t clip_depth_{0};
  float ratio_{0.0f};
  bool fresh_{false};
  bool script_created_{false};
  DisplayObject* parent_{nullptr};
  const DetachHook* detach_hook_{nullptr};
  const CharacterDictionary* dictionary_{nullptr};
  std::vector<swf::Filter> filters_;
  std::uint32_t filter_version_{0};
  mutable std::uint16_t filter_cache_key_{0};
};

/// A node that owns, orders and ticks child display objects.
class DisplayObjectContainer : public DisplayObject {
 public:
  using DisplayObject::DisplayObject;

  bool isContainer() const noexcept override { return true; }

  std::span<const std::unique_ptr<DisplayObject>> children() const noexcept {
    return children_;
  }
  std::size_t childCount() const noexcept { return children_.size(); }

  /// Inserts `child` keeping the list sorted by depth (stable for equal depths,
  /// which cannot happen through the timeline but can through addChild).
  DisplayObject* addChild(std::unique_ptr<DisplayObject> child);

  /// Removes and hands back ownership; nullptr when `child` is not ours.
  std::unique_ptr<DisplayObject> removeChild(const DisplayObject* child);

  /// Removes the child at `depth` (Flash allows exactly one per depth).
  std::unique_ptr<DisplayObject> removeChildAtDepth(std::int32_t depth);

  DisplayObject* childAtDepth(std::int32_t depth) const;
  DisplayObject* childByName(std::string_view name) const;
  DisplayObject* childAt(std::size_t index) const;

  /// Restores depth order after a script changed a child's depth (swapDepths);
  /// addChild keeps the list sorted on insertion but setDepth does not reorder.
  void sortChildren();

  void removeAllChildren();
  void reserveChildren(std::size_t count) { children_.reserve(count); }

  /// Ticks every child that is a container; freshly placed ones get one frame
  /// of grace so they are seen on their own frame 1.
  ///
  /// `serial` is the instance the caller captured before running scripts: a
  /// walk that resumes after its container was destroyed must not be dispatched
  /// into whatever now lives at the old address.
  void advanceChildren(std::uint64_t serial);

  /// Clears the grace flag everywhere in the subtree. See advanceChildren for
  /// why the caller passes the serial it captured.
  void clearFreshFlags(std::uint64_t serial);

 protected:
  std::vector<std::unique_ptr<DisplayObject>> children_;
};

/// A placed shape: draws the rasterized DefineShape.
class ShapeObject final : public DisplayObject {
 public:
  ShapeObject(CharacterId character_id, const swf::Shape* shape);
  /// A DefineMorphShape instance: `ratio()` picks the outline to draw.
  ShapeObject(CharacterId character_id, const swf::MorphShape* morph);

  bool isShape() const noexcept override { return true; }
  const swf::Shape* shape() const noexcept { return shape_; }
  const swf::MorphShape* morphShape() const noexcept { return morph_; }

  /// Bounds in twips of the outline currently drawn.
  swf::Rect shapeBounds() const;

  /// Rasterizes lazily at `scale` (stage pixels per SWF pixel) and caches the
  /// result until the requested scale changes. `bitmaps` resolves bitmap fills.
  /// nullptr if rasterization fails.
  const RasterResult* raster(float scale, const CharacterDictionary* bitmaps) const;

 private:
  const swf::Shape* shape_{nullptr};
  const swf::MorphShape* morph_{nullptr};
  mutable std::optional<RasterResult> raster_;
  mutable float raster_scale_{0.0f};
  mutable float raster_ratio_{-1.0f};
};

/// A placed bitmap (DefineBits*) or a script-created `Bitmap`: draws pixels.
class BitmapObject final : public DisplayObject {
 public:
  /// `cache_key` identifies the texture; 0 means "use the character id", which
  /// suits timeline bitmaps. Script-created bitmaps pass a synthetic id since
  /// several of them share character id 0.
  BitmapObject(CharacterId character_id, const Surface* bitmap, std::uint16_t cache_key = 0);

  bool isBitmap() const noexcept override { return true; }
  const Surface* bitmap() const noexcept { return bitmap_; }
  std::uint16_t cacheKey() const noexcept {
    return cache_key_ != 0 ? cache_key_ : character_id_;
  }

  /// Points the object at new pixels. `version` is dereferenced on every render
  /// so script-side edits invalidate the cached texture.
  void setBitmap(const Surface* bitmap, const std::uint32_t* version = nullptr) {
    bitmap_ = bitmap;
    version_ = version;
  }
  std::uint32_t contentVersion() const noexcept {
    return version_ != nullptr ? *version_ : 0;
  }

 private:
  const Surface* bitmap_{nullptr};
  const std::uint32_t* version_{nullptr};
  std::uint16_t cache_key_{0};
};

/// Shared base for static (`DefineText`) and dynamic (`DefineEditText`) text.
///
/// Text is rendered into its own surface and then drawn exactly like a bitmap,
/// so the texture cache only re-uploads when the content or scale changes.
class TextDisplayObject : public DisplayObject {
 public:
  using DisplayObject::DisplayObject;

  bool isText() const noexcept override { return true; }

  /// Rendered pixels for `scale`, re-using the previous render when neither the
  /// scale nor the content version changed.
  const TextRenderResult* textRender(float scale, const CharacterDictionary& characters) const;

  /// Texture cache key: text objects live above the character-id range so they
  /// never collide with timeline characters.
  std::uint16_t cacheKey() const noexcept { return cache_key_; }
  std::uint32_t contentVersion() const noexcept { return version_; }

 protected:
  /// Re-renders the text; implementations fill in the surface for `scale`.
  virtual std::optional<TextRenderResult> renderText(float scale,
                                                     const CharacterDictionary& characters) const = 0;

  /// Invalidates the cached render and the uploaded texture.
  void markDirty() noexcept {
    ++version_;
    rendered_.reset();
    rendered_scale_ = 0.0f;
  }

  void setCacheKey(std::uint16_t key) noexcept { cache_key_ = key; }

 private:
  mutable std::optional<TextRenderResult> rendered_;
  mutable float rendered_scale_{0.0f};
  std::uint32_t version_{0};
  std::uint16_t cache_key_{0};
};

/// True when `point` (stage pixels) lands on this object's drawn content, or on
/// the content of any of its descendants. Used for AVM1 clip hit testing.
bool hitTestContent(const DisplayObject& object, const Mat2D& parent_world, Vec2 point);

/// A placed DefineButton / DefineButton2.
///
/// Buttons own one child per record for the state they are currently showing
/// (up, over or down); the hit-test state is never drawn. The state machine is
/// driven by the host through setState()/hitTest(), and the AVM1 runtime reacts
/// to state changes by running the matching BUTTONCONDACTIONs.
class ButtonObject final : public DisplayObjectContainer {
 public:
  enum class State : std::uint8_t { Up, Over, Down };

  ButtonObject(CharacterId character_id, const swf::ButtonDefinition* definition,
               const CharacterDictionary& dictionary);

  bool isButton() const noexcept override { return true; }
  const swf::ButtonDefinition* definition() const noexcept { return definition_; }

  State state() const noexcept { return state_; }
  /// Switches the visible state, rebuilding the children when it changes.
  void setState(State state);

  /// True when `point` (in the button's own parent space) is inside the button.
  bool hitTest(Vec2 point) const;

  /// Records whose states include `mask` (e.g. ButtonStateHitTest).
  std::vector<const swf::ButtonRecord*> recordsWithState(std::uint8_t mask) const;

 private:
  void rebuildForState();

  const swf::ButtonDefinition* definition_{nullptr};
  const CharacterDictionary* dictionary_{nullptr};
  State state_{State::Up};
};

/// A placed DefineText / DefineText2 character.
class TextObject final : public TextDisplayObject {
 public:
  TextObject(CharacterId character_id, const swf::TextDefinition* text,
             std::uint16_t cache_key = 0);

  const swf::TextDefinition* definition() const noexcept { return text_; }

 protected:
  std::optional<TextRenderResult> renderText(float scale,
                                             const CharacterDictionary& characters) const override;

 private:
  const swf::TextDefinition* text_{nullptr};
};

/// A DefineEditText character or a script-created `TextField`.
///
/// The definition is mutable because AS3 setters (`text`, `textColor`,
/// `wordWrap`, ...) change it; every setter bumps the content version so the
/// texture is re-uploaded on the next render.
class EditTextObject final : public TextDisplayObject {
 public:
  EditTextObject(CharacterId character_id, swf::EditTextDefinition definition,
                 std::uint16_t cache_key = 0);

  bool isEditText() const noexcept override { return true; }

  const swf::EditTextDefinition& definition() const noexcept { return definition_; }
  const std::string& text() const noexcept { return text_; }

  void setText(std::string text);
  void setTextColor(Rgba8 color);
  void setTextHeight(std::uint16_t height);
  void setWordWrap(bool word_wrap);
  void setMultiline(bool multiline);
  void setBorder(bool border);
  void setBorderColor(Rgba8 color);
  void setBackground(bool background);
  void setBackgroundColor(Rgba8 color);
  void setAlign(swf::TextAlign align);
  void setFontId(std::uint16_t font_id);
  void setUseOutlines(bool use_outlines);
  void setSize(float width_px, float height_px);

  bool border() const noexcept { return border_; }
  bool background() const noexcept { return background_; }
  Rgba8 borderColor() const noexcept { return border_color_; }
  Rgba8 backgroundColor() const noexcept { return background_color_; }

  /// Width of the laid-out text in twips (AS3 `textWidth`).
  std::int32_t measuredTextWidth(const CharacterDictionary& characters) const;

 protected:
  std::optional<TextRenderResult> renderText(float scale,
                                             const CharacterDictionary& characters) const override;

 private:
  swf::EditTextDefinition definition_{};
  std::string text_;
  bool border_{false};
  bool background_{false};
  Rgba8 border_color_{0, 0, 0, 255};
  Rgba8 background_color_{255, 255, 255, 255};
};

/// Called for every display object the timeline creates or re-places, right
/// after the PlaceObject fields are applied. Hosts use it to attach script
/// instances (SymbolClass, AVM1 clip actions, variable-bound text).
using PlaceHook = std::function<void(DisplayObject&, const swf::PlaceObjectTag&)>;

class MovieClipObject;

/// Hook invoked when a clip's playhead enters a frame, so a script runtime can
/// run that frame's DoAction blocks.
class FrameScriptSink {
 public:
  virtual ~FrameScriptSink() = default;
  virtual void onFrameActions(MovieClipObject& clip, const swf::TimelineFrame& frame) = 0;
  /// Runs once per tick, whether or not the clip's timeline is playing: Flash
  /// calls `onEnterFrame` handlers and `on(enterFrame)` blocks on a stopped
  /// clip too.
  virtual void onEnterFrameTick(MovieClipObject& clip) = 0;
};

/// A sprite instance (or the root movie): owns a playhead over its own frames.
class MovieClipObject final : public DisplayObjectContainer {
 public:
  /// Root timeline: `frames` and `labels` are owned by the movie definition.
  MovieClipObject(const CharacterDictionary& dictionary,
                  const std::vector<swf::TimelineFrame>* frames, std::uint16_t total_frames,
                  const std::vector<std::pair<std::string, std::uint16_t>>* labels,
                  CharacterId character_id = 0);

  /// Sprite instance: `definition` must outlive the clip.
  MovieClipObject(CharacterId character_id, const CharacterDictionary& dictionary,
                  const swf::SpriteDefinition& definition);

  bool isMovieClip() const noexcept override { return true; }

  /// 1-based playhead position.
  std::uint16_t currentFrame() const noexcept { return current_frame_; }
  std::uint16_t totalFrames() const noexcept { return total_frames_; }
  bool isPlaying() const noexcept { return playing_; }

  void play() noexcept {
    if (std::getenv("REFLASH_TRACE_PLAY") != nullptr) {
      std::fprintf(stderr, "[play] %s ptr=%p\n", name_.c_str(), static_cast<void*>(this));
    }
    playing_ = true;
  }
  void stop() noexcept {
    if (std::getenv("REFLASH_TRACE_PLAY") != nullptr) {
      std::fprintf(stderr, "[stop] %s ptr=%p frame=%u\n", name_.c_str(),
                   static_cast<void*>(this), static_cast<unsigned>(current_frame_));
    }
    playing_ = false;
  }

  /// Jumps to `frame` (1-based, clamped) or a label, rebuilding the display list
  /// from frame 1's control tags so it matches what Flash would show. Returns
  /// false when the frame or label does not exist.
  bool gotoAndStop(std::uint16_t frame);
  bool gotoAndStop(std::string_view label);
  bool gotoAndPlay(std::uint16_t frame);
  bool gotoAndPlay(std::string_view label);

  void nextFrame();
  void prevFrame();

  std::optional<std::uint16_t> frameForLabel(std::string_view label) const;

  void advanceFrame() override;

  /// Applies the control operations of `frame` to the display list.
  void enterFrame(std::uint16_t frame);

  /// Moves the playhead and applies `frame`'s control operations, but runs no
  /// scripts (used to rebuild the display list on the way to a goto target).
  void enterFrameState(std::uint16_t frame);

  /// Removes the children whose depth the timeline does not place in frames
  /// 1..target. A loop or backwards goto keeps everything the target timeline
  /// still places, so timeline instances (and their variables) survive it while
  /// attached clips at depths the timeline never owns disappear.
  void dropDepthsNotHeldAt(std::uint16_t target);

  /// Holds frame 1 back until the clip's first advance. Script-created clips
  /// (attachMovie, duplicateMovieClip) use this so the creating script can seed
  /// the instance's variables before its frame-1 actions read them.
  void deferFirstFrame() noexcept { first_frame_pending_ = true; }

  /// Hook inherited by every child sprite this clip creates.
  void setPlaceHook(const PlaceHook* hook) noexcept { hook_ = hook; }
  const PlaceHook* placeHook() const noexcept { return hook_; }

  /// Script runtime notified whenever the playhead enters a frame.
  void setFrameScriptHook(FrameScriptSink* sink) noexcept { frame_script_ = sink; }
  /// Runs the current frame's actions when they have not run yet. Placement
  /// installs the script hook after the clip has already entered frame 1.
  void dispatchFrameActions();
  FrameScriptSink* frameScriptHook() const noexcept { return frame_script_; }

  /// Children that receive per-frame tick callbacks (AVM1 enterFrame handlers).
  void addFrameListener(DisplayObject* object);
  void removeFrameListener(DisplayObject* object);
  const std::vector<DisplayObject*>& frameListeners() const noexcept { return frame_listeners_; }

  /// Frames of this clip's timeline that have been displayed at least once.
  std::uint16_t loadedFrames() const noexcept { return loaded_frames_; }

  /// Dictionary this clip's timeline resolves characters from.
  const CharacterDictionary* dictionary() const noexcept { return dictionary_; }

  /// Replaces the clip's timeline with another movie's root timeline
  /// (loadMovie). The clip keeps its name, depth, transform and parent, so
  /// `_parent`/`_root`/`play()` keep working; frame 1 is entered immediately,
  /// which runs the loaded movie's frame-1 scripts.
  void adoptTimeline(const CharacterDictionary& dictionary,
                     const std::vector<swf::TimelineFrame>* frames, std::uint16_t total_frames,
                     const std::vector<std::pair<std::string, std::uint16_t>>* labels);

  /// Drops the timeline and every child (unloadMovie); the clip stays placed.
  void unloadTimeline();

  /// The parsed control operations of `frame` (1-based), or nullptr.
  const swf::TimelineFrame* frameAt(std::uint16_t frame) const;

  /// Moves the playhead by `delta` frames, wrapping inside the timeline.
  void step(int delta);

  /// Replays the timeline from frame 1 up to the current frame, rebuilding the
  /// display list. Hosts call it after installing place hooks.
  void rebuild();

 private:
  void applyOps(const swf::TimelineFrame& ops);
  void applyPlace(const swf::PlaceObjectTag& place);
  void applyRemove(const swf::RemoveObjectTag& remove);
  std::unique_ptr<DisplayObject> createObject(CharacterId character_id,
                                              const swf::PlaceObjectTag& place);
  void seekTo(std::uint16_t frame, bool play_after);
  void replayTo(std::uint16_t target, bool play_after);
  void resetTimeline();

  const CharacterDictionary* dictionary_{nullptr};
  const std::vector<swf::TimelineFrame>* frames_{nullptr};
  std::uint16_t total_frames_{1};
  std::uint16_t current_frame_{1};
  /// Frame whose control tags have been applied. Frame actions must wait for
  /// it: Flash builds a frame's display list before running its actions, and
  /// the placement hook runs earlier still (it registers clip actions).
  std::uint16_t applied_frame_{0};
  bool playing_{true};
  /// Frame 1's actions wait for the first advance (see deferFirstFrame).
  bool first_frame_pending_{false};
  /// Set while a seek replays the timeline; nested gotos from frame actions are
  /// queued instead of recursing (a frame that gotos its own frame would
  /// otherwise loop forever).
  bool seeking_{false};
  std::optional<std::uint16_t> pending_seek_;
  bool pending_play_{false};
  const std::vector<std::pair<std::string, std::uint16_t>>* labels_{nullptr};
  const PlaceHook* hook_{nullptr};
  FrameScriptSink* frame_script_{nullptr};
  /// Frame whose actions were last dispatched, so a re-installed hook does not
  /// run them twice.
  std::uint16_t actions_frame_{0};
  std::vector<DisplayObject*> frame_listeners_;
  std::uint16_t loaded_frames_{1};
};

/// One DoABC / DoABC2 tag payload, kept opaque for the host to compile.
struct AbcBlock {
  swf::TagCode code{swf::TagCode::DoABC};
  std::vector<std::uint8_t> payload;
};

/// Everything the display list needs from a parsed SWF file.
struct MovieDefinition {
  CharacterDictionary characters;
  std::vector<swf::TimelineFrame> frames;
  /// Movie-level DoInitAction blocks, run once before the first frame.
  std::vector<swf::ActionCode> init_actions;
  std::uint16_t frame_count{0};
  std::vector<std::pair<std::string, std::uint16_t>> frame_labels;
  std::unordered_map<CharacterId, std::string> symbol_classes;
  std::vector<std::pair<CharacterId, std::string>> exports;
  Rgba8 background{255, 255, 255, 255};
  /// Movie-level SoundStreamHead; SoundStreamBlocks live on the frames.
  std::optional<swf::SoundStreamHead> stream_head;
  /// Raw DoABC / DoABC2 tags, kept opaque for the host to compile.
  std::vector<AbcBlock> abc_blocks;
  swf::Rect frame_size{};
  float frame_rate{0.0f};
  /// Diagnostics for characters that could not be parsed (skipped, not fatal).
  std::vector<swf::Diagnostic> skipped_characters;

  std::optional<std::uint16_t> frameForLabel(std::string_view label) const;
};

/// Walks a movie's tag stream: dictionary, root timeline, labels, symbols.
std::optional<MovieDefinition> buildMovieDefinition(std::span<const std::uint8_t> tag_stream,
                                                    const swf::Rect& frame_size,
                                                    std::uint16_t declared_frames,
                                                    float frame_rate, std::uint8_t swf_version,
                                                    swf::Diagnostic* diagnostic = nullptr);

/// Same, taking the header from an opened SWF reader.
std::optional<MovieDefinition> buildMovieDefinition(const swf::Reader& reader,
                                                    swf::Diagnostic* diagnostic = nullptr);

/// Uploads each character's pixels once and owns the resulting texture handles.
class TextureCache {
 public:
  /// Texture for `id` at `version`, uploading `surface` on first use or when
  /// the version changes (kNoTexture on failure).
  TextureHandle texture(std::uint32_t key, const Surface& surface, Backend& backend,
                        std::uint32_t version = 0);

  /// Releases every handle created so far; the cache is empty afterwards.
  void release(Backend& backend);

  /// Drops the lookup table (the handles stay owned for release()).
  void clear() noexcept { handles_.clear(); }

  std::size_t size() const noexcept { return handles_.size(); }

 private:
  struct Entry {
    TextureHandle handle{kNoTexture};
    std::uint32_t version{0};
  };

  std::unordered_map<std::uint32_t, Entry> handles_;
  std::vector<TextureHandle> all_;
};

/// Everything an offscreen filter pass needs, threaded through the draw walk.
struct RenderContext {
  /// Buffer pool for offscreen subtree renders (nullptr disables filtering).
  ScratchArena* scratch{nullptr};
  /// Stage pixel size of the offscreen surfaces.
  int width{0};
  int height{0};
  /// Textures created for filtered composites; released after the batch.
  std::vector<TextureHandle>* transient_textures{nullptr};
  /// Number of filtered objects rendered (diagnostics/tests).
  std::size_t* filtered_objects{nullptr};
  /// Largest offscreen filter surface in pixels, for budget checks (tests).
  int* largest_filter_surface{nullptr};
};

/// Appends the draw items for `object` and its descendants, treating `object`
/// as a child of `parent_transform`. `scale` is stage pixels per SWF pixel.
///
/// Objects carrying filters are rendered into an offscreen surface from
/// `context`, filtered there, uploaded as one texture and emitted as a single
/// draw item, so the filter applies to the object's whole subtree.
void collectDrawItems(const DisplayObject& object, const CharacterDictionary& characters,
                      const Mat2D& parent_transform, const ColorTransform& parent_color,
                      float scale, TextureCache& textures, Backend& backend,
                      std::vector<DrawItem>& out, RenderContext* context = nullptr,
                      bool apply_own_filters = true);

/// The stage: owns the root movie clip, the framebuffer and the texture cache.
///
/// Rendering concatenates each node's transform and colour transform from the
/// root, emits one DrawItem per visible shape in depth order (the child lists
/// are already sorted) and hands them to the backend in batches.
class Stage {
 public:
  explicit Stage(const MovieDefinition& movie);

  MovieClipObject& root() noexcept { return root_; }
  const MovieDefinition& movie() const noexcept { return *movie_; }

  int width() const noexcept { return surface_.width(); }
  int height() const noexcept { return surface_.height(); }
  const Surface& surface() const noexcept { return surface_; }
  Surface& surface() noexcept { return surface_; }

  Rgba8 backgroundColor() const noexcept { return background_; }
  void setBackgroundColor(Rgba8 color) noexcept { background_ = color; }

  /// Stage pixels per SWF pixel (1.0 = 20 twips per pixel).
  float scale() const noexcept { return scale_; }
  void setScale(float scale);

  /// Renders `scale` device pixels per SWF pixel: the surface grows to match so
  /// content stays 1:1 instead of being stretched after the fact.
  void setPixelScale(float scale);
  /// Movie size in SWF pixels, independent of the render scale.
  int movieWidth() const noexcept { return movie_width_; }
  int movieHeight() const noexcept { return movie_height_; }

  void setPlaceHook(PlaceHook hook) { place_hook_ = std::move(hook); }

  /// Notified when an object leaves the display list, before it is destroyed.
  void setDetachHook(DisplayObject::DetachHook hook) { detach_hook_ = std::move(hook); }
  const DisplayObject::DetachHook* detachHookRef() const noexcept { return &detach_hook_; }
  /// Hook currently installed (clips copy the pointer when they are created).
  const PlaceHook* placeHookRef() const noexcept { return &place_hook_; }

  /// Advances the root timeline one frame (and every playing descendant).
  void advanceFrame() { root_.advanceFrame(); }

  /// Renders the current frame into the stage surface through `backend`.
  void render(Backend& backend);

  /// Number of textures created so far (diagnostics/tests).
  std::size_t textureCount() const noexcept { return textures_.size(); }
  /// Offscreen buffer pool used by the filter pipeline.
  ScratchArena& scratch() noexcept { return scratch_; }
  /// Number of filter passes applied by the last render() (diagnostics/tests).
  std::size_t filteredObjects() const noexcept { return filtered_objects_; }
  /// Largest offscreen filter surface used by the last render, in pixels.
  int largestFilterSurface() const noexcept { return largest_filter_surface_; }
  /// Drops cached textures; call before destroying the backend they belong to.
  void releaseTextures(Backend& backend);

 private:
  const MovieDefinition* movie_{nullptr};
  MovieClipObject root_;
  Surface surface_;
  int movie_width_{0};
  int movie_height_{0};
  Rgba8 background_{255, 255, 255, 255};
  float scale_{1.0f};
  TextureCache textures_;
  PlaceHook place_hook_;
  DisplayObject::DetachHook detach_hook_;
  ScratchArena scratch_;
  std::size_t filtered_objects_{0};
  int largest_filter_surface_{0};
};

}  // namespace reflash
