#pragma once

#include <cstdint>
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
#include "render/rasterizer.h"
#include "render/surface.h"
#include "swf/display_tags.h"
#include "swf/reader.h"
#include "swf/shape.h"
#include "swf/types.h"

namespace reflash {

using CharacterId = std::uint16_t;

/// Characters defined by the SWF, keyed by character id.
///
/// Shapes and sprites are stored by value so a definition stays valid for the
/// whole movie; pointers handed out by find*() live as long as the dictionary.
class CharacterDictionary {
 public:
  void addShape(const swf::Shape& shape);
  void addSprite(swf::SpriteDefinition sprite);

  const swf::Shape* findShape(CharacterId id) const;
  const swf::SpriteDefinition* findSprite(CharacterId id) const;

  std::size_t shapeCount() const noexcept { return shapes_.size(); }
  std::size_t spriteCount() const noexcept { return sprites_.size(); }
  std::size_t size() const noexcept { return shapes_.size() + sprites_.size(); }
  bool empty() const noexcept { return shapes_.empty() && sprites_.empty(); }

 private:
  std::unordered_map<CharacterId, swf::Shape> shapes_;
  std::unordered_map<CharacterId, swf::SpriteDefinition> sprites_;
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
class DisplayObject {
 public:
  explicit DisplayObject(CharacterId character_id = 0);
  virtual ~DisplayObject() = default;

  DisplayObject(const DisplayObject&) = delete;
  DisplayObject& operator=(const DisplayObject&) = delete;

  CharacterId characterId() const noexcept { return character_id_; }

  std::uint16_t depth() const noexcept { return depth_; }
  void setDepth(std::uint16_t depth) noexcept { depth_ = depth; }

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

  std::uint16_t clipDepth() const noexcept { return clip_depth_; }
  void setClipDepth(std::uint16_t clip_depth) noexcept { clip_depth_ = clip_depth; }

  DisplayObject* parent() const noexcept { return parent_; }

  virtual bool isContainer() const noexcept { return false; }
  virtual bool isMovieClip() const noexcept { return false; }
  virtual bool isShape() const noexcept { return false; }

  /// Advances this object's own timeline by one frame (containers only).
  virtual void advanceFrame() {}

  /// False while the object was placed during the current tick; such children
  /// are skipped once so they display their own frame 1 for a full frame.
  bool isFresh() const noexcept { return fresh_; }
  void markFresh() noexcept { fresh_ = true; }
  void clearFresh() noexcept { fresh_ = false; }

 protected:
  friend class DisplayObjectContainer;

  CharacterId character_id_{0};
  std::uint16_t depth_{0};
  std::string name_;
  Mat2D transform_{};
  ColorTransform color_{};
  BlendMode blend_{BlendMode::Normal};
  bool visible_{true};
  std::uint16_t clip_depth_{0};
  bool fresh_{false};
  DisplayObject* parent_{nullptr};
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
  std::unique_ptr<DisplayObject> removeChildAtDepth(std::uint16_t depth);

  DisplayObject* childAtDepth(std::uint16_t depth) const;
  DisplayObject* childByName(std::string_view name) const;
  DisplayObject* childAt(std::size_t index) const;

  void removeAllChildren();
  void reserveChildren(std::size_t count) { children_.reserve(count); }

  /// Ticks every child that is a container; freshly placed ones get one frame
  /// of grace so they are seen on their own frame 1.
  void advanceChildren();

  /// Clears the grace flag everywhere in the subtree.
  void clearFreshFlags();

 protected:
  std::vector<std::unique_ptr<DisplayObject>> children_;
};

/// A placed shape: draws the rasterized DefineShape.
class ShapeObject final : public DisplayObject {
 public:
  ShapeObject(CharacterId character_id, const swf::Shape* shape);

  bool isShape() const noexcept override { return true; }
  const swf::Shape* shape() const noexcept { return shape_; }

  /// Rasterizes lazily at `scale` (stage pixels per SWF pixel) and caches the
  /// result until the requested scale changes. nullptr if rasterization fails.
  const RasterResult* raster(float scale) const;

 private:
  const swf::Shape* shape_{nullptr};
  mutable std::optional<RasterResult> raster_;
  mutable float raster_scale_{0.0f};
};

/// Called for every display object the timeline creates, right after its own
/// frame 1 is applied. Hosts use it to attach script instances (SymbolClass).
using PlaceHook = std::function<void(DisplayObject&)>;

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

  void play() noexcept { playing_ = true; }
  void stop() noexcept { playing_ = false; }

  /// Jumps to `frame` (1-based, clamped) or a label, replaying the timeline from
  /// frame 1 so the display list matches what Flash would show. Returns false
  /// when the frame or label does not exist.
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

  /// Hook inherited by every child sprite this clip creates.
  void setPlaceHook(const PlaceHook* hook) noexcept { hook_ = hook; }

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
  void resetTimeline();

  const CharacterDictionary* dictionary_{nullptr};
  const std::vector<swf::TimelineFrame>* frames_{nullptr};
  std::uint16_t total_frames_{1};
  std::uint16_t current_frame_{1};
  bool playing_{true};
  const std::vector<std::pair<std::string, std::uint16_t>>* labels_{nullptr};
  const PlaceHook* hook_{nullptr};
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
  std::uint16_t frame_count{0};
  std::vector<std::pair<std::string, std::uint16_t>> frame_labels;
  std::unordered_map<CharacterId, std::string> symbol_classes;
  std::vector<std::pair<CharacterId, std::string>> exports;
  Rgba8 background{255, 255, 255, 255};
  /// Raw DoABC / DoABC2 tags, kept opaque for the host to compile.
  std::vector<AbcBlock> abc_blocks;
  swf::Rect frame_size{};
  float frame_rate{0.0f};

  std::optional<std::uint16_t> frameForLabel(std::string_view label) const;
};

/// Walks a movie's tag stream: dictionary, root timeline, labels, symbols.
std::optional<MovieDefinition> buildMovieDefinition(std::span<const std::uint8_t> tag_stream,
                                                    const swf::Rect& frame_size,
                                                    std::uint16_t declared_frames,
                                                    float frame_rate,
                                                    swf::Diagnostic* diagnostic = nullptr);

/// Same, taking the header from an opened SWF reader.
std::optional<MovieDefinition> buildMovieDefinition(const swf::Reader& reader,
                                                    swf::Diagnostic* diagnostic = nullptr);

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

  void setPlaceHook(PlaceHook hook) { place_hook_ = std::move(hook); }

  /// Advances the root timeline one frame (and every playing descendant).
  void advanceFrame() { root_.advanceFrame(); }

  /// Renders the current frame into the stage surface through `backend`.
  void render(Backend& backend);

  /// Number of textures created so far (diagnostics/tests).
  std::size_t textureCount() const noexcept { return textures_.size(); }
  /// Drops cached textures; call before destroying the backend they belong to.
  void releaseTextures(Backend& backend);

 private:
  void collect(const DisplayObjectContainer& container, const Mat2D& parent_transform,
               const ColorTransform& parent_color, std::vector<DrawItem>& out,
               Backend& backend);

  const MovieDefinition* movie_{nullptr};
  MovieClipObject root_;
  Surface surface_;
  Rgba8 background_{255, 255, 255, 255};
  float scale_{1.0f};
  std::unordered_map<CharacterId, TextureHandle> textures_;
  std::vector<TextureHandle> all_textures_;
  PlaceHook place_hook_;
};

}  // namespace reflash
