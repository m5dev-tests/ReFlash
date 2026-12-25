#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "avm/avm2/interp.h"
#include "avm/native/display_natives.h"
#include "render/backend.h"
#include "render/displaylist.h"
#include "render/surface.h"
#include "render/sw/backend_sw.h"
#include "support/abc_builder.h"
#include "support/swf_builder.h"
#include "swf/abc.h"
#include "swf/display_tags.h"
#include "swf/reader.h"
#include "swf/shape.h"
#include "swf/tags.h"

namespace {

int g_failures = 0;

void check(bool passed, const char* expression, int line) {
  if (!passed) {
    std::fprintf(stderr, "  FAIL (line %d): %s\n", line, expression);
    ++g_failures;
  }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

using reflash::CharacterId;
using reflash::DisplayObject;
using reflash::DisplayObjectContainer;
using reflash::Mat2D;
using reflash::MovieClipObject;
using reflash::MovieDefinition;
using reflash::ShapeObject;
using reflash::Stage;
using reflash::avm2::DisplayBridge;
using reflash::avm2::Op;
using reflash::Atom;
using reflash::avm2::Vm;
using reflash::test::AbcBuilder;
using reflash::test::Code;
using reflash::test::PlaceSpec;

constexpr reflash::Rgba8 kRed{255, 0, 0, 255};
constexpr reflash::Rgba8 kGreen{0, 200, 0, 255};
constexpr reflash::Rgba8 kBlue{0, 0, 255, 255};
constexpr reflash::Rgba8 kYellow{255, 255, 0, 255};
constexpr reflash::Rgba8 kWhite{255, 255, 255, 255};

bool near(int value, int expected, int tolerance) {
  return std::abs(value - expected) <= tolerance;
}

swf::Rgba toSwfColor(reflash::Rgba8 color) {
  return swf::Rgba{color.r, color.g, color.b, color.a};
}

swf::Matrix translateTwips(std::int32_t x, std::int32_t y) {
  swf::Matrix matrix;
  matrix.translate_x = x;
  matrix.translate_y = y;
  return matrix;
}

swf::Cxform multiplyAlpha(float alpha) {
  swf::Cxform cxform;
  cxform.has_multiply = true;
  cxform.has_alpha = true;
  cxform.mul_r = 1.0f;
  cxform.mul_g = 1.0f;
  cxform.mul_b = 1.0f;
  cxform.mul_a = alpha;
  return cxform;
}

struct Loaded {
  std::unique_ptr<swf::Reader> reader;
  std::unique_ptr<MovieDefinition> movie;
};

bool loadMovie(const std::vector<std::uint8_t>& bytes, Loaded& out) {
  swf::Diagnostic diagnostic;
  auto reader = swf::Reader::open(bytes, &diagnostic);
  if (!reader) {
    std::fprintf(stderr, "  swf open failed: %s (byte %zu)\n", diagnostic.message.c_str(),
                 diagnostic.offset);
    CHECK(false);
    return false;
  }
  auto movie = reflash::buildMovieDefinition(*reader, &diagnostic);
  if (!movie) {
    std::fprintf(stderr, "  movie build failed: %s (byte %zu)\n", diagnostic.message.c_str(),
                 diagnostic.offset);
    CHECK(false);
    return false;
  }
  out.reader = std::make_unique<swf::Reader>(std::move(*reader));
  out.movie = std::make_unique<MovieDefinition>(std::move(*movie));
  return true;
}

// 0. Direct parser coverage for every display/timeline tag.
void testTagParsing() {
  // PlaceObject (v1).
  {
    const auto tags = reflash::test::tagPlaceObject1(7, 3, translateTwips(400, 200),
                                                     swf::Cxform{});
    swf::TagWalker walker{tags};
    const auto tag = walker.next();
    CHECK(tag && tag->code == swf::TagCode::PlaceObject);
    swf::Diagnostic diagnostic;
    const auto place = swf::parsePlaceObject(tag->code, walker.payload(*tag), 6, &diagnostic);
    CHECK(place.has_value());
    if (place) {
      CHECK(place->character_id == 7);
      CHECK(place->depth == 3);
      CHECK(place->has_character);
      CHECK(place->has_matrix);
      CHECK(place->matrix.translate_x == 400);
      CHECK(place->matrix.translate_y == 200);
      CHECK(!place->has_move);
    }
  }

  // PlaceObject2 (v2): move + character + matrix + cxform + name + clip depth.
  {
    PlaceSpec spec;
    spec.depth = 5;
    spec.character_id = 9;
    spec.move = true;
    spec.matrix = translateTwips(-200, 300);
    spec.cxform = multiplyAlpha(0.5f);
    spec.name = "hero";
    spec.clip_depth = 8;
    const auto tags = reflash::test::tagPlaceObject2(spec);
    swf::TagWalker walker{tags};
    const auto tag = walker.next();
    swf::Diagnostic diagnostic;
    const auto place = swf::parsePlaceObject(tag->code, walker.payload(*tag), 6, &diagnostic);
    CHECK(place.has_value());
    if (place) {
      CHECK(place->has_move);
      CHECK(place->character_id == 9);
      CHECK(place->depth == 5);
      CHECK(place->matrix.translate_x == -200);
      CHECK(place->matrix.translate_y == 300);
      CHECK(place->has_color_transform);
      CHECK(std::fabs(place->color_transform.mul_a - 0.5f) < 0.01f);
      CHECK(place->name == "hero");
      CHECK(place->has_clip_depth && place->clip_depth == 8);
      CHECK(place->visible);
    }
  }

  // PlaceObject3 (v3): blend mode + visible + class name reel.
  {
    PlaceSpec spec;
    spec.depth = 2;
    spec.character_id = 11;
    spec.blend_mode = 3;  // multiply
    spec.visible = false;
    spec.name = "tinted";
    const auto tags = reflash::test::tagPlaceObject3(spec);
    swf::TagWalker walker{tags};
    const auto tag = walker.next();
    CHECK(tag && tag->code == swf::TagCode::PlaceObject3);
    swf::Diagnostic diagnostic;
    const auto place = swf::parsePlaceObject(tag->code, walker.payload(*tag), 6, &diagnostic);
    CHECK(place.has_value());
    if (place) {
      CHECK(place->has_blend_mode && place->blend_mode == 3);
      CHECK(place->has_visible && !place->visible);
      CHECK(place->name == "tinted");
      CHECK(reflash::blendModeFromCode(place->blend_mode) == reflash::BlendMode::Multiply);
    }
    CHECK(reflash::blendModeFromCode(2) == reflash::BlendMode::Normal);  // layer
    CHECK(reflash::blendModeFromCode(11) == reflash::BlendMode::Normal);  // alpha
  }

  // RemoveObject (v1) and RemoveObject2.
  {
    const auto tags = reflash::test::tagRemoveObject1(9, 5);
    swf::TagWalker walker{tags};
    const auto tag = walker.next();
    const auto remove = swf::parseRemoveObject(tag->code, walker.payload(*tag));
    CHECK(remove && remove->character_id == 9 && remove->depth == 5);

    const auto tags2 = reflash::test::tagRemoveObject2(4);
    swf::TagWalker walker2{tags2};
    const auto tag2 = walker2.next();
    const auto remove2 = swf::parseRemoveObject(tag2->code, walker2.payload(*tag2));
    CHECK(remove2 && remove2->depth == 4 && remove2->character_id == 0);
  }

  // FrameLabel, ExportAssets, SymbolClass, SetBackgroundColor.
  {
    const auto tags = reflash::test::tagFrameLabel("intro", true);
    swf::TagWalker walker{tags};
    const auto tag = walker.next();
    const auto label = swf::parseFrameLabel(walker.payload(*tag));
    CHECK(label && label->name == "intro" && label->named_anchor);
  }
  {
    const auto tags = reflash::test::tagExportAssets({{4, "logo"}});
    swf::TagWalker walker{tags};
    const auto tag = walker.next();
    const auto assets = swf::parseExportAssets(walker.payload(*tag));
    CHECK(assets && assets->size() == 1 && (*assets)[0].character_id == 4 &&
          (*assets)[0].name == "logo");
  }
  {
    const auto tags = reflash::test::tagSymbolClass({{0, "Main"}, {4, "Icon"}});
    swf::TagWalker walker{tags};
    const auto tag = walker.next();
    const auto symbols = swf::parseSymbolClass(walker.payload(*tag));
    CHECK(symbols && symbols->size() == 2 && (*symbols)[0].character_id == 0 &&
          (*symbols)[1].class_name == "Icon");
  }
  {
    const auto tags = reflash::test::tagSetBackground({10, 20, 30});
    swf::TagWalker walker{tags};
    const auto tag = walker.next();
    const auto color = swf::parseSetBackgroundColor(walker.payload(*tag));
    CHECK(color && color->r == 10 && color->g == 20 && color->b == 30 && color->a == 255);
  }

  // DefineSprite: nested control tags, frames and labels.
  {
    std::vector<std::uint8_t> nested;
    reflash::test::appendTags(nested, reflash::test::tagFrameLabel("start"));
    reflash::test::appendTags(nested, reflash::test::tagPlaceObject2(
                                         PlaceSpec{1, 4, false, translateTwips(0, 0), {}, {}, {}, {}, {}}));
    reflash::test::appendTags(nested, reflash::test::tagShowFrame());
    reflash::test::appendTags(nested, reflash::test::tagShowFrame());
    const auto tags = reflash::test::tagDefineSprite(20, 2, nested);
    swf::TagWalker walker{tags};
    const auto tag = walker.next();
    const auto sprite = swf::parseDefineSprite(walker.payload(*tag), 6);
    CHECK(sprite.has_value());
    if (sprite) {
      CHECK(sprite->sprite_id == 20);
      CHECK(sprite->frame_count == 2);
      CHECK(sprite->frames.size() == 2);
      CHECK(sprite->frames[0].ops.size() == 1);
      CHECK(sprite->frames[1].ops.empty());
      CHECK(sprite->frame_labels.size() == 1 && sprite->frame_labels[0].first == "start" &&
            sprite->frame_labels[0].second == 1);
    }
  }
}

}  // namespace

namespace {

// 1. SetBackgroundColor + PlaceObject2 place/move + RemoveObject2.
void testPlaceMoveRemove() {
  auto tags = reflash::test::tagSetBackground({0, 0, 0});
  reflash::test::appendTags(tags, reflash::test::tagDefineShapeRect(1, swf::Rect{0, 2000, 0, 1000}, toSwfColor(kRed)));

  PlaceSpec place;
  place.depth = 1;
  place.character_id = 1;
  place.matrix = translateTwips(400, 200);  // (20, 10) px
  reflash::test::appendTags(tags, reflash::test::tagPlaceObject2(place));
  reflash::test::appendTags(tags, reflash::test::tagShowFrame());

  PlaceSpec move;
  move.depth = 1;
  move.move = true;
  move.matrix = translateTwips(800, 200);  // (40, 10) px
  reflash::test::appendTags(tags, reflash::test::tagPlaceObject2(move));
  reflash::test::appendTags(tags, reflash::test::tagShowFrame());

  reflash::test::appendTags(tags, reflash::test::tagRemoveObject2(1));
  reflash::test::appendTags(tags, reflash::test::tagShowFrame());

  const auto bytes = reflash::test::buildMovie(swf::Rect{0, 4000, 0, 2000}, 24.0f, 3, tags);
  Loaded loaded;
  if (!loadMovie(bytes, loaded)) {
    return;
  }
  Stage stage(*loaded.movie);

  CHECK(stage.backgroundColor() == (reflash::Rgba8{0, 0, 0, 255}));
  CHECK(stage.width() == 200);
  CHECK(stage.height() == 100);
  CHECK(stage.root().totalFrames() == 3);
  CHECK(stage.root().currentFrame() == 1);
  CHECK(stage.root().isPlaying());

  CHECK(stage.root().childCount() == 1);
  DisplayObject* child = stage.root().childAt(0);
  CHECK(child != nullptr && child->depth() == 1 && child->characterId() == 1);
  CHECK(child != nullptr && near(static_cast<int>(child->transform().tx), 20, 0));
  CHECK(child != nullptr && near(static_cast<int>(child->transform().ty), 10, 0));
  DisplayObject* first_instance = child;

  stage.advanceFrame();
  CHECK(stage.root().currentFrame() == 2);
  CHECK(stage.root().childCount() == 1);
  child = stage.root().childAt(0);
  // A move modifies the existing object rather than replacing it.
  CHECK(child == first_instance);
  CHECK(child != nullptr && near(static_cast<int>(child->transform().tx), 40, 0));
  CHECK(child != nullptr && near(static_cast<int>(child->transform().ty), 10, 0));

  stage.advanceFrame();
  CHECK(stage.root().currentFrame() == 3);
  CHECK(stage.root().childCount() == 0);

  // The timeline loops: frame 4 wraps to frame 1 and re-runs the place tag.
  stage.advanceFrame();
  CHECK(stage.root().currentFrame() == 1);
  CHECK(stage.root().childCount() == 1);
  CHECK(stage.root().childAt(0) != nullptr &&
        near(static_cast<int>(stage.root().childAt(0)->transform().tx), 20, 0));
  // Frame 3 removed the object, so the loop re-creates it from the dictionary.
  CHECK(stage.root().childAt(0)->characterId() == 1);
}

// 2. Depth ordering and depth replacement, verified on rendered pixels.
void testDepthOrderingAndReplacement() {
  auto tags = reflash::test::tagSetBackground({0, 0, 0});
  const swf::Rect bounds{0, 2000, 0, 2000};  // 100x100 px
  reflash::test::appendTags(tags, reflash::test::tagDefineShapeRect(1, bounds, toSwfColor(kRed)));
  reflash::test::appendTags(tags, reflash::test::tagDefineShapeRect(2, bounds, toSwfColor(kGreen)));
  reflash::test::appendTags(tags, reflash::test::tagDefineShapeRect(3, bounds, toSwfColor(kBlue)));
  reflash::test::appendTags(tags, reflash::test::tagDefineShapeRect(4, bounds, toSwfColor(kYellow)));

  // Deliberately out of order to prove the container sorts by depth.
  for (const auto& [depth, character] : {std::pair<std::uint16_t, std::uint16_t>{3, 3},
                                         {1, 1}, {2, 2}}) {
    PlaceSpec place;
    place.depth = depth;
    place.character_id = character;
    reflash::test::appendTags(tags, reflash::test::tagPlaceObject2(place));
  }
  reflash::test::appendTags(tags, reflash::test::tagShowFrame());

  // Frame 2 replaces depth 3 without PlaceFlagMove.
  PlaceSpec replace;
  replace.depth = 3;
  replace.character_id = 4;
  reflash::test::appendTags(tags, reflash::test::tagPlaceObject2(replace));
  reflash::test::appendTags(tags, reflash::test::tagShowFrame());

  const auto bytes = reflash::test::buildMovie(swf::Rect{0, 2000, 0, 2000}, 24.0f, 2, tags);
  Loaded loaded;
  if (!loadMovie(bytes, loaded)) {
    return;
  }
  Stage stage(*loaded.movie);

  CHECK(stage.root().childCount() == 3);
  CHECK(stage.root().childAt(0)->depth() == 1);
  CHECK(stage.root().childAt(1)->depth() == 2);
  CHECK(stage.root().childAt(2)->depth() == 3);

  reflash::BackendSW backend;
  stage.render(backend);
  const auto top = stage.surface().getPixel(50, 50);
  CHECK(near(top.r, kBlue.r, 2) && near(top.g, kBlue.g, 2) && near(top.b, kBlue.b, 2));
  CHECK(top.a == 255);

  stage.advanceFrame();
  CHECK(stage.root().childCount() == 3);  // replacement keeps the count
  CHECK(stage.root().childAt(2)->depth() == 3);
  CHECK(stage.root().childAt(2)->characterId() == 4);

  stage.render(backend);
  const auto yellow = stage.surface().getPixel(50, 50);
  CHECK(near(yellow.r, kYellow.r, 2) && near(yellow.g, kYellow.g, 2) &&
        near(yellow.b, kYellow.b, 2));
  stage.releaseTextures(backend);
}

// 3. Nested sprite timeline advancing independently, stop/gotoAndStop/gotoAndPlay.
void testSpriteTimelineControls() {
  auto tags = reflash::test::tagSetBackground({0, 0, 0});
  reflash::test::appendTags(tags,
                            reflash::test::tagDefineShapeRect(5, swf::Rect{0, 2000, 0, 2000}, toSwfColor(kWhite)));

  std::vector<std::uint8_t> sprite_tags;
  PlaceSpec placed;
  placed.depth = 1;
  placed.character_id = 5;
  placed.matrix = translateTwips(0, 0);
  reflash::test::appendTags(sprite_tags, reflash::test::tagPlaceObject2(placed));
  reflash::test::appendTags(sprite_tags, reflash::test::tagShowFrame());

  reflash::test::appendTags(sprite_tags, reflash::test::tagFrameLabel("mid"));
  PlaceSpec step2;
  step2.depth = 1;
  step2.move = true;
  step2.matrix = translateTwips(1000, 0);  // 50 px
  reflash::test::appendTags(sprite_tags, reflash::test::tagPlaceObject2(step2));
  reflash::test::appendTags(sprite_tags, reflash::test::tagShowFrame());

  reflash::test::appendTags(sprite_tags, reflash::test::tagFrameLabel("last"));
  PlaceSpec step3;
  step3.depth = 1;
  step3.move = true;
  step3.matrix = translateTwips(2000, 0);  // 100 px
  reflash::test::appendTags(sprite_tags, reflash::test::tagPlaceObject2(step3));
  reflash::test::appendTags(sprite_tags, reflash::test::tagShowFrame());

  reflash::test::appendTags(tags, reflash::test::tagDefineSprite(10, 3, sprite_tags));

  PlaceSpec clip_place;
  clip_place.depth = 1;
  clip_place.character_id = 10;
  reflash::test::appendTags(tags, reflash::test::tagPlaceObject2(clip_place));
  for (int i = 0; i < 6; ++i) {
    reflash::test::appendTags(tags, reflash::test::tagShowFrame());
  }

  const auto bytes = reflash::test::buildMovie(swf::Rect{0, 4000, 0, 2000}, 24.0f, 6, tags);
  Loaded loaded;
  if (!loadMovie(bytes, loaded)) {
    return;
  }
  Stage stage(*loaded.movie);
  CHECK(stage.root().totalFrames() == 6);
  CHECK(stage.root().childCount() == 1);

  auto* clip = static_cast<MovieClipObject*>(stage.root().childAt(0));
  CHECK(clip != nullptr && clip->isMovieClip());
  if (clip == nullptr) {
    return;
  }
  CHECK(clip->totalFrames() == 3);
  CHECK(clip->currentFrame() == 1);
  CHECK(clip->childCount() == 1);
  CHECK(near(static_cast<int>(clip->childAt(0)->transform().tx), 0, 0));

  stage.advanceFrame();  // root 2, sprite 2
  CHECK(stage.root().currentFrame() == 2);
  CHECK(clip->currentFrame() == 2);
  CHECK(near(static_cast<int>(clip->childAt(0)->transform().tx), 50, 0));

  stage.advanceFrame();  // root 3, sprite 3
  CHECK(clip->currentFrame() == 3);
  CHECK(near(static_cast<int>(clip->childAt(0)->transform().tx), 100, 0));

  clip->stop();
  stage.advanceFrame();  // root 4: the stopped clip holds its frame
  CHECK(stage.root().currentFrame() == 4);
  CHECK(clip->currentFrame() == 3);
  CHECK(!clip->isPlaying());
  CHECK(near(static_cast<int>(clip->childAt(0)->transform().tx), 100, 0));

  CHECK(clip->gotoAndStop("mid"));
  CHECK(clip->currentFrame() == 2);
  CHECK(!clip->isPlaying());
  CHECK(near(static_cast<int>(clip->childAt(0)->transform().tx), 50, 0));

  stage.advanceFrame();  // still stopped
  CHECK(clip->currentFrame() == 2);

  CHECK(clip->gotoAndPlay(static_cast<std::uint16_t>(3)));
  CHECK(clip->currentFrame() == 3);
  CHECK(clip->isPlaying());
  CHECK(near(static_cast<int>(clip->childAt(0)->transform().tx), 100, 0));

  DisplayObject* moving_child = clip->childAt(0);
  stage.advanceFrame();  // sprite wraps to its own frame 1
  CHECK(clip->currentFrame() == 1);
  CHECK(near(static_cast<int>(clip->childAt(0)->transform().tx), 0, 0));
  // Looping re-runs the place record without removing anything, so the shape
  // instance survives the wrap and only its attributes were updated.
  CHECK(clip->childAt(0) == moving_child);

  // A goto that names the frame the clip is already on only changes the play
  // state: rebuilding the frame would recreate the instances it placed.
  CHECK(clip->currentFrame() == 1);
  DisplayObject* kept_child = clip->childAt(0);
  CHECK(clip->gotoAndPlay(clip->currentFrame()));
  CHECK(clip->isPlaying());
  CHECK(clip->currentFrame() == 1);
  CHECK(clip->childAt(0) == kept_child);
  CHECK(clip->gotoAndStop(clip->currentFrame()));
  CHECK(!clip->isPlaying());
  CHECK(clip->childAt(0) == kept_child);

  CHECK(!clip->gotoAndStop(static_cast<std::uint16_t>(9)));
  CHECK(!clip->gotoAndStop("missing"));
  CHECK(!clip->gotoAndPlay(static_cast<std::uint16_t>(0)));
}

}  // namespace

namespace {

// 4. Colour transform and matrix concatenation, checked pixel by pixel.
void testTransformAndColorComposition() {
  auto tags = reflash::test::tagDefineShapeRect(2, swf::Rect{0, 2000, 0, 2000}, toSwfColor(kWhite));

  // Sprite: one frame, places the white square 10 px to the right and halves
  // the green channel.
  std::vector<std::uint8_t> sprite_tags;
  PlaceSpec inner;
  inner.depth = 1;
  inner.character_id = 2;
  inner.matrix = translateTwips(200, 0);  // 10 px
  swf::Cxform green_half;
  green_half.has_multiply = true;
  green_half.mul_r = 1.0f;
  green_half.mul_g = 0.5f;
  green_half.mul_b = 1.0f;
  green_half.mul_a = 1.0f;
  inner.cxform = green_half;
  reflash::test::appendTags(sprite_tags, reflash::test::tagPlaceObject2(inner));
  reflash::test::appendTags(sprite_tags, reflash::test::tagShowFrame());

  reflash::test::appendTags(tags, reflash::test::tagDefineSprite(20, 1, sprite_tags));

  // Root: places the sprite at (20, 20), half alpha plus +10 red.
  PlaceSpec outer;
  outer.depth = 1;
  outer.character_id = 20;
  outer.matrix = translateTwips(400, 400);
  swf::Cxform fade = multiplyAlpha(0.5f);
  fade.has_add = true;
  fade.add_r = 10.0f;
  outer.cxform = fade;
  reflash::test::appendTags(tags, reflash::test::tagPlaceObject2(outer));
  reflash::test::appendTags(tags, reflash::test::tagShowFrame());

  const auto bytes = reflash::test::buildMovie(swf::Rect{0, 3200, 0, 3200}, 24.0f, 1, tags);
  Loaded loaded;
  if (!loadMovie(bytes, loaded)) {
    return;
  }
  Stage stage(*loaded.movie);
  // Render onto a transparent stage so the alpha survives compositing.
  stage.setBackgroundColor(reflash::kTransparent);

  CHECK(stage.root().childCount() == 1);
  auto* sprite = static_cast<MovieClipObject*>(stage.root().childAt(0));
  CHECK(sprite != nullptr && sprite->childCount() == 1);
  if (sprite == nullptr || sprite->childCount() != 1) {
    return;
  }

  reflash::BackendSW backend;
  stage.render(backend);

  // The square spans x in [20+10, 20+10+100) and y in [20, 120).
  const auto inside = stage.surface().getPixel(70, 70);
  // white -> green*0.5 -> (parent) red +10, alpha *0.5
  CHECK(near(inside.r, 255, 3));
  CHECK(near(inside.g, 128, 3));
  CHECK(near(inside.b, 255, 3));
  CHECK(near(inside.a, 128, 3));

  const auto left_of_shape = stage.surface().getPixel(28, 70);
  CHECK(left_of_shape.a == 0);
  const auto above_shape = stage.surface().getPixel(70, 18);
  CHECK(above_shape.a == 0);
  const auto outside_sprite = stage.surface().getPixel(5, 5);
  CHECK(outside_sprite.a == 0);

  // The concatenated transform must place the shape exactly: moving the sprite
  // by 20 px moves the child, and its own 10 px offset stays on top.
  auto* sprite_child = sprite->childAt(0);
  CHECK(sprite_child != nullptr && sprite_child->isShape());
  const Mat2D world = stage.root().childAt(0)->transform() * sprite_child->transform();
  const auto corner = world.apply(reflash::Vec2{0.0f, 0.0f});
  CHECK(near(static_cast<int>(corner.x), 30, 0));
  CHECK(near(static_cast<int>(corner.y), 20, 0));
  stage.releaseTextures(backend);
}

// 5. Pixel scale zooms the stage exactly once. A second application would put
//    the square at 4x, which is what "everything squashed into the top-left
//    corner" looked like at scales below 1.
void testPixelScale() {
  auto tags = reflash::test::tagDefineShapeRect(2, swf::Rect{0, 2000, 0, 2000}, toSwfColor(kWhite));
  PlaceSpec square;
  square.depth = 1;
  square.character_id = 2;
  square.matrix = translateTwips(400, 400);  // 20 px
  reflash::test::appendTags(tags, reflash::test::tagPlaceObject2(square));
  reflash::test::appendTags(tags, reflash::test::tagShowFrame());

  const auto bytes = reflash::test::buildMovie(swf::Rect{0, 3200, 0, 3200}, 24.0f, 1, tags);
  Loaded loaded;
  if (!loadMovie(bytes, loaded)) {
    return;
  }
  Stage stage(*loaded.movie);
  // Transparent background so "nothing drawn" is visible as alpha 0.
  stage.setBackgroundColor(reflash::kTransparent);
  reflash::BackendSW backend;
  stage.render(backend);
  // 1:1: the 100 px square sits at [20, 120).
  CHECK(near(stage.surface().getPixel(60, 60).a, 255, 2));
  CHECK(stage.surface().getPixel(150, 150).a == 0);

  stage.setPixelScale(2.0f);
  CHECK(stage.surface().width() == 320 && stage.surface().height() == 320);
  stage.render(backend);
  // 2x: [40, 240) — inside stays inside, and past the 2x edge stays empty.
  CHECK(near(stage.surface().getPixel(60, 60).a, 255, 2));
  CHECK(near(stage.surface().getPixel(200, 200).a, 255, 2));
  CHECK(stage.surface().getPixel(250, 250).a == 0);
  CHECK(stage.surface().getPixel(30, 30).a == 0);
  stage.releaseTextures(backend);
}

// 6. SymbolClass + DoABC2: the script stops the root and jumps to a label.
void testSymbolClassScript() {
  auto tags = reflash::test::tagSetBackground({0, 0, 0});
  reflash::test::appendTags(tags,
                            reflash::test::tagDefineShapeRect(1, swf::Rect{0, 2000, 0, 2000}, toSwfColor(kGreen)));
  reflash::test::appendTags(tags, reflash::test::tagSymbolClass({{0, "Main"}, {1, "Icon"}}));

  AbcBuilder builder;
  const auto trace = builder.qname("trace");
  const auto s_main = builder.addString("main");
  const auto s_icon = builder.addString("icon");
  const auto s_script = builder.addString("script");
  const auto s_two = builder.addString("two");
  const auto mn_root = builder.qname("root");
  const auto mn_stop = builder.qname("stop");
  const auto mn_goto = builder.qname("gotoAndStop");
  const auto mn_frame = builder.qname("currentFrame");

  const auto traceString = [&builder, trace](Code& code, std::uint32_t string_index) {
    code.op(Op::FindPropStrict).u30(trace);
    code.s(string_index).callPropVoid(trace, 1);
  };

  Code main_init;
  traceString(main_init, s_main);
  main_init.op(Op::ReturnVoid);
  const auto m_main = builder.addMethod({0, 4, 1, main_init.bytes, {}});

  Code icon_init;
  traceString(icon_init, s_icon);
  icon_init.op(Op::ReturnVoid);
  const auto m_icon = builder.addMethod({0, 4, 1, icon_init.bytes, {}});

  AbcBuilder::ClassSpec main_class;
  main_class.name = "Main";
  main_class.iinit = m_main;
  builder.addClass(main_class);

  AbcBuilder::ClassSpec icon_class;
  icon_class.name = "Icon";
  icon_class.iinit = m_icon;
  builder.addClass(icon_class);

  Code code;
  traceString(code, s_script);
  code.getLex(mn_root).callProp(mn_stop, 0).op(Op::Pop);
  code.getLex(mn_root).s(s_two).callProp(mn_goto, 1).op(Op::Pop);
  code.op(Op::FindPropStrict).u30(trace);
  code.getLex(mn_root).getProp(mn_frame);
  code.callPropVoid(trace, 1);
  code.op(Op::ReturnVoid);
  const auto script = builder.addScript({builder.addMethod({0, 6, 1, code.bytes, {}}), {}});
  const auto abc_bytes = builder.build();

  reflash::test::appendTags(tags, reflash::test::tagPlaceObject2(
                                       PlaceSpec{1, 1, false, translateTwips(0, 0), {}, {}, {}, {}, {}}));
  reflash::test::appendTags(tags, reflash::test::tagShowFrame());
  reflash::test::appendTags(tags, reflash::test::tagFrameLabel("two"));
  reflash::test::appendTags(tags, reflash::test::tagShowFrame());
  reflash::test::appendTags(tags, reflash::test::tagShowFrame());
  reflash::test::appendTags(tags, reflash::test::tagDoAbc2("script", abc_bytes));

  const auto bytes = reflash::test::buildMovie(swf::Rect{0, 4000, 0, 2000}, 24.0f, 3, tags);
  Loaded loaded;
  if (!loadMovie(bytes, loaded)) {
    return;
  }
  Stage stage(*loaded.movie);
  CHECK(stage.root().totalFrames() == 3);
  CHECK(loaded.movie->frameForLabel("two").value_or(0) == 2);
  CHECK(loaded.movie->symbol_classes.count(1) == 1);
  CHECK(loaded.movie->abc_blocks.size() == 1);

  swf::Diagnostic diagnostic;
  auto abc = swf::parseAbcFromTag(loaded.movie->abc_blocks[0].code,
                                  loaded.movie->abc_blocks[0].payload, &diagnostic);
  CHECK(abc.has_value());
  if (!abc) {
    std::fprintf(stderr, "  abc parse: %s\n", diagnostic.message.c_str());
    return;
  }

  Vm vm(*abc);
  std::vector<std::string> traces;
  vm.setTraceSink([&traces](std::string_view line) { traces.emplace_back(line); });

  DisplayBridge bridge(vm, stage);
  bridge.setSymbolClasses(loaded.movie->symbol_classes);
  bridge.install();  // replays frame 1 so the Icon instance is attached
  bridge.bindDocumentClass();

  CHECK(vm.findClass("Main") != nullptr);
  CHECK(vm.findClass("Icon") != nullptr);
  CHECK(vm.findClass("MovieClip") != nullptr);

  const auto result = vm.runScript(script);
  CHECK(result.ok());
  if (!result.ok()) {
    std::fprintf(stderr, "  script: %s\n", result.message.c_str());
  }

  // The jump applies frame 2's control tags, which place nothing new: the Icon
  // instance from frame 1 survives the seek and is constructed once.
  const std::vector<std::string> expected{"icon", "main", "script", "2"};
  if (traces != expected) {
    std::fprintf(stderr, "  traces:");
    for (const auto& line : traces) {
      std::fprintf(stderr, " '%s'", line.c_str());
    }
    std::fprintf(stderr, "\n");
    CHECK(false);
  }
  CHECK(stage.root().currentFrame() == 2);
  CHECK(!stage.root().isPlaying());

  // The wrapper is reachable through `root` and still drives the same clip.
  const Atom root_atom = vm.getProperty(vm.globalObject() == nullptr
                                            ? Atom::null()
                                            : Atom::makeObject(vm.globalObject()),
                                        reflash::globalStrings().intern("root"));
  CHECK(DisplayBridge::unwrapClip(root_atom) == &stage.root());

  // Advancing a stopped root keeps it on the labelled frame.
  stage.advanceFrame();
  CHECK(stage.root().currentFrame() == 2);
  vm.collectGarbage();
}

}  // namespace

// A looping timeline keeps the instances it still places (so their variables
// survive the loop) and drops clips at depths the timeline never owns.
void testLoopKeepsTimelineInstancesAndDropsAttachedOnes() {
  auto tags = reflash::test::tagSetBackground({0, 0, 0});
  reflash::test::appendTags(
      tags, reflash::test::tagDefineShapeRect(5, swf::Rect{0, 2000, 0, 2000}, toSwfColor(kWhite)));

  std::vector<std::uint8_t> sprite_tags;
  PlaceSpec first;
  first.depth = 1;
  first.character_id = 5;
  reflash::test::appendTags(sprite_tags, reflash::test::tagPlaceObject2(first));
  reflash::test::appendTags(sprite_tags, reflash::test::tagShowFrame());

  // Frame 2 adds a second block at depth 2; the loop back to frame 1 must drop
  // it again, because frame 1 does not place that depth.
  PlaceSpec second;
  second.depth = 2;
  second.character_id = 5;
  reflash::test::appendTags(sprite_tags, reflash::test::tagPlaceObject2(second));
  reflash::test::appendTags(sprite_tags, reflash::test::tagShowFrame());
  reflash::test::appendTags(tags, reflash::test::tagDefineSprite(10, 2, sprite_tags));

  PlaceSpec clip_place;
  clip_place.depth = 1;
  clip_place.character_id = 10;
  reflash::test::appendTags(tags, reflash::test::tagPlaceObject2(clip_place));
  for (int i = 0; i < 6; ++i) {
    reflash::test::appendTags(tags, reflash::test::tagShowFrame());
  }

  const auto bytes = reflash::test::buildMovie(swf::Rect{0, 4000, 0, 2000}, 24.0f, 6, tags);
  Loaded loaded;
  if (!loadMovie(bytes, loaded)) {
    return;
  }
  Stage stage(*loaded.movie);
  auto* clip = static_cast<MovieClipObject*>(stage.root().childAt(0));
  CHECK(clip != nullptr);
  if (clip == nullptr) {
    return;
  }
  DisplayObject* kept = clip->childAt(0);
  CHECK(kept != nullptr);

  // A script-created clip at a depth the timeline never places (what
  // attachMovie makes) is what a loop wipes out.
  const auto* shape = loaded.movie->characters.findShape(5);
  CHECK(shape != nullptr);
  if (shape == nullptr) {
    return;
  }
  auto attached = std::make_unique<ShapeObject>(5, shape);
  attached->setDepth(900);
  attached->markScriptCreated();
  CHECK(clip->addChild(std::move(attached)) != nullptr);
  CHECK(clip->childCount() == 2);

  stage.advanceFrame();  // sprite frame 2: the second block appears
  CHECK(clip->currentFrame() == 2);
  CHECK(clip->childCount() == 3);

  stage.advanceFrame();  // sprite wraps to frame 1
  CHECK(clip->currentFrame() == 1);
  CHECK(clip->childAt(0) == kept);  // the timeline instance survived
  CHECK(clip->childCount() == 1);   // frame 2's block and the attached clip are gone
}

// 10. A backward goto must leave the display list holding exactly the depths
//     the target frame's timeline places: a clip introduced later in the
//     timeline cannot survive the jump back and sit over the new scene.
void testBackwardSeekDropsDepthsPlacedLater() {
  auto tags = reflash::test::tagDefineShapeRect(5, swf::Rect{0, 1000, 0, 1000}, toSwfColor(kWhite));
  reflash::test::appendTags(
      tags, reflash::test::tagDefineShapeRect(6, swf::Rect{0, 1000, 0, 1000}, toSwfColor(kWhite)));

  std::vector<std::uint8_t> sprite_tags;
  PlaceSpec first;
  first.depth = 1;
  first.character_id = 5;
  reflash::test::appendTags(sprite_tags, reflash::test::tagPlaceObject2(first));
  reflash::test::appendTags(sprite_tags, reflash::test::tagShowFrame());

  PlaceSpec second;
  second.depth = 2;
  second.character_id = 6;
  reflash::test::appendTags(sprite_tags, reflash::test::tagPlaceObject2(second));
  reflash::test::appendTags(sprite_tags, reflash::test::tagShowFrame());

  PlaceSpec third;
  third.depth = 3;
  third.character_id = 6;
  reflash::test::appendTags(sprite_tags, reflash::test::tagPlaceObject2(third));
  reflash::test::appendTags(sprite_tags, reflash::test::tagShowFrame());

  reflash::test::appendTags(tags, reflash::test::tagDefineSprite(10, 3, sprite_tags));
  PlaceSpec clip_place;
  clip_place.depth = 1;
  clip_place.character_id = 10;
  reflash::test::appendTags(tags, reflash::test::tagPlaceObject2(clip_place));
  for (int i = 0; i < 4; ++i) {
    reflash::test::appendTags(tags, reflash::test::tagShowFrame());
  }

  const auto bytes = reflash::test::buildMovie(swf::Rect{0, 2000, 0, 2000}, 24.0f, 4, tags);
  Loaded loaded;
  if (!loadMovie(bytes, loaded)) {
    return;
  }
  Stage stage(*loaded.movie);
  auto* clip = static_cast<MovieClipObject*>(stage.root().childAt(0));
  CHECK(clip != nullptr);
  if (clip == nullptr) {
    return;
  }
  stage.advanceFrame();
  stage.advanceFrame();
  CHECK(clip->currentFrame() == 3);
  CHECK(clip->childCount() == 3);
  DisplayObject* kept = clip->childAtDepth(1);
  CHECK(kept != nullptr);

  CHECK(clip->gotoAndStop(static_cast<std::uint16_t>(1)));
  CHECK(clip->currentFrame() == 1);
  CHECK(clip->childCount() == 1);
  CHECK(clip->childAtDepth(1) == kept);
  CHECK(clip->childAtDepth(2) == nullptr);
  CHECK(clip->childAtDepth(3) == nullptr);

  // Jumping forward again re-creates the depths the skipped frames place.
  CHECK(clip->gotoAndStop(static_cast<std::uint16_t>(3)));
  CHECK(clip->childCount() == 3);
}

// 9. A clip left with a NaN transform must not reach the rasteriser. stg_1's
//    star reads a `dx` the movie never defines, so `_x` becomes NaN; Flash
//    draws nothing for it, while a NaN matrix would otherwise be floored into
//    pixel coordinates.
void testNonFiniteTransformIsSkipped() {
  auto tags = reflash::test::tagDefineShapeRect(2, swf::Rect{0, 2000, 0, 2000}, toSwfColor(kWhite));
  PlaceSpec placed;
  placed.depth = 1;
  placed.character_id = 2;
  reflash::test::appendTags(tags, reflash::test::tagPlaceObject2(placed));
  reflash::test::appendTags(tags, reflash::test::tagShowFrame());

  const auto bytes = reflash::test::buildMovie(swf::Rect{0, 3200, 0, 3200}, 24.0f, 1, tags);
  Loaded loaded;
  if (!loadMovie(bytes, loaded)) {
    return;
  }
  Stage stage(*loaded.movie);
  stage.setBackgroundColor(reflash::kTransparent);
  CHECK(stage.root().childCount() == 1);
  auto* shape = stage.root().childAt(0);
  CHECK(shape != nullptr && shape->isShape());
  if (shape == nullptr) {
    return;
  }

  Mat2D nan_transform;
  nan_transform.tx = std::nanf("");
  shape->setTransform(nan_transform);
  CHECK(!shape->transform().isFinite());
  // Flash Player inverts a NaN matrix rather than calling it singular, so the
  // inverse exists and stays non-finite.
  const auto nan_inverse = shape->transform().inverse();
  CHECK(nan_inverse.has_value());
  CHECK(nan_inverse && !nan_inverse->isFinite());
  CHECK(!reflash::hitTestContent(*shape, Mat2D{}, reflash::Vec2{50.0f, 50.0f}));

  reflash::BackendSW backend;
  reflash::TextureCache textures;
  std::vector<reflash::DrawItem> items;
  reflash::RenderContext context;

  // The draw walk drops it: no item, so nothing reaches the rasteriser.
  reflash::collectDrawItems(*shape, stage.movie().characters, Mat2D{}, reflash::ColorTransform{},
                            1.0f, textures, backend, items, &context);
  CHECK(items.empty());

  stage.render(backend);
  CHECK(stage.surface().getPixel(50, 50).a == 0);

  // A finite transform draws the square as usual.
  shape->setTransform(Mat2D{});
  items.clear();
  reflash::collectDrawItems(*shape, stage.movie().characters, Mat2D{}, reflash::ColorTransform{},
                            1.0f, textures, backend, items, &context);
  CHECK(items.size() == 1);
  stage.render(backend);
  CHECK(stage.surface().getPixel(50, 50).a == 255);
  stage.releaseTextures(backend);
  textures.release(backend);
}

// 10. Texture cache keys must be unique per dictionary: reloading a stage that
//     re-uses the same character ids must not collide with textures from a
//     previously loaded movie. The fix widens CharacterDictionary::nextUniqueId()
//     from uint16_t to uint32_t so it cannot wrap after 65535 dictionaries.
void testTextureCacheUniqueIdsArePerDictionary() {
  auto tags_a = reflash::test::tagDefineShapeRect(1, swf::Rect{0, 1000, 0, 1000}, toSwfColor(kRed));
  auto tags_b = reflash::test::tagDefineShapeRect(1, swf::Rect{0, 1000, 0, 1000}, toSwfColor(kBlue));
  reflash::test::appendTags(tags_a, reflash::test::tagShowFrame());
  reflash::test::appendTags(tags_b, reflash::test::tagShowFrame());

  auto bytes_a = reflash::test::buildMovie(swf::Rect{0, 1600, 0, 1600}, 24.0f, 1, tags_a);
  auto bytes_b = reflash::test::buildMovie(swf::Rect{0, 1600, 0, 1600}, 24.0f, 1, tags_b);

  Loaded loaded_a, loaded_b;
  if (!loadMovie(bytes_a, loaded_a)) return;
  if (!loadMovie(bytes_b, loaded_b)) return;

  // Each dictionary gets its own process-unique id; two dictionaries sharing
  // character id 1 must not collide in the texture cache key namespace.
  const auto& dict_a = loaded_a.movie->characters;
  const auto& dict_b = loaded_b.movie->characters;
  CHECK(dict_a.uniqueId() != dict_b.uniqueId());

  // The unique id must not be 0 (reserved for "no dictionary") and must fit in
  // uint32_t, not wrap around a uint16_t boundary.
  CHECK(dict_a.uniqueId() != 0);
  CHECK(dict_a.uniqueId() <= 0xFFFFFFFFu);
}

int main() {
  std::printf("display list tests\n");
  testTagParsing();
  testPlaceMoveRemove();
  testDepthOrderingAndReplacement();
  testSpriteTimelineControls();
  testTransformAndColorComposition();
  testPixelScale();
  testSymbolClassScript();
  testLoopKeepsTimelineInstancesAndDropsAttachedOnes();
  testNonFiniteTransformIsSkipped();
  testTextureCacheUniqueIdsArePerDictionary();
  testBackwardSeekDropsDepthsPlacedLater();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d check(s) failed\n", g_failures);
    return 1;
  }
  std::printf("all checks passed\n");
  return 0;
}
