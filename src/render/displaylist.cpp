#include "render/displaylist.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <string>
#include <unordered_map>
#include <utility>

#include "render/sw/backend_sw.h"
#include "swf/action_tags.h"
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
  if (!place.filters.empty()) {
    object.setFilters(place.filters);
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
  if (place.has_ratio) {
    object.setRatio(static_cast<float>(place.ratio) / 65535.0f);
  }
}

}  // namespace

// --- CharacterDictionary ---------------------------------------------------

std::uint32_t CharacterDictionary::nextUniqueId() {
  static std::atomic<std::uint32_t> counter{1};
  return counter.fetch_add(1, std::memory_order_relaxed);
}

void CharacterDictionary::addShape(const swf::Shape& shape) {
  shapes_[shape.character_id] = shape;
}

void CharacterDictionary::addMorphShape(const swf::MorphShape& shape) {
  morph_shapes_[shape.character_id] = shape;
}

void CharacterDictionary::addSprite(swf::SpriteDefinition sprite) {
  const auto id = sprite.sprite_id;
  sprites_[id] = std::move(sprite);
}

const swf::Shape* CharacterDictionary::findShape(CharacterId id) const {
  const auto found = shapes_.find(id);
  return found != shapes_.end() ? &found->second : nullptr;
}

const swf::MorphShape* CharacterDictionary::findMorphShape(CharacterId id) const {
  const auto found = morph_shapes_.find(id);
  return found != morph_shapes_.end() ? &found->second : nullptr;
}

const swf::SpriteDefinition* CharacterDictionary::findSprite(CharacterId id) const {
  const auto found = sprites_.find(id);
  return found != sprites_.end() ? &found->second : nullptr;
}

void CharacterDictionary::addBitmap(swf::DecodedBitmap bitmap) {
  const auto id = bitmap.character_id;
  bitmaps_[id] = std::move(bitmap);
}

const Surface* CharacterDictionary::findBitmap(CharacterId id) const {
  const auto found = bitmaps_.find(id);
  return found != bitmaps_.end() ? &found->second.surface : nullptr;
}

void CharacterDictionary::addFont(swf::Font font) {
  const auto id = font.character_id;
  fonts_[id] = std::move(font);
}

void CharacterDictionary::addText(swf::TextDefinition text) {
  const auto id = text.character_id;
  texts_[id] = std::move(text);
}

void CharacterDictionary::addEditText(swf::EditTextDefinition edit) {
  const auto id = edit.character_id;
  edit_texts_[id] = std::move(edit);
}

void CharacterDictionary::mergeFontInfo(const swf::Font& info) {
  const auto found = fonts_.find(info.character_id);
  if (found == fonts_.end()) {
    return;
  }
  swf::Font& font = found->second;
  if (!info.name.empty()) {
    font.name = info.name;
  }
  font.bold = font.bold || info.bold;
  font.italic = font.italic || info.italic;
  font.ansi = font.ansi || info.ansi;
  font.shift_jis = font.shift_jis || info.shift_jis;
  if (!info.code_table.empty()) {
    font.code_table = info.code_table;
    font.wide_codes = info.wide_codes;
  }
}

const swf::Font* CharacterDictionary::findFont(CharacterId id) const {
  const auto found = fonts_.find(id);
  return found != fonts_.end() ? &found->second : nullptr;
}

const swf::TextDefinition* CharacterDictionary::findText(CharacterId id) const {
  const auto found = texts_.find(id);
  return found != texts_.end() ? &found->second : nullptr;
}

const swf::EditTextDefinition* CharacterDictionary::findEditText(CharacterId id) const {
  const auto found = edit_texts_.find(id);
  return found != edit_texts_.end() ? &found->second : nullptr;
}

void CharacterDictionary::addButton(swf::ButtonDefinition button) {
  buttons_.insert_or_assign(button.button_id, std::move(button));
}

const swf::ButtonDefinition* CharacterDictionary::findButton(CharacterId id) const {
  const auto found = buttons_.find(id);
  return found != buttons_.end() ? &found->second : nullptr;
}

void CharacterDictionary::addSound(swf::DefineSound sound) {
  sounds_.insert_or_assign(sound.sound_id, std::move(sound));
}

void CharacterDictionary::addButtonSound(swf::ButtonSoundTag sounds) {
  button_sounds_.insert_or_assign(sounds.button_id, std::move(sounds));
}

const swf::DefineSound* CharacterDictionary::findSound(CharacterId id) const {
  const auto found = sounds_.find(id);
  return found != sounds_.end() ? &found->second : nullptr;
}

const swf::ButtonSoundTag* CharacterDictionary::findButtonSound(CharacterId id) const {
  const auto found = button_sounds_.find(id);
  return found != button_sounds_.end() ? &found->second : nullptr;
}

const swf::DecodedBitmap* CharacterDictionary::findBitmapInfo(CharacterId id) const {
  const auto found = bitmaps_.find(id);
  return found != bitmaps_.end() ? &found->second : nullptr;
}

// --- DisplayObject ---------------------------------------------------------

namespace {

/// Live objects by address, each with the serial its instance was given. The
/// serial is what tells a walked object apart from a later allocation that
/// happens to land on the same address.
std::unordered_map<const DisplayObject*, std::uint64_t>& liveObjects() {
  static std::unordered_map<const DisplayObject*, std::uint64_t> live;
  return live;
}

std::uint64_t nextSerial() {
  static std::uint64_t next = 0;
  return ++next;
}

}  // namespace

bool isDisplayObjectAlive(const DisplayObject* object) {
  return object != nullptr && liveObjects().count(object) != 0;
}

bool isDisplayObjectAlive(const DisplayObject* object, std::uint64_t serial) {
  if (object == nullptr || serial == 0) {
    return false;
  }
  const auto found = liveObjects().find(object);
  return found != liveObjects().end() && found->second == serial;
}

DisplayObject::DisplayObject(CharacterId character_id) : character_id_(character_id) {
  serial_ = nextSerial();
  liveObjects().insert_or_assign(this, serial_);
}

DisplayObject::~DisplayObject() {
  liveObjects().erase(this);
}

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
  if (detach_hook_ != nullptr && *detach_hook_) {
    (*detach_hook_)(*owned);
  }
  owned->parent_ = nullptr;
  return owned;
}

std::unique_ptr<DisplayObject> DisplayObjectContainer::removeChildAtDepth(std::int32_t depth) {
  for (auto it = children_.begin(); it != children_.end(); ++it) {
    if ((*it)->depth() == depth) {
      auto owned = std::move(*it);
      children_.erase(it);
      if (detach_hook_ != nullptr && *detach_hook_) {
        (*detach_hook_)(*owned);
      }
      owned->parent_ = nullptr;
      return owned;
    }
  }
  return nullptr;
}

DisplayObject* DisplayObjectContainer::childAtDepth(std::int32_t depth) const {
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

void DisplayObjectContainer::sortChildren() {
  std::stable_sort(children_.begin(), children_.end(),
                   [](const std::unique_ptr<DisplayObject>& a,
                      const std::unique_ptr<DisplayObject>& b) {
                     return a->depth() < b->depth();
                   });
}

void DisplayObject::setFilters(std::vector<swf::Filter> filters) {
  if (filters_ == filters) {
    return;
  }
  filters_ = std::move(filters);
  ++filter_version_;
}

std::uint16_t DisplayObject::filterCacheKey() const noexcept {
  if (filter_cache_key_ == 0) {
    // 0xE000 sits above the text keys (0xC000) and the bitmap bridge (0x8000).
    static std::uint16_t next = 0xE000;
    filter_cache_key_ = next++;
  }
  return filter_cache_key_;
}

void DisplayObjectContainer::removeAllChildren() {
  for (auto& child : children_) {
    if (detach_hook_ != nullptr && *detach_hook_) {
      (*detach_hook_)(*child);
    }
    child->parent_ = nullptr;
  }
  children_.clear();
}

void DisplayObjectContainer::clearFreshFlags(std::uint64_t serial) {
  if (!isDisplayObjectAlive(this, serial)) {
    return;
  }
  for (const auto& child : children_) {
    child->clearFresh();
    if (child->isContainer()) {
      static_cast<DisplayObjectContainer&>(*child).clearFreshFlags(child->serial());
    }
  }
}

void DisplayObjectContainer::advanceChildren(std::uint64_t serial) {
  if (!isDisplayObjectAlive(this, serial)) {
    return;
  }
  // A child's script can rebuild the display list or destroy this container
  // (gotoAndPlay, removeMovieClip), so hold the children in a snapshot and
  // re-validate every entry before touching it. The serials keep a child that
  // was destroyed and whose address was reused out of the walk.
  const std::vector<std::pair<DisplayObject*, std::uint64_t>> snapshot = [this] {
    std::vector<std::pair<DisplayObject*, std::uint64_t>> pointers;
    pointers.reserve(children_.size());
    for (const auto& child : children_) {
      pointers.emplace_back(child.get(), child->serial());
    }
    return pointers;
  }();
  for (const auto& [child, child_serial] : snapshot) {
    if (!isDisplayObjectAlive(this, serial) || !isDisplayObjectAlive(child, child_serial)) {
      return;
    }
    if (child->parent() != this || !child->isContainer()) {
      continue;
    }
    // A clip placed during this tick starts on its own next tick.
    if (child->isFresh()) {
      child->clearFresh();
      continue;
    }
    child->advanceFrame();
  }
}

// --- ShapeObject -----------------------------------------------------------

ShapeObject::ShapeObject(CharacterId character_id, const swf::Shape* shape)
    : DisplayObject(character_id), shape_(shape) {}

ShapeObject::ShapeObject(CharacterId character_id, const swf::MorphShape* morph)
    : DisplayObject(character_id), morph_(morph) {}

swf::Rect ShapeObject::shapeBounds() const {
  if (morph_ != nullptr) {
    return swf::interpolateMorph(*morph_, ratio()).bounds;
  }
  return shape_ != nullptr ? shape_->bounds : swf::Rect{};
}

const RasterResult* ShapeObject::raster(float scale, const CharacterDictionary* bitmaps) const {
  if (shape_ == nullptr && morph_ == nullptr) {
    return nullptr;
  }
  const float morph_ratio = morph_ != nullptr ? ratio() : 0.0f;
  if (raster_.has_value() && raster_scale_ == scale && raster_ratio_ == morph_ratio) {
    return &*raster_;
  }
  RasterOptions options;
  options.scale = scale;
  options.background = kTransparent;
  if (bitmaps != nullptr) {
    options.bitmap_lookup = [bitmaps](std::uint16_t id) { return bitmaps->findBitmap(id); };
  }
  // Morph outlines slide with the placement ratio, so the geometry is rebuilt
  // per ratio and cached alongside the scale.
  const swf::Shape morphed =
      morph_ != nullptr ? swf::interpolateMorph(*morph_, morph_ratio) : swf::Shape{};
  auto result = rasterizeShape(morph_ != nullptr ? morphed : *shape_, options);
  if (!result) {
    raster_.reset();
    raster_scale_ = 0.0f;
    raster_ratio_ = -1.0f;
    return nullptr;
  }
  raster_ = std::move(*result);
  raster_scale_ = scale;
  raster_ratio_ = morph_ratio;
  return &*raster_;
}

// --- BitmapObject ----------------------------------------------------------

BitmapObject::BitmapObject(CharacterId character_id, const Surface* bitmap,
                           std::uint16_t cache_key)
    : DisplayObject(character_id), bitmap_(bitmap), cache_key_(cache_key) {}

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
      labels_(labels) {
  setDictionary(&dictionary);
}

MovieClipObject::MovieClipObject(CharacterId character_id, const CharacterDictionary& dictionary,
                                 const swf::SpriteDefinition& definition)
    : DisplayObjectContainer(character_id),
      dictionary_(&dictionary),
      frames_(&definition.frames),
      total_frames_(std::max<std::uint16_t>(1, definition.frame_count)),
      labels_(&definition.frame_labels) {
  setDictionary(&dictionary);
}

std::optional<std::uint16_t> MovieClipObject::frameForLabel(std::string_view label) const {
  if (labels_ == nullptr) {
    return std::nullopt;
  }
  for (const auto& [name, frame] : *labels_) {
    if (name == label) {
      return frame;
    }
  }
  // Authoring tools let labels be referenced with different casing than they
  // were defined with (`stageIn` for `stagein`), and the movies rely on it.
  const auto equals_ignoring_case = [](std::string_view left, std::string_view right) {
    return left.size() == right.size() &&
           std::equal(left.begin(), left.end(), right.begin(), [](char a, char b) {
             return std::tolower(static_cast<unsigned char>(a)) ==
                    std::tolower(static_cast<unsigned char>(b));
           });
  };
  for (const auto& [name, frame] : *labels_) {
    if (equals_ignoring_case(name, label)) {
      return frame;
    }
  }
  return std::nullopt;
}

bool MovieClipObject::gotoAndStop(std::uint16_t frame) {
  if (frame == 0 || frame > total_frames_) {
    return false;
  }
  // Staying on the current frame only changes the play state: re-entering it
  // would replay the timeline and recreate every child it placed.
  if (frame == current_frame_) {
    playing_ = false;
    return true;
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
  if (frame == current_frame_) {
    playing_ = true;
    return true;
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
  const std::uint64_t instance = serial();
  enterFrameState(frame);
  if (!isDisplayObjectAlive(this, instance)) {
    return;
  }
  // Frame scripts run after the frame's display list changes are applied.
  dispatchFrameActions();
}

void MovieClipObject::enterFrameState(std::uint16_t frame) {
  first_frame_pending_ = false;
  current_frame_ = std::max<std::uint16_t>(1, frame);
  loaded_frames_ = std::max(loaded_frames_, current_frame_);
  if (frames_ == nullptr) {
    return;
  }
  const auto index = static_cast<std::size_t>(current_frame_ - 1);
  if (index < frames_->size()) {
    applyOps((*frames_)[index]);
  }
  applied_frame_ = current_frame_;
}

void MovieClipObject::dispatchFrameActions() {
  if (frames_ == nullptr || frame_script_ == nullptr || current_frame_ == 0 ||
      first_frame_pending_ || applied_frame_ != current_frame_) {
    return;
  }
  const auto index = static_cast<std::size_t>(current_frame_ - 1);
  if (index >= frames_->size() || actions_frame_ == current_frame_) {
    return;
  }
  actions_frame_ = current_frame_;
  if (std::getenv("REFLASH_TRACE_PLAY") != nullptr) {
    std::fprintf(stderr, "[actions] %s frame=%u\n", name_.c_str(),
                 static_cast<unsigned>(current_frame_));
  }
  frame_script_->onFrameActions(*this, (*frames_)[index]);
}

void MovieClipObject::addFrameListener(DisplayObject* object) {
  if (object == nullptr) {
    return;
  }
  if (std::find(frame_listeners_.begin(), frame_listeners_.end(), object) ==
      frame_listeners_.end()) {
    frame_listeners_.push_back(object);
  }
}

void MovieClipObject::removeFrameListener(DisplayObject* object) {
  frame_listeners_.erase(std::remove(frame_listeners_.begin(), frame_listeners_.end(), object),
                         frame_listeners_.end());
}

const swf::TimelineFrame* MovieClipObject::frameAt(std::uint16_t frame) const {
  if (frames_ == nullptr || frame == 0) {
    return nullptr;
  }
  const auto index = static_cast<std::size_t>(frame - 1);
  return index < frames_->size() ? &(*frames_)[index] : nullptr;
}

void MovieClipObject::step(int delta) {
  if (total_frames_ == 0) {
    return;
  }
  const int last = static_cast<int>(total_frames_);
  int next = static_cast<int>(current_frame_) + delta;
  while (next > last) {
    next -= last;
  }
  while (next < 1) {
    next += last;
  }
  enterFrame(static_cast<std::uint16_t>(next));
}

void MovieClipObject::advanceFrame() {
  const std::uint64_t instance = serial();
  if (first_frame_pending_) {
    // The deferred frame 1 runs now, after the creating script finished.
    enterFrame(1);
    return;
  }
  if (!seeking_ && pending_seek_) {
    // A frame action's goto that was held back so a self-referencing frame
    // advances instead of recursing.
    const auto target = *pending_seek_;
    const bool play = pending_play_;
    pending_seek_.reset();
    seekTo(target, play);
    return;
  }
  if (playing_ && frames_ != nullptr && !frames_->empty()) {
    const bool wraps = current_frame_ >= total_frames_;
    const auto next = wraps ? std::uint16_t{1}
                            : static_cast<std::uint16_t>(current_frame_ + 1);
    // A one-frame timeline stays on frame 1; re-entering it would re-run its
    // actions every tick.
    if (next != current_frame_) {
      if (wraps) {
        // Playback past the last frame restarts at frame 1 with the display list
        // rebuilt, so objects placed only in later frames disappear.
        seekTo(1, playing_);
      } else {
        enterFrame(next);
      }
      if (!isDisplayObjectAlive(this, instance)) {
        return;
      }
    }
  }
  if (frame_script_ != nullptr) {
    frame_script_->onEnterFrameTick(*this);
    if (!isDisplayObjectAlive(this, instance)) {
      return;
    }
  }
  advanceChildren(instance);
}

void MovieClipObject::rebuild() {
  if (std::getenv("REFLASH_TRACE_PLAY") != nullptr) {
    std::fprintf(stderr, "[rebuild] %s frame=%u\n", name_.c_str(),
                 static_cast<unsigned>(current_frame_));
  }
  const std::uint16_t frame = current_frame_ == 0 ? std::uint16_t{1} : current_frame_;
  const bool play = playing_;
  const std::uint64_t instance = serial();
  resetTimeline();
  playing_ = play;
  enterFrame(frame);
  clearFreshFlags(instance);
}

void MovieClipObject::adoptTimeline(const CharacterDictionary& dictionary,
                                    const std::vector<swf::TimelineFrame>* frames,
                                    std::uint16_t total_frames,
                                    const std::vector<std::pair<std::string, std::uint16_t>>* labels) {
  removeAllChildren();
  frame_listeners_.clear();
  dictionary_ = &dictionary;
  frames_ = frames;
  total_frames_ = std::max<std::uint16_t>(1, total_frames);
  labels_ = labels;
  current_frame_ = 0;
  actions_frame_ = 0;
  applied_frame_ = 0;
  loaded_frames_ = 1;
  playing_ = true;
  setDictionary(&dictionary);
  // Entering frame 1 applies its display list and runs its scripts, which is
  // what "the loaded movie is initialised" means to onLoadInit listeners.
  const std::uint64_t instance = serial();
  enterFrame(1);
  clearFreshFlags(instance);
}

void MovieClipObject::unloadTimeline() {
  removeAllChildren();
  frame_listeners_.clear();
  frames_ = nullptr;
  total_frames_ = 1;
  labels_ = nullptr;
  current_frame_ = 1;
  applied_frame_ = 0;
  loaded_frames_ = 1;
  playing_ = false;
}

void MovieClipObject::seekTo(std::uint16_t frame, bool play_after) {
  const auto target = std::clamp<std::uint16_t>(frame, 1, total_frames_);
  if (seeking_) {
    // A frame action asked for another goto while the timeline was replaying;
    // queue it so the stack cannot grow without bound.
    pending_seek_ = target;
    pending_play_ = play_after;
    return;
  }
  seeking_ = true;
  replayTo(target, play_after);
  if (pending_seek_) {
    const auto next = *pending_seek_;
    const bool play = pending_play_;
    pending_seek_.reset();
    // A goto back to the frame just entered is what a self-referencing frame
    // does; replaying it here would loop forever, so it waits for the next tick.
    if (next != current_frame_ || play != playing_) {
      replayTo(next, play);
    }
  }
  seeking_ = false;
}

void MovieClipObject::dropDepthsNotHeldAt(std::uint16_t target) {
  if (frames_ == nullptr) {
    return;
  }
  // Control tags are deltas, so the depths a frame holds are only known by
  // replaying the timeline up to it.
  std::vector<std::pair<std::int32_t, CharacterId>> held;
  const auto find_held = [&held](std::int32_t depth) {
    return std::find_if(held.begin(), held.end(),
                        [depth](const auto& entry) { return entry.first == depth; });
  };
  for (std::uint16_t f = 1; f <= target; ++f) {
    const auto* frame = frameAt(f);
    if (frame == nullptr) {
      break;
    }
    for (const auto& op : frame->ops) {
      if (op.kind == swf::ControlOpKind::Place && op.place.has_character) {
        const auto found = find_held(op.place.depth);
        if (found == held.end()) {
          held.emplace_back(op.place.depth, op.place.character_id);
        } else {
          found->second = op.place.character_id;
        }
      } else if (op.kind == swf::ControlOpKind::Remove) {
        const auto found = find_held(op.remove.depth);
        if (found != held.end()) {
          held.erase(found);
        }
      }
    }
  }
  std::vector<std::int32_t> doomed;
  for (const auto& child : children()) {
    if (child == nullptr) {
      continue;
    }
    const auto found = find_held(child->depth());
    if (found == held.end() || found->second != child->characterId()) {
      doomed.push_back(child->depth());
    }
  }
  for (const std::int32_t depth : doomed) {
    (void)removeChildAtDepth(depth);
  }
}

void MovieClipObject::replayTo(std::uint16_t target, bool play_after) {
  const std::uint64_t instance = serial();
  const std::uint16_t from = current_frame_;
  if (from == 0 || target < from) {
    // A goto re-enters the timeline at `target`, so the display list must match
    // what the timeline holds there: depths whose placement ended before it are
    // dropped (a clear-animation overlay cannot linger over the next scene) and
    // a re-entered sprite is created fresh, running its frame 1 again. A place
    // record naming the same character at the same depth keeps its instance, so
    // a looping timeline still preserves variables and handlers.
    dropDepthsNotHeldAt(target);
    current_frame_ = 0;
    actions_frame_ = 0;
    for (std::uint16_t f = 1; f < target; ++f) {
      enterFrameState(f);
      if (!isDisplayObjectAlive(this, instance)) {
        return;
      }
    }
  } else {
    // Playing into the next frame only applies that frame's control tags.
    for (std::uint16_t f = static_cast<std::uint16_t>(from + 1); f < target; ++f) {
      enterFrameState(f);
      if (!isDisplayObjectAlive(this, instance)) {
        return;
      }
    }
  }
  playing_ = true;
  enterFrame(target);
  if (isDisplayObjectAlive(this, instance) && playing_) {
    playing_ = play_after;
  }
  // Objects created while seeking are on screen already; the next tick moves them.
  clearFreshFlags(instance);
}

void MovieClipObject::resetTimeline() {
  removeAllChildren();
  current_frame_ = 0;
  actions_frame_ = 0;
  applied_frame_ = 0;
}

void MovieClipObject::applyOps(const swf::TimelineFrame& ops) {
  // A placement's onClipEvent(load) can remove the clip it was placed in, so
  // every later op has to re-check that this instance still exists.
  const std::uint64_t instance = serial();
  for (const auto& op : ops.ops) {
    if (!isDisplayObjectAlive(this, instance)) {
      return;
    }
    switch (op.kind) {
      case swf::ControlOpKind::Remove:
        applyRemove(op.remove);
        break;
      case swf::ControlOpKind::StartSound:
        // Sounds are started by the AVM1 runtime, which owns the mixer.
        break;
      case swf::ControlOpKind::Place:
        applyPlace(op.place);
        break;
    }
  }
}

void MovieClipObject::applyRemove(const swf::RemoveObjectTag& remove) {
  // RemoveObject's character id is informational; the depth identifies the slot.
  (void)removeChildAtDepth(remove.depth);
}

// --- buttons ---------------------------------------------------------------

namespace {

/// Bounds of a character in twips, for hit testing; empty when unknown.
swf::Rect characterBounds(const CharacterDictionary& dictionary, CharacterId id) {
  if (const auto* shape = dictionary.findShape(id)) {
    return shape->bounds;
  }
  if (const auto* morph = dictionary.findMorphShape(id)) {
    return morph->bounds;
  }
  if (const auto* sprite = dictionary.findSprite(id)) {
    // A sprite's bounds are not tracked yet; treat it as covering its stage.
    (void)sprite;
  }
  return swf::Rect{};
}

bool rectContains(const swf::Rect& rect, Vec2 point_px) {
  const float xmin = static_cast<float>(rect.xmin) * kTwipsToPixels;
  const float xmax = static_cast<float>(rect.xmax) * kTwipsToPixels;
  const float ymin = static_cast<float>(rect.ymin) * kTwipsToPixels;
  const float ymax = static_cast<float>(rect.ymax) * kTwipsToPixels;
  return point_px.x >= xmin && point_px.x <= xmax && point_px.y >= ymin &&
         point_px.y <= ymax;
}

}  // namespace

bool hitTestContent(const DisplayObject& object, const Mat2D& parent_world, Vec2 point) {
  if (!object.visible()) {
    return false;
  }
  const Mat2D world = parent_world * object.transform();
  if (!world.isFinite()) {
    return false;
  }
  if (object.isShape()) {
    const auto* dictionary = object.dictionary();
    if (dictionary == nullptr) {
      return false;
    }
    const auto* shape = dictionary->findShape(object.characterId());
    if (shape == nullptr) {
      return false;
    }
    const auto inverse = world.inverse();
    return inverse && rectContains(shape->bounds, inverse->apply(point));
  }
  if (object.isButton()) {
    const auto inverse = world.inverse();
    return inverse && static_cast<const ButtonObject&>(object).hitTest(inverse->apply(point));
  }
  if (object.isContainer()) {
    const auto& children = static_cast<const DisplayObjectContainer&>(object).children();
    for (auto it = children.rbegin(); it != children.rend(); ++it) {
      if (hitTestContent(**it, world, point)) {
        return true;
      }
    }
  }
  return false;
}

ButtonObject::ButtonObject(CharacterId character_id, const swf::ButtonDefinition* definition,
                           const CharacterDictionary& dictionary)
    : DisplayObjectContainer(character_id), definition_(definition), dictionary_(&dictionary) {
  rebuildForState();
}

std::vector<const swf::ButtonRecord*> ButtonObject::recordsWithState(std::uint8_t mask) const {
  std::vector<const swf::ButtonRecord*> records;
  if (definition_ == nullptr) {
    return records;
  }
  for (const auto& record : definition_->records) {
    if ((record.states & mask) != 0) {
      records.push_back(&record);
    }
  }
  return records;
}

void ButtonObject::rebuildForState() {
  removeAllChildren();
  if (definition_ == nullptr || dictionary_ == nullptr) {
    return;
  }
  const std::uint8_t mask = state_ == State::Down   ? swf::ButtonStateDown
                            : state_ == State::Over ? swf::ButtonStateOver
                                                    : swf::ButtonStateUp;
  for (const auto* record : recordsWithState(mask)) {
    std::unique_ptr<DisplayObject> child;
    if (const auto* shape = dictionary_->findShape(record->character_id)) {
      child = std::make_unique<ShapeObject>(record->character_id, shape);
    } else if (const auto* sprite = dictionary_->findSprite(record->character_id)) {
      child = std::make_unique<MovieClipObject>(record->character_id, *dictionary_, *sprite);
    } else if (const auto* text = dictionary_->findText(record->character_id)) {
      child = std::make_unique<TextObject>(record->character_id, text);
    }
    if (child == nullptr) {
      continue;
    }
    child->setDepth(record->depth);
    child->setTransform(matrixToMat2D(record->matrix));
    if (record->has_cxform) {
      child->setColorTransform(cxformToColorTransform(record->cxform));
    }
    addChild(std::move(child));
  }
  clearFreshFlags(serial());
}

void ButtonObject::setState(State state) {
  if (state == state_) {
    return;
  }
  state_ = state;
  rebuildForState();
}

bool ButtonObject::hitTest(Vec2 point) const {
  if (definition_ == nullptr) {
    return false;
  }
  // The hit-test state wins when present; otherwise the up state defines the
  // clickable area, which is what Flash does for buttons without one.
  const auto candidates = recordsWithState(swf::ButtonStateHitTest);
  const auto& records = candidates.empty() ? recordsWithState(swf::ButtonStateUp) : candidates;
  for (const auto* record : records) {
    const swf::Rect bounds = characterBounds(*dictionary_, record->character_id);
    const Mat2D local = matrixToMat2D(record->matrix);
    const auto inverse = local.inverse();
    if (!inverse) {
      continue;
    }
    const Vec2 in_record = inverse->apply(point);
    if (rectContains(bounds, in_record)) {
      return true;
    }
  }
  return false;
}

// --- text objects ----------------------------------------------------------

namespace {

/// Synthetic texture keys for text objects: above the bitmap bridge's 0x8000
/// range and below 0xFFFF, so a movie never collides with them.
constexpr std::uint16_t kFirstTextCacheKey = 0xC000;
std::uint16_t nextTextCacheKey() {
  static std::uint16_t next = kFirstTextCacheKey;
  return next++;
}

FontLookup fontLookup(const CharacterDictionary& characters) {
  return [&characters](std::uint16_t font_id) { return characters.findFont(font_id); };
}

}  // namespace

const TextRenderResult* TextDisplayObject::textRender(float scale,
                                                      const CharacterDictionary& characters) const {
  if (!rendered_ || rendered_scale_ != scale) {
    rendered_ = renderText(scale, characters);
    rendered_scale_ = scale;
  }
  return rendered_ ? &*rendered_ : nullptr;
}

TextObject::TextObject(CharacterId character_id, const swf::TextDefinition* text,
                       std::uint16_t cache_key)
    : TextDisplayObject(character_id), text_(text) {
  setCacheKey(cache_key != 0 ? cache_key : nextTextCacheKey());
}

std::optional<TextRenderResult> TextObject::renderText(
    float scale, const CharacterDictionary& characters) const {
  if (text_ == nullptr) {
    return std::nullopt;
  }
  TextRenderOptions options;
  options.scale = scale;
  return reflash::renderText(*text_, fontLookup(characters), options);
}

EditTextObject::EditTextObject(CharacterId character_id, swf::EditTextDefinition definition,
                               std::uint16_t cache_key)
    : TextDisplayObject(character_id), definition_(std::move(definition)) {
  setCacheKey(cache_key != 0 ? cache_key : nextTextCacheKey());
  text_ = definition_.initial_text;
  border_ = definition_.border;
}

void EditTextObject::setText(std::string text) {
  if (text == text_) {
    return;
  }
  text_ = std::move(text);
  markDirty();
}

void EditTextObject::setTextColor(Rgba8 color) {
  definition_.text_color = swf::Rgba{color.r, color.g, color.b, color.a};
  definition_.has_text_color = true;
  markDirty();
}

void EditTextObject::setTextHeight(std::uint16_t height) {
  if (height == definition_.font_height) {
    return;
  }
  definition_.font_height = height;
  markDirty();
}

void EditTextObject::setWordWrap(bool word_wrap) {
  definition_.word_wrap = word_wrap;
  markDirty();
}

void EditTextObject::setMultiline(bool multiline) {
  definition_.multiline = multiline;
  markDirty();
}

void EditTextObject::setBorder(bool border) {
  border_ = border;
  markDirty();
}

void EditTextObject::setBorderColor(Rgba8 color) {
  border_color_ = color;
  markDirty();
}

void EditTextObject::setBackground(bool background) {
  background_ = background;
  markDirty();
}

void EditTextObject::setBackgroundColor(Rgba8 color) {
  background_color_ = color;
  markDirty();
}

void EditTextObject::setAlign(swf::TextAlign align) {
  definition_.align = align;
  markDirty();
}

void EditTextObject::setFontId(std::uint16_t font_id) {
  definition_.font_id = font_id;
  definition_.has_font = true;
  markDirty();
}

void EditTextObject::setUseOutlines(bool use_outlines) {
  definition_.use_outlines = use_outlines;
  markDirty();
}

void EditTextObject::setSize(float width_px, float height_px) {
  if (!(width_px > 0.0f) || !(height_px > 0.0f)) {
    return;
  }
  const auto to_twips = [](float pixels) {
    return static_cast<std::int32_t>(std::lround(static_cast<double>(pixels) * swf::kTwipsPerPixel));
  };
  definition_.bounds = swf::Rect{0, to_twips(width_px), 0, to_twips(height_px)};
  markDirty();
}

std::int32_t EditTextObject::measuredTextWidth(const CharacterDictionary& characters) const {
  return reflash::measureEditText(definition_, text_, fontLookup(characters));
}

std::optional<TextRenderResult> EditTextObject::renderText(
    float scale, const CharacterDictionary& characters) const {
  TextRenderOptions options;
  options.scale = scale;
  auto rendered = reflash::renderEditText(definition_, text_, fontLookup(characters), options);
  if (!rendered) {
    return rendered;
  }

  // Background and border live in the field's box, which is exactly the
  // surface renderEditText produced.
  Surface& surface = rendered->surface;
  if (background_) {
    surface.clear(background_color_);
  }
  if (border_) {
    const Rgba8 colour = border_color_;
    for (int x = 0; x < surface.width(); ++x) {
      surface.blendPixel(x, 0, colour);
      surface.blendPixel(x, surface.height() - 1, colour);
    }
    for (int y = 0; y < surface.height(); ++y) {
      surface.blendPixel(0, y, colour);
      surface.blendPixel(surface.width() - 1, y, colour);
    }
  }
  return rendered;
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
    clip->detach_hook_ = detach_hook_;
    // Frame 1 runs once the clip is attached: its scripts read `_parent`.
    created = std::move(clip);
  } else if (const auto* shape = dictionary_->findShape(character_id)) {
    created = std::make_unique<ShapeObject>(character_id, shape);
  } else if (const auto* morph = dictionary_->findMorphShape(character_id)) {
    created = std::make_unique<ShapeObject>(character_id, morph);
  } else if (const auto* bitmap = dictionary_->findBitmap(character_id)) {
    created = std::make_unique<BitmapObject>(character_id, bitmap);
  } else if (const auto* text = dictionary_->findText(character_id)) {
    created = std::make_unique<TextObject>(character_id, text);
  } else if (const auto* edit = dictionary_->findEditText(character_id)) {
    created = std::make_unique<EditTextObject>(character_id, *edit);
  } else if (const auto* button = dictionary_->findButton(character_id)) {
    created = std::make_unique<ButtonObject>(character_id, button, *dictionary_);
  } else {
    // Buttons, video and sounds are not modelled yet.
    return nullptr;
  }

  created->setDepth(place.depth);
  created->setDictionary(dictionary_);
  applyPlaceFields(*created, place);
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
    DisplayObject* attached = addChild(std::move(created));
    // Hooks and frame 1 run once the clip is on the display list: both resolve
    // `_parent` and `_root` through it.
    if (hook_ != nullptr && *hook_) {
      (*hook_)(*attached, place);
      if (!isDisplayObjectAlive(attached)) {
        return;
      }
    }
    if (attached->isMovieClip()) {
      static_cast<MovieClipObject*>(attached)->enterFrame(1);
    }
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
                                                    float frame_rate, std::uint8_t swf_version,
                                                    swf::Diagnostic* diagnostic) {
  MovieDefinition movie;
  movie.frame_size = frame_size;
  movie.frame_rate = frame_rate;

  std::vector<swf::TimelineFrame> frames;
  swf::TimelineFrame current;

  // Bitmap payloads are decoded after the walk so a JPEGTables tag is honoured
  // even when it appears after the DefineBits that use it.
  struct PendingBitmap {
    swf::TagCode code{swf::TagCode::DefineBits};
    std::vector<std::uint8_t> payload;
  };
  std::vector<PendingBitmap> pending_bitmaps;
  std::vector<std::uint8_t> jpeg_tables;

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
        // One unreadable character must not sink the whole movie: record it and
        // keep walking, the way Flash tolerates unsupported content.
        swf::Diagnostic shape_diagnostic;
        auto shape = swf::parseShape(payload, tag->code, &shape_diagnostic);
        if (!shape) {
          movie.skipped_characters.push_back(std::move(shape_diagnostic));
          break;
        }
        movie.characters.addShape(*shape);
        break;
      }
      case swf::TagCode::DefineMorphShape:
      case swf::TagCode::DefineMorphShape2: {
        swf::Diagnostic morph_diagnostic;
        auto morph = swf::parseMorphShape(payload, tag->code, &morph_diagnostic);
        if (!morph) {
          movie.skipped_characters.push_back(std::move(morph_diagnostic));
          break;
        }
        movie.characters.addMorphShape(*morph);
        break;
      }
      case swf::TagCode::JPEGTables: {
        auto tables = swf::parseJpegTables(payload);
        if (tables) {
          jpeg_tables = std::move(*tables);
        } else {
          movie.skipped_characters.push_back(
              swf::Diagnostic{"JPEGTables could not be read", 0});
        }
        break;
      }
      case swf::TagCode::DefineBits:
      case swf::TagCode::DefineBitsJPEG2:
      case swf::TagCode::DefineBitsJPEG3:
      case swf::TagCode::DefineBitsJPEG4:
      case swf::TagCode::DefineBitsLossless:
      case swf::TagCode::DefineBitsLossless2:
        pending_bitmaps.push_back(PendingBitmap{tag->code,
                                                std::vector<std::uint8_t>(payload.begin(),
                                                                          payload.end())});
        break;
      case swf::TagCode::DefineFont:
      case swf::TagCode::DefineFont2:
      case swf::TagCode::DefineFont3: {
        swf::Diagnostic font_diagnostic;
        auto font = swf::parseDefineFont(tag->code, payload, &font_diagnostic);
        if (!font) {
          movie.skipped_characters.push_back(std::move(font_diagnostic));
          break;
        }
        movie.characters.addFont(std::move(*font));
        break;
      }
      case swf::TagCode::DefineFontInfo:
      case swf::TagCode::DefineFontInfo2: {
        swf::Diagnostic info_diagnostic;
        auto info = swf::parseDefineFontInfo(tag->code, payload, &info_diagnostic);
        if (!info) {
          movie.skipped_characters.push_back(std::move(info_diagnostic));
          break;
        }
        movie.characters.mergeFontInfo(*info);
        break;
      }
      case swf::TagCode::DefineText:
      case swf::TagCode::DefineText2: {
        swf::Diagnostic text_diagnostic;
        auto text = swf::parseDefineText(tag->code, payload, &text_diagnostic);
        if (!text) {
          movie.skipped_characters.push_back(std::move(text_diagnostic));
          break;
        }
        movie.characters.addText(std::move(*text));
        break;
      }
      case swf::TagCode::DefineEditText: {
        swf::Diagnostic edit_diagnostic;
        auto edit = swf::parseDefineEditText(payload, &edit_diagnostic);
        if (!edit) {
          movie.skipped_characters.push_back(std::move(edit_diagnostic));
          break;
        }
        movie.characters.addEditText(std::move(*edit));
        break;
      }
      case swf::TagCode::DefineButton:
      case swf::TagCode::DefineButton2: {
        swf::Diagnostic button_diagnostic;
        auto button = tag->code == swf::TagCode::DefineButton
                          ? swf::parseDefineButton(payload, &button_diagnostic)
                          : swf::parseDefineButton2(payload, &button_diagnostic);
        if (!button) {
          movie.skipped_characters.push_back(std::move(button_diagnostic));
          break;
        }
        movie.characters.addButton(std::move(*button));
        break;
      }
      case swf::TagCode::DefineSound: {
        swf::Diagnostic sound_diagnostic;
        auto sound = swf::parseDefineSound(payload, &sound_diagnostic);
        if (!sound) {
          movie.skipped_characters.push_back(std::move(sound_diagnostic));
          break;
        }
        movie.characters.addSound(std::move(*sound));
        break;
      }
      case swf::TagCode::DefineButtonSound: {
        swf::Diagnostic button_sound_diagnostic;
        auto sounds = swf::parseDefineButtonSound(payload, &button_sound_diagnostic);
        if (!sounds) {
          movie.skipped_characters.push_back(std::move(button_sound_diagnostic));
          break;
        }
        movie.characters.addButtonSound(std::move(*sounds));
        break;
      }
      case swf::TagCode::SoundStreamHead:
      case swf::TagCode::SoundStreamHead2: {
        swf::Diagnostic head_diagnostic;
        auto head = swf::parseSoundStreamHead(tag->code, payload, &head_diagnostic);
        if (!head) {
          movie.skipped_characters.push_back(std::move(head_diagnostic));
          break;
        }
        movie.stream_head = std::move(*head);
        break;
      }
      case swf::TagCode::SoundStreamBlock: {
        current.stream_block = swf::parseSoundStreamBlock(payload);
        break;
      }
      case swf::TagCode::StartSound: {
        swf::Diagnostic start_diagnostic;
        auto start = swf::parseStartSound(payload, &start_diagnostic);
        if (!start) {
          movie.skipped_characters.push_back(std::move(start_diagnostic));
          break;
        }
        swf::ControlOp op;
        op.kind = swf::ControlOpKind::StartSound;
        op.start_sound = std::move(*start);
        current.ops.push_back(std::move(op));
        break;
      }
      case swf::TagCode::StartSound2: {
        // StartSound2 addresses a sound by class name; without an AS3 class
        // registry the clip cannot be resolved, so record and skip it.
        movie.skipped_characters.push_back(
            swf::Diagnostic{"StartSound2 is not supported", 0});
        break;
      }
      case swf::TagCode::DefineSprite: {
        swf::Diagnostic sprite_diagnostic;
        auto sprite = swf::parseDefineSprite(payload, swf_version, &sprite_diagnostic);
        if (!sprite) {
          movie.skipped_characters.push_back(std::move(sprite_diagnostic));
          break;
        }
        movie.characters.addSprite(std::move(*sprite));
        break;
      }
      case swf::TagCode::PlaceObject:
      case swf::TagCode::PlaceObject2:
      case swf::TagCode::PlaceObject3: {
        auto place = swf::parsePlaceObject(tag->code, payload, swf_version, diagnostic);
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
      case swf::TagCode::DoAction:
        current.actions.emplace_back(payload.begin(), payload.end());
        break;
      case swf::TagCode::DoInitAction:
        // UI16 character id, then the action block for that character.
        if (payload.size() > 2) {
          movie.init_actions.emplace_back(payload.begin() + 2, payload.end());
        }
        break;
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

  for (const auto& pending : pending_bitmaps) {
    swf::Diagnostic bitmap_diagnostic;
    auto bitmap = swf::parseBitmapTag(pending.code, pending.payload, jpeg_tables,
                                      &bitmap_diagnostic);
    if (!bitmap) {
      movie.skipped_characters.push_back(std::move(bitmap_diagnostic));
      continue;
    }
    movie.characters.addBitmap(std::move(*bitmap));
  }
  return movie;
}

std::optional<MovieDefinition> buildMovieDefinition(const swf::Reader& reader,
                                                    swf::Diagnostic* diagnostic) {
  const auto& header = reader.header();
  return buildMovieDefinition(reader.tagStream(), header.frame_size, header.frame_count,
                              header.frame_rate, header.version, diagnostic);
}

// --- Stage -----------------------------------------------------------------

Stage::Stage(const MovieDefinition& movie)
    : movie_(&movie),
      root_(movie.characters, &movie.frames, movie.frame_count, &movie.frame_labels),
      surface_(std::max(1, static_cast<int>(std::lround(movie.frame_size.widthPx()))),
               std::max(1, static_cast<int>(std::lround(movie.frame_size.heightPx()))),
               movie.background),
      movie_width_(std::max(1, static_cast<int>(std::lround(movie.frame_size.widthPx())))),
      movie_height_(std::max(1, static_cast<int>(std::lround(movie.frame_size.heightPx())))),
      background_(movie.background) {
  root_.setPlaceHook(&place_hook_);
  root_.setDetachHook(&detach_hook_);
  root_.enterFrame(1);
  // Frame 1 is the initial state, not a tick: children start advancing at once.
  root_.clearFreshFlags(root_.serial());
}

void Stage::setScale(float scale) {
  if (scale == scale_) {
    return;
  }
  scale_ = scale;
  // Rasters are re-made at the new scale; the old textures are released later.
  textures_.clear();
}

void Stage::setPixelScale(float scale) {
  if (!(scale > 0.0f)) {
    return;
  }
  setScale(scale);
  const int width =
      std::max(1, static_cast<int>(std::lround(static_cast<float>(movie_width_) * scale)));
  const int height =
      std::max(1, static_cast<int>(std::lround(static_cast<float>(movie_height_) * scale)));
  if (width == surface_.width() && height == surface_.height()) {
    return;
  }
  surface_ = Surface{width, height, background_};
  textures_.clear();
}


TextureHandle TextureCache::texture(std::uint32_t key, const Surface& surface, Backend& backend,
                                   std::uint32_t version) {
  Entry& entry = handles_[key];
  if (entry.handle != kNoTexture && entry.version == version) {
    return entry.handle;
  }
  if (entry.handle != kNoTexture) {
    // Mutable pixels changed underneath us: drop the stale upload.
    backend.releaseTexture(entry.handle);
    entry.handle = kNoTexture;
  }
  entry.handle = backend.createTexture(surface);
  entry.version = version;
  if (entry.handle != kNoTexture) {
    all_.push_back(entry.handle);
  }
  return entry.handle;
}

void TextureCache::release(Backend& backend) {
  for (const TextureHandle handle : all_) {
    if (handle != kNoTexture) {
      backend.releaseTexture(handle);
    }
  }
  all_.clear();
  handles_.clear();
}

namespace {

/// Axis-aligned rectangle in stage pixels.
struct BoundsRect {
  float x0{0.0f};
  float y0{0.0f};
  float x1{0.0f};
  float y1{0.0f};

  bool empty() const noexcept { return x1 <= x0 || y1 <= y0; }
};

BoundsRect transformBounds(const BoundsRect& rect, const Mat2D& matrix) {
  const Vec2 corners[4] = {matrix.apply(Vec2{rect.x0, rect.y0}), matrix.apply(Vec2{rect.x1, rect.y0}),
                           matrix.apply(Vec2{rect.x0, rect.y1}), matrix.apply(Vec2{rect.x1, rect.y1})};
  BoundsRect out{corners[0].x, corners[0].y, corners[0].x, corners[0].y};
  for (const Vec2& corner : corners) {
    out.x0 = std::min(out.x0, corner.x);
    out.y0 = std::min(out.y0, corner.y);
    out.x1 = std::max(out.x1, corner.x);
    out.y1 = std::max(out.y1, corner.y);
  }
  return out;
}

/// Bounds of `object` in its own pixel space, or nullopt for geometry this
/// cannot measure, in which case callers fall back to a stage-sized surface.
std::optional<BoundsRect> localPixelBounds(const DisplayObject& object,
                                           const CharacterDictionary& characters, float scale) {
  const CharacterDictionary& dict = object.dictionary() != nullptr ? *object.dictionary() : characters;
  if (object.isShape()) {
    const auto& shape_object = static_cast<const ShapeObject&>(object);
    const swf::Rect bounds = shape_object.shapeBounds();
    if (dict.findShape(object.characterId()) == nullptr &&
        dict.findMorphShape(object.characterId()) == nullptr) {
      return std::nullopt;
    }
    return BoundsRect{static_cast<float>(bounds.xmin) * kTwipsToPixels,
                      static_cast<float>(bounds.ymin) * kTwipsToPixels,
                      static_cast<float>(bounds.xmax) * kTwipsToPixels,
                      static_cast<float>(bounds.ymax) * kTwipsToPixels};
  }
  if (object.isBitmap()) {
    const Surface* bitmap = static_cast<const BitmapObject&>(object).bitmap();
    if (bitmap == nullptr) {
      return std::nullopt;
    }
    return BoundsRect{0.0f, 0.0f, static_cast<float>(bitmap->width()),
                      static_cast<float>(bitmap->height())};
  }
  if (object.isText()) {
    const auto* rendered = static_cast<const TextDisplayObject&>(object).textRender(scale, dict);
    if (rendered == nullptr || rendered->surface.empty() || scale <= 0.0f) {
      return BoundsRect{};
    }
    return BoundsRect{0.0f, 0.0f, static_cast<float>(rendered->surface.width()) / scale,
                      static_cast<float>(rendered->surface.height()) / scale};
  }
  if (object.isContainer()) {
    const auto& container = static_cast<const DisplayObjectContainer&>(object);
    if (container.children().empty()) {
      return BoundsRect{};
    }
    std::optional<BoundsRect> union_rect;
    for (const auto& child : container.children()) {
      const auto child_rect = localPixelBounds(*child, characters, scale);
      if (!child_rect.has_value()) {
        return std::nullopt;
      }
      const BoundsRect placed = transformBounds(*child_rect, child->transform());
      if (!union_rect.has_value()) {
        union_rect = placed;
        continue;
      }
      union_rect->x0 = std::min(union_rect->x0, placed.x0);
      union_rect->y0 = std::min(union_rect->y0, placed.y0);
      union_rect->x1 = std::max(union_rect->x1, placed.x1);
      union_rect->y1 = std::max(union_rect->y1, placed.y1);
    }
    return union_rect;
  }
  return std::nullopt;
}

/// Pixels a filter list spreads its result beyond the source bounds.
float filterMargin(std::span<const swf::Filter> filters, float scale) {
  float margin = 0.0f;
  for (const auto& filter : filters) {
    const float blur = std::max(filter.blur_x, filter.blur_y);
    // Box blurs of `passes` steps reach roughly passes * radius.
    const int passes = std::max(1, static_cast<int>(filter.passes));
    margin = std::max(margin, blur * static_cast<float>(passes) * 2.0f);
    if (filter.kind == swf::FilterKind::DropShadow) {
      margin = std::max(margin, std::abs(filter.distance));
    }
  }
  return std::ceil(margin * std::max(scale, 0.0f)) + 2.0f;
}

}  // namespace

void collectDrawItems(const DisplayObject& object, const CharacterDictionary& characters,
                      const Mat2D& parent_transform, const ColorTransform& parent_color,
                      float scale, TextureCache& textures, Backend& backend,
                      std::vector<DrawItem>& out, RenderContext* context,
                      bool apply_own_filters) {
  if (!object.visible()) {
    return;
  }
  // `parent_transform` already maps parent space to stage pixels, stage zoom
  // included, so `world` is the object-to-stage transform and needs no zoom of
  // its own.
  const Mat2D world = parent_transform * object.transform();
  if (!world.isFinite()) {
    // A movie can leave NaN in _x/_y (stg_1's star reads an unset `dx`); Flash
    // draws nothing for such an object, and a NaN matrix would otherwise reach
    // the rasteriser's bounding box.
    return;
  }
  const ColorTransform color = concatColorTransforms(parent_color, object.colorTransform());
  if (color.mul_a <= 0.0f) {
    return;
  }

  if (apply_own_filters && !object.filters().empty() && context != nullptr &&
      context->scratch != nullptr &&
      context->width > 0 && context->height > 0) {
    // Render the subtree on its own, filter it, then composite the result as a
    // single textured quad. The object's own transform and colour are baked
    // into the offscreen pixels, so the quad only needs the parent's colour.
    //
    // The surface is cropped to the object's bounds plus the filter's spread:
    // a stage-sized surface per filtered object makes glow-heavy movies render
    // at well under one frame per second.
    const float margin = filterMargin(object.filters(), scale);
    BoundsRect area{0.0f, 0.0f, static_cast<float>(context->width),
                    static_cast<float>(context->height)};
    if (const auto local = localPixelBounds(object, characters, scale); local.has_value()) {
      if (local->empty()) {
        // Nothing measurable to filter, so nothing to draw.
        return;
      }
      const BoundsRect placed = transformBounds(*local, world);
      BoundsRect cropped{std::floor(placed.x0 - margin), std::floor(placed.y0 - margin),
                         std::ceil(placed.x1 + margin), std::ceil(placed.y1 + margin)};
      // Degenerate transforms can produce non-finite extents; the stage-sized
      // surface is the safe fallback.
      if (std::isfinite(cropped.x0) && std::isfinite(cropped.y0) && std::isfinite(cropped.x1) &&
          std::isfinite(cropped.y1)) {
        cropped.x0 = std::max(cropped.x0, 0.0f);
        cropped.y0 = std::max(cropped.y0, 0.0f);
        cropped.x1 = std::min(cropped.x1, static_cast<float>(context->width));
        cropped.y1 = std::min(cropped.y1, static_cast<float>(context->height));
        if (cropped.empty()) {
          return;
        }
        area = cropped;
      }
    }
    const int surface_width =
        std::clamp(static_cast<int>(area.x1 - area.x0), 1, context->width);
    const int surface_height =
        std::clamp(static_cast<int>(area.y1 - area.y0), 1, context->height);
    if (context->largest_filter_surface != nullptr) {
      *context->largest_filter_surface =
          std::max(*context->largest_filter_surface, surface_width * surface_height);
    }
    auto surface = context->scratch->acquire(surface_width, surface_height);
    BackendSW offscreen;
    TextureCache offscreen_textures;
    std::vector<DrawItem> sub_items;
    const std::size_t transient_before =
        context->transient_textures != nullptr ? context->transient_textures->size() : 0;
    offscreen.beginFrame(*surface);
    // The object's own filters are what we are about to apply, so its subtree
    // render must skip them (children keep theirs). The crop offset shifts the
    // object so its bounds start at the surface origin.
    collectDrawItems(object, characters,
                     Mat2D::translation(-area.x0, -area.y0) * parent_transform,
                     ColorTransform{}, scale, offscreen_textures, offscreen, sub_items, context,
                     false);
    if (!sub_items.empty()) {
      offscreen.drawBatch(sub_items);
    }
    offscreen.endFrame();
    // Nested filtered objects uploaded textures to the throwaway backend.
    if (context->transient_textures != nullptr) {
      for (std::size_t i = transient_before; i < context->transient_textures->size(); ++i) {
        offscreen.releaseTexture((*context->transient_textures)[i]);
      }
      context->transient_textures->resize(transient_before);
    }

    applyFilters(*surface, object.filters(), *context->scratch);

    const TextureHandle handle = backend.createTexture(*surface);
    if (handle != kNoTexture) {
      DrawItem item;
      item.texture = handle;
      item.transform = Mat2D::translation(area.x0, area.y0) *
                       Mat2D::scaling(static_cast<float>(surface->width()),
                                      static_cast<float>(surface->height()));
      item.color = parent_color;
      item.blend = object.blendMode();
      out.push_back(item);
      if (context->transient_textures != nullptr) {
        context->transient_textures->push_back(handle);
      }
    }
    if (context->filtered_objects != nullptr) {
      ++*context->filtered_objects;
    }
    return;
  }

  const CharacterDictionary& characters_for_object =
      object.dictionary() != nullptr ? *object.dictionary() : characters;
  // Character ids are per movie, so cache keys carry the dictionary's id.
  const std::uint32_t texture_namespace =
      static_cast<std::uint32_t>(characters_for_object.uniqueId()) << 16;

  if (object.isShape()) {
    const auto& shape_object = static_cast<const ShapeObject&>(object);
    const RasterResult* raster = shape_object.raster(scale, &characters_for_object);
    if (raster == nullptr || raster->surface.empty()) {
      return;
    }
    // Shapes are immutable, so one texture per character is enough and it
    // cannot outlive the object that requested it.
    const TextureHandle handle =
        textures.texture(texture_namespace | shape_object.characterId(), raster->surface, backend);
    if (handle == kNoTexture) {
      return;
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
    item.transform = world * placement;
    item.color = color;
    item.blend = object.blendMode();
    out.push_back(item);
    return;
  }

  if (object.isBitmap()) {
    const auto& bitmap_object = static_cast<const BitmapObject&>(object);
    const Surface* bitmap = bitmap_object.bitmap();
    if (bitmap == nullptr || bitmap->empty()) {
      return;
    }
    const TextureHandle handle =
        textures.texture(texture_namespace | bitmap_object.cacheKey(), *bitmap, backend,
                         bitmap_object.contentVersion());
    if (handle == kNoTexture) {
      return;
    }
    // A bitmap occupies its natural size in pixels; the object transform is
    // applied on top of that.
    DrawItem item;
    item.texture = handle;
    item.transform =
        world *
        Mat2D::scaling(static_cast<float>(bitmap->width()), static_cast<float>(bitmap->height()));
    item.color = color;
    item.blend = object.blendMode();
    out.push_back(item);
    return;
  }

  if (object.isText()) {
    const auto& text_object = static_cast<const TextDisplayObject&>(object);
    const TextRenderResult* rendered = text_object.textRender(scale, characters_for_object);
    if (rendered == nullptr || rendered->surface.empty()) {
      return;
    }
    const TextureHandle handle =
        textures.texture(texture_namespace | text_object.cacheKey(), rendered->surface, backend,
                         text_object.contentVersion());
    if (handle == kNoTexture) {
      return;
    }
    const auto& bounds = rendered->bounds;
    const Mat2D placement =
        Mat2D::translation(static_cast<float>(bounds.xmin) * kTwipsToPixels,
                           static_cast<float>(bounds.ymin) * kTwipsToPixels) *
        Mat2D::scaling(static_cast<float>(bounds.width()) * kTwipsToPixels,
                       static_cast<float>(bounds.height()) * kTwipsToPixels);
    DrawItem item;
    item.texture = handle;
    item.transform = world * placement;
    item.color = color;
    item.blend = object.blendMode();
    out.push_back(item);
    return;
  }

  if (object.isContainer()) {
    const auto& container = static_cast<const DisplayObjectContainer&>(object);
    for (const auto& child : container.children()) {
      collectDrawItems(*child, characters, world, color, scale, textures, backend, out, context);
    }
  }
}

void Stage::render(Backend& backend) {
  surface_.clear(background_);
  backend.beginFrame(surface_);
  std::vector<DrawItem> items;
  const Mat2D zoom = Mat2D::scaling(scale_, scale_);
  filtered_objects_ = 0;
  largest_filter_surface_ = 0;
  std::vector<TextureHandle> transient;
  RenderContext context;
  context.scratch = &scratch_;
  context.width = surface_.width();
  context.height = surface_.height();
  context.transient_textures = &transient;
  context.filtered_objects = &filtered_objects_;
  context.largest_filter_surface = &largest_filter_surface_;
  for (const auto& child : root_.children()) {
    collectDrawItems(*child, movie_->characters, zoom, ColorTransform{}, scale_, textures_, backend,
                     items, &context);
  }
  if (!items.empty()) {
    backend.drawBatch(items);
  }
  backend.endFrame();
  // Filtered composites are re-rendered every frame, so their uploads are
  // one-shot: drop them before the next frame.
  for (const TextureHandle handle : transient) {
    backend.releaseTexture(handle);
  }
  // Every filter pass ran inside this frame; hand the buffers back for reuse.
  scratch_.reset();
}

void Stage::releaseTextures(Backend& backend) {
  textures_.release(backend);
}

}  // namespace reflash
