#include "render/displaylist.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <utility>

#include "swf/display_tags.h"
#include "swf/stream.h"

namespace reflash {
namespace {

constexpr float kTwipsToPixels = 1.0f / 20.0f;

/// Inserts `child` before the first sibling with a greater depth.
void insertSorted(std::vector<std::unique_ptr<DisplayObject>>& children,
                  std::unique_ptr<DisplayObject> child) {
  const auto depth = child->depth();
  const auto position = std::find_if(
      children.begin(), children.end(),
      [depth](const std::unique_ptr<DisplayObject>& sibling) {
        return sibling->depth() > depth;
      });
  children.insert(position, std::move(child));
}

}  // namespace

Mat2D matrixToMat2D(const swf::Matrix& matrix) noexcept {
  Mat2D out;
  out.a = matrix.scale_x;
  out.b = matrix.rotate_skew0;
  out.c = matrix.rotate_skew1;
  out.d = matrix.scale_y;
  out.tx = static_cast<float>(matrix.translate_x) * kTwipsToPixels;
  out.ty = static_cast<float>(matrix.translate_y) * kTwipsToPixels;
  return out;
}

ColorTransform cxformToColorTransform(const swf::Cxform& cxform) noexcept {
  ColorTransform out;
  if (cxform.has_multiply) {
    out.mul_r = cxform.mul_r;
    out.mul_g = cxform.mul_g;
    out.mul_b = cxform.mul_b;
    out.mul_a = cxform.has_alpha ? cxform.mul_a : 1.0f;
  }
  if (cxform.has_add) {
    out.add_r = cxform.add_r;
    out.add_g = cxform.add_g;
    out.add_b = cxform.add_b;
    out.add_a = cxform.has_alpha ? cxform.add_a : 0.0f;
  }
  return out;
}

BlendMode blendModeFromCode(std::uint8_t code) noexcept {
  switch (code) {
    case 1:
      return BlendMode::Normal;
    case 2:
      // Layer behaves like normal compositing until offscreen buffers land.
      return BlendMode::Normal;
    case 3:
      return BlendMode::Multiply;
    case 4:
      return BlendMode::Screen;
    case 5:
      return BlendMode::Lighten;
    case 6:
      return BlendMode::Darken;
    case 7:
      return BlendMode::Difference;
    case 8:
      return BlendMode::Add;
    case 9:
      return BlendMode::Subtract;
    case 10:
      return BlendMode::Invert;
    case 11:
      // Alpha needs a layer; treat as normal for now.
      return BlendMode::Normal;
    case 12:
      return BlendMode::Erase;
    case 13:
      return BlendMode::Overlay;
    case 14:
      return BlendMode::HardLight;
    default:
      return BlendMode::Normal;
  }
}

ColorTransform concatColorTransforms(const ColorTransform& parent,
                                     const ColorTransform& child) noexcept {
  ColorTransform out;
  out.mul_r = parent.mul_r * child.mul_r;
  out.mul_g = parent.mul_g * child.mul_g;
  out.mul_b = parent.mul_b * child.mul_b;
  out.mul_a = parent.mul_a * child.mul_a;
  out.add_r = parent.mul_r * child.add_r + parent.add_r;
  out.add_g = parent.mul_g * child.add_g + parent.add_g;
  out.add_b = parent.mul_b * child.add_b + parent.add_b;
  out.add_a = parent.mul_a * child.add_a + parent.add_a;
  return out;
}

namespace {

/// Applies the attributes carried by a place record to an existing object.
void applyPlaceFields(DisplayObject& object, const swf::PlaceObjectTag& place) {
  if (place.has_matrix) {
    object.setTransform(matrixToMat2D(place.matrix));
  }
  if (place.has_color_transform) {
    object.setColorTransform(cxformToColorTransform(place.color_transform));
  }
  if (place.has_name && !place.name.empty()) {
    object.setName(place.name);
  }
  if (place.has_clip_depth) {
    object.setClipDepth(place.clip_depth);
  }
  if (place.has_blend_mode) {
    object.setBlendMode(blendModeFromCode(place.blend_mode));
  }
  if (place.has_visible) {
    object.setVisible(place.visible);
  }
}

}  // namespace

// --- CharacterDictionary ---------------------------------------------------

void CharacterDictionary::addShape(const swf::Shape& shape) {
  shapes_[shape.character_id] = shape;
}

void CharacterDictionary::addSprite(swf::SpriteDefinition sprite) {
  const auto id = sprite.sprite_id;
  sprites_[id] = std::move(sprite);
}

const swf::Shape* CharacterDictionary::findShape(CharacterId id) const {
  const auto found = shapes_.find(id);
  return found != shapes_.end() ? &found->second : nullptr;
}

const swf::SpriteDefinition* CharacterDictionary::findSprite(CharacterId id) const {
  const auto found = sprites_.find(id);
  return found != sprites_.end() ? &found->second : nullptr;
}

// --- DisplayObject ---------------------------------------------------------

DisplayObject::DisplayObject(CharacterId character_id) : character_id_(character_id) {}

// --- DisplayObjectContainer ------------------------------------------------

DisplayObject* DisplayObjectContainer::addChild(std::unique_ptr<DisplayObject> child) {
  if (child == nullptr) {
    return nullptr;
  }
  child->parent_ = this;
  auto* raw = child.get();
  insertSorted(children_, std::move(child));
  return raw;
}

std::unique_ptr<DisplayObject> DisplayObjectContainer::removeChild(const DisplayObject* child) {
  const auto found = std::find_if(
      children_.begin(), children_.end(),
      [child](const std::unique_ptr<DisplayObject>& candidate) { return candidate.get() == child; });
  if (found == children_.end()) {
    return nullptr;
  }
  auto owned = std::move(*found);
  children_.erase(found);
  owned->parent_ = nullptr;
  return owned;
}

std::unique_ptr<DisplayObject> DisplayObjectContainer::removeChildAtDepth(std::uint16_t depth) {
  for (auto it = children_.begin(); it != children_.end(); ++it) {
    if ((*it)->depth() == depth) {
      auto owned = std::move(*it);
      children_.erase(it);
      owned->parent_ = nullptr;
      return owned;
    }
  }
  return nullptr;
}

DisplayObject* DisplayObjectContainer::childAtDepth(std::uint16_t depth) const {
  for (const auto& child : children_) {
    if (child->depth() == depth) {
      return child.get();
    }
  }
  return nullptr;
}

DisplayObject* DisplayObjectContainer::childByName(std::string_view name) const {
  for (const auto& child : children_) {
    if (child->name() == name) {
      return child.get();
    }
  }
  return nullptr;
}

DisplayObject* DisplayObjectContainer::childAt(std::size_t index) const {
  return index < children_.size() ? children_[index].get() : nullptr;
}

void DisplayObjectContainer::removeAllChildren() {
  for (auto& child : children_) {
    child->parent_ = nullptr;
  }
  children_.clear();
}

void DisplayObjectContainer::clearFreshFlags() {
  for (const auto& child : children_) {
    child->clearFresh();
    if (child->isContainer()) {
      static_cast<DisplayObjectContainer&>(*child).clearFreshFlags();
    }
  }
}

void DisplayObjectContainer::advanceChildren() {
  for (const auto& child : children_) {
    if (child->isContainer()) {
      if (child->isFresh()) {
        child->clearFresh();
        continue;
      }
      child->advanceFrame();
    }
  }
}

// --- ShapeObject -----------------------------------------------------------

ShapeObject::ShapeObject(CharacterId character_id, const swf::Shape* shape)
    : DisplayObject(character_id), shape_(shape) {}

const RasterResult* ShapeObject::raster(float scale) const {
  if (shape_ == nullptr) {
    return nullptr;
  }
  if (raster_.has_value() && raster_scale_ == scale) {
    return &*raster_;
  }
  RasterOptions options;
  options.scale = scale;
  options.background = kTransparent;
  auto result = rasterizeShape(*shape_, options);
  if (!result) {
    raster_.reset();
    raster_scale_ = 0.0f;
    return nullptr;
  }
  raster_ = std::move(*result);
  raster_scale_ = scale;
  return &*raster_;
}

// --- MovieClipObject -------------------------------------------------------

MovieClipObject::MovieClipObject(const CharacterDictionary& dictionary,
                                 const std::vector<swf::TimelineFrame>* frames,
                                 std::uint16_t total_frames,
                                 const std::vector<std::pair<std::string, std::uint16_t>>* labels,
                                 CharacterId character_id)
    : DisplayObjectContainer(character_id),
      dictionary_(&dictionary),
      frames_(frames),
      total_frames_(std::max<std::uint16_t>(1, total_frames)),
      labels_(labels) {}

MovieClipObject::MovieClipObject(CharacterId character_id, const CharacterDictionary& dictionary,
                                 const swf::SpriteDefinition& definition)
    : DisplayObjectContainer(character_id),
      dictionary_(&dictionary),
      frames_(&definition.frames),
      total_frames_(std::max<std::uint16_t>(1, definition.frame_count)),
      labels_(&definition.frame_labels) {}

std::optional<std::uint16_t> MovieClipObject::frameForLabel(std::string_view label) const {
  if (labels_ == nullptr) {
    return std::nullopt;
  }
  for (const auto& [name, frame] : *labels_) {
    if (name == label) {
      return frame;
    }
  }
  return std::nullopt;
}

bool MovieClipObject::gotoAndStop(std::uint16_t frame) {
  if (frame == 0 || frame > total_frames_) {
    return false;
  }
  seekTo(frame, false);
  return true;
}

bool MovieClipObject::gotoAndStop(std::string_view label) {
  const auto frame = frameForLabel(label);
  return frame.has_value() && gotoAndStop(*frame);
}

bool MovieClipObject::gotoAndPlay(std::uint16_t frame) {
  if (frame == 0 || frame > total_frames_) {
    return false;
  }
  seekTo(frame, true);
  return true;
}

bool MovieClipObject::gotoAndPlay(std::string_view label) {
  const auto frame = frameForLabel(label);
  return frame.has_value() && gotoAndPlay(*frame);
}

void MovieClipObject::nextFrame() {
  const auto next = current_frame_ >= total_frames_ ? std::uint16_t{1}
                                                    : static_cast<std::uint16_t>(current_frame_ + 1);
  seekTo(next, playing_);
}

void MovieClipObject::prevFrame() {
  const auto previous = current_frame_ <= 1 ? total_frames_
                                            : static_cast<std::uint16_t>(current_frame_ - 1);
  seekTo(previous, playing_);
}

void MovieClipObject::enterFrame(std::uint16_t frame) {
  current_frame_ = std::max<std::uint16_t>(1, frame);
  if (frames_ == nullptr) {
    return;
  }
  const auto index = static_cast<std::size_t>(current_frame_ - 1);
  if (index < frames_->size()) {
    applyOps((*frames_)[index]);
  }
}

void MovieClipObject::advanceFrame() {
  if (playing_ && frames_ != nullptr && !frames_->empty()) {
    const auto next = current_frame_ >= total_frames_ ? std::uint16_t{1}
                                                     : static_cast<std::uint16_t>(current_frame_ + 1);
    enterFrame(next);
  }
  advanceChildren();
}

void MovieClipObject::rebuild() {
  seekTo(current_frame_ == 0 ? std::uint16_t{1} : current_frame_, playing_);
}

void MovieClipObject::seekTo(std::uint16_t frame, bool play_after) {
  const auto target = std::clamp<std::uint16_t>(frame, 1, total_frames_);
  resetTimeline();
  playing_ = true;
  enterFrame(1);
  for (std::uint16_t f = 1; f < target; ++f) {
    advanceFrame();
  }
  playing_ = play_after;
  // Objects created while seeking are on screen already; the next tick moves them.
  clearFreshFlags();
}

void MovieClipObject::resetTimeline() {
  removeAllChildren();
  current_frame_ = 0;
}

void MovieClipObject::applyOps(const swf::TimelineFrame& ops) {
  for (const auto& op : ops.ops) {
    if (op.kind == swf::ControlOpKind::Remove) {
      applyRemove(op.remove);
    } else {
      applyPlace(op.place);
    }
  }
}

void MovieClipObject::applyRemove(const swf::RemoveObjectTag& remove) {
  // RemoveObject's character id is informational; the depth identifies the slot.
  (void)removeChildAtDepth(remove.depth);
}

std::unique_ptr<DisplayObject> MovieClipObject::createObject(
    CharacterId character_id, const swf::PlaceObjectTag& place) {
  if (dictionary_ == nullptr) {
    return nullptr;
  }
  std::unique_ptr<DisplayObject> created;
  if (const auto* sprite = dictionary_->findSprite(character_id)) {
    auto clip = std::make_unique<MovieClipObject>(character_id, *dictionary_, *sprite);
    clip->hook_ = hook_;
    created = std::move(clip);
    // A placed sprite immediately shows its own frame 1.
    static_cast<MovieClipObject&>(*created).enterFrame(1);
  } else if (const auto* shape = dictionary_->findShape(character_id)) {
    created = std::make_unique<ShapeObject>(character_id, shape);
  } else {
    // Bitmaps, text, buttons and sounds are not modelled yet.
    return nullptr;
  }

  created->setDepth(place.depth);
  applyPlaceFields(*created, place);
  if (hook_ != nullptr && *hook_) {
    (*hook_)(*created);
  }
  return created;
}

void MovieClipObject::applyPlace(const swf::PlaceObjectTag& place) {
  DisplayObject* existing = childAtDepth(place.depth);

  // A depth holds a single character. Placing the *same* character again (a
  // looping timeline re-running the frame, or PlaceFlagMove updating it) keeps
  // the instance so script objects survive; a different character replaces it.
  const bool replaces = existing != nullptr && place.has_character &&
                        existing->characterId() != place.character_id;
  if (replaces) {
    (void)removeChildAtDepth(place.depth);
    existing = nullptr;
  }

  if (existing == nullptr) {
    if (!place.has_character) {
      return;  // "move" of an empty depth: nothing to modify
    }
    auto created = createObject(place.character_id, place);
    if (created == nullptr) {
      return;
    }
    created->markFresh();
    addChild(std::move(created));
    return;
  }

  applyPlaceFields(*existing, place);
}

// --- MovieDefinition -------------------------------------------------------

std::optional<std::uint16_t> MovieDefinition::frameForLabel(std::string_view label) const {
  for (const auto& [name, frame] : frame_labels) {
    if (name == label) {
      return frame;
    }
  }
  return std::nullopt;
}

std::optional<MovieDefinition> buildMovieDefinition(std::span<const std::uint8_t> tag_stream,
                                                    const swf::Rect& frame_size,
                                                    std::uint16_t declared_frames,
                                                    float frame_rate,
                                                    swf::Diagnostic* diagnostic) {
  MovieDefinition movie;
  movie.frame_size = frame_size;
  movie.frame_rate = frame_rate;

  std::vector<swf::TimelineFrame> frames;
  swf::TimelineFrame current;

  swf::TagWalker walker{tag_stream};
  while (const auto tag = walker.next()) {
    const auto payload = walker.payload(*tag);
    switch (tag->code) {
      case swf::TagCode::SetBackgroundColor: {
        const auto color = swf::parseSetBackgroundColor(payload, diagnostic);
        if (!color) {
          return std::nullopt;
        }
        movie.background = Rgba8{color->r, color->g, color->b, color->a};
        break;
      }
      case swf::TagCode::DefineShape:
      case swf::TagCode::DefineShape2:
      case swf::TagCode::DefineShape3:
      case swf::TagCode::DefineShape4: {
        const auto shape = swf::parseShape(payload, tag->code, diagnostic);
        if (!shape) {
          return std::nullopt;
        }
        movie.characters.addShape(*shape);
        break;
      }
      case swf::TagCode::DefineSprite: {
        auto sprite = swf::parseDefineSprite(payload, diagnostic);
        if (!sprite) {
          return std::nullopt;
        }
        movie.characters.addSprite(std::move(*sprite));
        break;
      }
      case swf::TagCode::PlaceObject:
      case swf::TagCode::PlaceObject2:
      case swf::TagCode::PlaceObject3: {
        auto place = swf::parsePlaceObject(tag->code, payload, diagnostic);
        if (!place) {
          return std::nullopt;
        }
        swf::ControlOp op;
        op.kind = swf::ControlOpKind::Place;
        op.place = std::move(*place);
        current.ops.push_back(std::move(op));
        break;
      }
      case swf::TagCode::RemoveObject:
      case swf::TagCode::RemoveObject2: {
        auto remove = swf::parseRemoveObject(tag->code, payload, diagnostic);
        if (!remove) {
          return std::nullopt;
        }
        swf::ControlOp op;
        op.kind = swf::ControlOpKind::Remove;
        op.remove = *remove;
        current.ops.push_back(std::move(op));
        break;
      }
      case swf::TagCode::ShowFrame:
        frames.push_back(std::move(current));
        current = swf::TimelineFrame{};
        break;
      case swf::TagCode::FrameLabel: {
        const auto label = swf::parseFrameLabel(payload, diagnostic);
        if (!label) {
          return std::nullopt;
        }
        movie.frame_labels.emplace_back(label->name,
                                        static_cast<std::uint16_t>(frames.size() + 1));
        break;
      }
      case swf::TagCode::ExportAssets: {
        const auto assets = swf::parseExportAssets(payload, diagnostic);
        if (!assets) {
          return std::nullopt;
        }
        for (const auto& asset : *assets) {
          movie.exports.emplace_back(asset.character_id, asset.name);
        }
        break;
      }
      case swf::TagCode::SymbolClass: {
        const auto symbols = swf::parseSymbolClass(payload, diagnostic);
        if (!symbols) {
          return std::nullopt;
        }
        for (const auto& symbol : *symbols) {
          movie.symbol_classes[symbol.character_id] = symbol.class_name;
        }
        break;
      }
      case swf::TagCode::DoABC:
      case swf::TagCode::DoABC2:
        movie.abc_blocks.push_back(AbcBlock{tag->code,
                                            std::vector<std::uint8_t>(payload.begin(),
                                                                      payload.end())});
        break;
      case swf::TagCode::End:
        break;
      default:
        break;
    }
    if (tag->code == swf::TagCode::End) {
      break;
    }
  }

  if (walker.failed()) {
    if (diagnostic != nullptr) {
      *diagnostic = walker.diagnostic();
    }
    return std::nullopt;
  }

  // A trailing group of control tags with no ShowFrame still counts as a frame.
  if (!current.empty()) {
    frames.push_back(std::move(current));
  }
  if (frames.empty()) {
    frames.emplace_back();
  }
  movie.frames = std::move(frames);
  movie.frame_count = std::max<std::uint16_t>(
      declared_frames, static_cast<std::uint16_t>(movie.frames.size()));
  if (movie.frame_count == 0) {
    movie.frame_count = 1;
  }
  return movie;
}

std::optional<MovieDefinition> buildMovieDefinition(const swf::Reader& reader,
                                                    swf::Diagnostic* diagnostic) {
  const auto& header = reader.header();
  return buildMovieDefinition(reader.tagStream(), header.frame_size, header.frame_count,
                              header.frame_rate, diagnostic);
}

// --- Stage -----------------------------------------------------------------

Stage::Stage(const MovieDefinition& movie)
    : movie_(&movie),
      root_(movie.characters, &movie.frames, movie.frame_count, &movie.frame_labels),
      surface_(std::max(1, static_cast<int>(std::lround(movie.frame_size.widthPx()))),
               std::max(1, static_cast<int>(std::lround(movie.frame_size.heightPx()))),
               movie.background),
      background_(movie.background) {
  root_.setPlaceHook(&place_hook_);
  root_.enterFrame(1);
  // Frame 1 is the initial state, not a tick: children start advancing at once.
  root_.clearFreshFlags();
}

void Stage::setScale(float scale) {
  if (scale == scale_) {
    return;
  }
  scale_ = scale;
  // Rasters are re-made at the new scale; the old textures are released later.
  textures_.clear();
}

void Stage::releaseTextures(Backend& backend) {
  for (const TextureHandle handle : all_textures_) {
    if (handle != kNoTexture) {
      backend.releaseTexture(handle);
    }
  }
  all_textures_.clear();
  textures_.clear();
}

void Stage::render(Backend& backend) {
  surface_.clear(background_);
  backend.beginFrame(surface_);

  std::vector<DrawItem> items;
  items.reserve(16);
  collect(root_, Mat2D::identity(), ColorTransform{}, items, backend);
  if (!items.empty()) {
    backend.drawBatch(items);
  }

  backend.endFrame();
}

void Stage::collect(const DisplayObjectContainer& container, const Mat2D& parent_transform,
                    const ColorTransform& parent_color, std::vector<DrawItem>& out,
                    Backend& backend) {
  const Mat2D zoom = Mat2D::scaling(scale_, scale_);
  for (const auto& child_ptr : container.children()) {
    const DisplayObject& child = *child_ptr;
    if (!child.visible()) {
      continue;
    }
    const Mat2D world = parent_transform * child.transform();
    const ColorTransform color = concatColorTransforms(parent_color, child.colorTransform());
    if (color.mul_a <= 0.0f) {
      continue;
    }

    if (child.isShape()) {
      const auto& shape_object = static_cast<const ShapeObject&>(child);
      const RasterResult* raster = shape_object.raster(scale_);
      if (raster == nullptr || raster->surface.empty()) {
        continue;
      }
      // Shapes are immutable, so one texture per character is enough and it
      // cannot outlive the object that requested it.
      auto& handle = textures_[shape_object.characterId()];
      if (handle == kNoTexture) {
        handle = backend.createTexture(raster->surface);
        if (handle != kNoTexture) {
          all_textures_.push_back(handle);
        }
      }
      if (handle == kNoTexture) {
        continue;
      }
      // The texture covers the shape's twip bounds, so map the unit square to
      // those bounds (in pixels) before the object's own transform.
      const auto& bounds = raster->bounds;
      const Mat2D placement =
          Mat2D::translation(static_cast<float>(bounds.xmin) * kTwipsToPixels,
                             static_cast<float>(bounds.ymin) * kTwipsToPixels) *
          Mat2D::scaling(static_cast<float>(bounds.width()) * kTwipsToPixels,
                         static_cast<float>(bounds.height()) * kTwipsToPixels);

      DrawItem item;
      item.texture = handle;
      item.transform = zoom * world * placement;
      item.color = color;
      item.blend = child.blendMode();
      out.push_back(item);
    } else if (child.isContainer()) {
      collect(static_cast<const DisplayObjectContainer&>(child), world, color, out, backend);
    }
  }
}

}  // namespace reflash
