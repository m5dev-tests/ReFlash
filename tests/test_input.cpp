#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "avm/avm1/action.h"
#include "avm/avm1/clip.h"
#include "render/displaylist.h"
#include "support/swf_builder.h"
#include "swf/reader.h"

namespace {

int g_failures = 0;

void check(bool passed, const char* expression, int line) {
  if (!passed) {
    std::fprintf(stderr, "  FAIL (line %d): %s\n", line, expression);
    ++g_failures;
  }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

using namespace reflash::test;
using reflash::avm1::Runtime;
using reflash::Stage;

std::vector<std::uint8_t> traceOf(const std::string& text) {
  std::vector<std::uint8_t> actions;
  appendTags(actions, actionPushStrings({text}));
  appendTags(actions, actionSimple(0x26));  // Trace
  return actions;
}

/// Movie with a 100x100 px button at the origin plus `script` on frame 1.
std::vector<std::uint8_t> buttonMovie(const std::vector<std::uint8_t>& script,
                                      const std::vector<std::pair<std::uint16_t,
                                                                  std::vector<std::uint8_t>>>&
                                          conditions) {
  auto tags = tagDefineShapeRect(5, swf::Rect{0, 2000, 0, 2000}, swf::Rgba{0, 0, 255, 255});
  ButtonSpec button;
  button.button_id = 20;
  button.records.emplace_back(0x01, 5, 1);  // up state
  button.records.emplace_back(0x08, 5, 1);  // hit test state
  button.conditions = conditions;
  appendTags(tags, tagDefineButton2(button));

  PlaceSpec place;
  place.depth = 1;
  place.character_id = 20;
  place.name = "btn";
  appendTags(tags, tagPlaceObject2(place));
  appendTags(tags, tagDoAction(script));
  appendTags(tags, tagShowFrame());
  return buildMovie(swf::Rect{0, 4000, 0, 4000}, 24.0f, 1, tags);
}

/// CLIPACTIONS bytes for the SWF 6+ layout the fixture movies use.
std::vector<std::uint8_t> clipActions(
    const std::vector<std::pair<std::uint32_t, std::vector<std::uint8_t>>>& records) {
  return reflash::test::clipActionBlock(records);
}

struct Fixture {
  std::optional<swf::Reader> reader;
  std::optional<reflash::MovieDefinition> movie;
  std::optional<Stage> stage;
  std::optional<Runtime> runtime;

  explicit Fixture(const std::vector<std::uint8_t>& bytes) {
    swf::Diagnostic diagnostic;
    reader = swf::Reader::open(bytes, &diagnostic);
    if (!reader) {
      std::fprintf(stderr, "  reader: %s\n", diagnostic.message.c_str());
      return;
    }
    movie = reflash::buildMovieDefinition(*reader, &diagnostic);
    if (!movie) {
      std::fprintf(stderr, "  movie: %s\n", diagnostic.message.c_str());
      return;
    }
    stage.emplace(*movie);
    runtime.emplace(*movie, *stage);
    runtime->installHooks();
    // Placements made by the Stage constructor precede the hooks, so replay
    // them to register clip actions (this also re-runs frame-1 actions).
    stage->root().rebuild();
    runtime->clearTraceLog();
  }

  bool ok() const { return runtime.has_value(); }
};

void testButtonPressAndRelease() {
  const std::vector<std::pair<std::uint16_t, std::vector<std::uint8_t>>> conditions{
      {0x0004, traceOf("press")},     // OverUpToOverDown
      {0x0008, traceOf("release")},   // OverDownToOverUp
      {0x0010, traceOf("outside")},   // OverDownToOutDown
      {0x0001, traceOf("rollOver")},  // IdleToOverUp
      {0x0002, traceOf("rollOut")},   // OverUpToIdle
  };
  Fixture fixture{buttonMovie({}, conditions)};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  auto& runtime = *fixture.runtime;

  CHECK(runtime.buttonAt(50, 50) != nullptr);
  CHECK(runtime.buttonAt(150, 50) == nullptr);

  runtime.mouseMove(50, 50);
  runtime.mouseDown();
  runtime.mouseUp();
  runtime.mouseMove(150, 50);

  const std::vector<std::string> expected{"rollOver", "press", "release", "rollOut"};
  CHECK(runtime.traceLog() == expected);
  if (runtime.traceLog() != expected) {
    for (const auto& trace : runtime.traceLog()) {
      std::fprintf(stderr, "    trace: %s\n", trace.c_str());
    }
  }

  // Releasing outside the button runs on(releaseOutside) instead.
  runtime.clearTraceLog();
  runtime.mouseMove(50, 50);
  runtime.mouseDown();
  runtime.mouseMove(200, 50);
  runtime.mouseUp();
  const std::vector<std::string> outside{"rollOver", "press", "outside"};
  CHECK(runtime.traceLog() == outside);
}

/// A movie clip carrying `onPress`/`onRollOver` handler properties, the pattern
/// SWF 5+ menu clips use instead of button conditions.
void testClipMouseHandlers() {
  // this.onPress = function() { trace("clipPress"); };
  std::vector<std::uint8_t> script;
  appendTags(script, actionPushStrings({"this"}));
  appendTags(script, actionSimple(0x1C));  // GetVariable -> this
  appendTags(script, actionPushStrings({"onRollOver"}));
  appendTags(script, actionDefineFunction("", {}, traceOf("clipOver")));
  appendTags(script, actionSimple(0x4F));  // SetMember
  appendTags(script, actionPushStrings({"this"}));
  appendTags(script, actionSimple(0x1C));
  appendTags(script, actionPushStrings({"onPress"}));
  appendTags(script, actionDefineFunction("", {}, traceOf("clipPress")));
  appendTags(script, actionSimple(0x4F));
  // this.onRollOver = function() { trace("clipOver"); };
  appendTags(script, actionPushStrings({"this"}));

  // The clip is a sprite wrapping the shape, so hit testing has to walk into it.
  auto shape_tags = tagDefineShapeRect(5, swf::Rect{0, 2000, 0, 2000},
                                       swf::Rgba{0, 0, 255, 255});
  std::vector<std::uint8_t> sprite_body;
  PlaceSpec inner;
  inner.depth = 1;
  inner.character_id = 5;
  appendTags(sprite_body, tagPlaceObject2(inner));
  appendTags(sprite_body, tagShowFrame());
  auto tags = shape_tags;
  appendTags(tags, tagDefineSprite(30, 1, sprite_body));

  PlaceSpec place;
  place.depth = 1;
  place.character_id = 30;
  place.name = "menu";
  appendTags(tags, tagPlaceObject2(place));
  appendTags(tags, tagDoAction(script));
  appendTags(tags, tagShowFrame());

  Fixture fixture{buildMovie(swf::Rect{0, 4000, 0, 4000}, 24.0f, 1, tags)};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  auto& runtime = *fixture.runtime;
  runtime.runFrameActions(fixture.stage->root(), fixture.movie->frames[0]);

  runtime.clearTraceLog();
  runtime.mouseMove(50, 50);  // inside the 100x100 clip
  runtime.mouseDown();
  runtime.mouseUp();
  runtime.mouseMove(300, 300);  // outside: roll-out only
  const std::vector<std::string> expected{"clipOver", "clipPress"};
  CHECK(runtime.traceLog() == expected);
  if (runtime.traceLog() != expected) {
    for (const auto& trace : runtime.traceLog()) {
      std::fprintf(stderr, "    trace: %s\n", trace.c_str());
    }
  }
}

void testClipEventsAndKeyState() {
  // onClipEvent(mouseDown/keyDown/keyUp) handlers on the button instance.
  std::vector<std::uint8_t> script;
  appendTags(script, actionPushStrings({"root"}));
  appendTags(script, actionSimple(0x26));

  auto tags = tagDefineShapeRect(5, swf::Rect{0, 2000, 0, 2000}, swf::Rgba{0, 0, 255, 255});
  PlaceSpec place;
  place.depth = 1;
  place.character_id = 5;
  place.name = "target";
  place.clip_actions = clipActions({
      {swf::ClipEventMouseDown, traceOf("clipMouseDown")},
      {swf::ClipEventKeyDown, traceOf("clipKeyDown")},
      {swf::ClipEventKeyUp, traceOf("clipKeyUp")},
  });
  appendTags(tags, tagPlaceObject2(place));
  appendTags(tags, tagDoAction(script));
  appendTags(tags, tagShowFrame());

  // Frame 1 also checks Key.isDown(32) after the press below.
  Fixture fixture{buildMovie(swf::Rect{0, 4000, 0, 4000}, 24.0f, 1, tags)};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  auto& runtime = *fixture.runtime;
  runtime.runFrameActions(fixture.stage->root(), fixture.movie->frames[0]);

  runtime.mouseMove(10, 10);
  runtime.mouseDown();
  runtime.mouseUp();
  runtime.keyDown(32);
  CHECK(runtime.isKeyDown(32));
  CHECK(runtime.lastKeyCode() == 32);
  runtime.keyUp(32);
  CHECK(!runtime.isKeyDown(32));

  const std::vector<std::string> expected{"root", "clipMouseDown", "clipKeyDown", "clipKeyUp"};
  CHECK(runtime.traceLog() == expected);
  if (runtime.traceLog() != expected) {
    for (const auto& trace : runtime.traceLog()) {
      std::fprintf(stderr, "    trace: %s\n", trace.c_str());
    }
  }
  CHECK(runtime.warnings().empty());
  for (const auto& warning : runtime.warnings()) {
    std::fprintf(stderr, "    %s\n", warning.c_str());
  }
}

void testKeyObjectAndMouseCoordinates() {
  std::vector<std::uint8_t> script;

  // _root.onKeyDown = function() { trace(Key.isDown(65)) }
  std::vector<std::uint8_t> body;
  appendTags(body, actionPushInts({65}));
  appendTags(body, actionPushInts({1}));
  appendTags(body, actionPushStrings({"Key"}));
  appendTags(body, actionSimple(0x1C));  // GetVariable
  appendTags(body, actionPushStrings({"isDown"}));
  appendTags(body, actionSimple(0x52));  // CallMethod
  appendTags(body, actionSimple(0x26));  // Trace
  appendTags(script, actionPushStrings({"_root"}));
  appendTags(script, actionSimple(0x1C));
  appendTags(script, actionPushStrings({"onKeyDown"}));
  appendTags(script, actionDefineFunction("", {}, body));
  appendTags(script, actionSimple(0x4F));  // SetMember

  // Key.addListener(_root): argument, arg count, object, then the name.
  appendTags(script, actionPushStrings({"_root"}));
  appendTags(script, actionSimple(0x1C));
  appendTags(script, actionPushInts({1}));
  appendTags(script, actionPushStrings({"Key"}));
  appendTags(script, actionSimple(0x1C));
  appendTags(script, actionPushStrings({"addListener"}));
  appendTags(script, actionSimple(0x52));  // CallMethod

  // trace(_root._xmouse)
  appendTags(script, actionPushStrings({"_root._xmouse"}));
  appendTags(script, actionSimple(0x1C));
  appendTags(script, actionSimple(0x26));

  auto tags = tagDefineShapeRect(5, swf::Rect{0, 2000, 0, 2000}, swf::Rgba{0, 255, 0, 255});
  PlaceSpec place;
  place.depth = 1;
  place.character_id = 5;
  appendTags(tags, tagPlaceObject2(place));
  appendTags(tags, tagDoAction(script));
  appendTags(tags, tagShowFrame());

  Fixture fixture{buildMovie(swf::Rect{0, 4000, 0, 4000}, 24.0f, 1, tags)};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  auto& runtime = *fixture.runtime;
  runtime.setMousePosition(42, 24);
  runtime.runFrameActions(fixture.stage->root(), fixture.movie->frames[0]);
  const std::vector<std::string> mouse{"42"};
  CHECK(runtime.traceLog() == mouse);
  if (runtime.traceLog() != mouse) {
    for (const auto& trace : runtime.traceLog()) {
      std::fprintf(stderr, "    trace: %s\n", trace.c_str());
    }
  }

  // The listener sees the key state at dispatch time.
  runtime.clearTraceLog();
  runtime.keyDown(65);
  const std::vector<std::string> pressed{"true"};
  CHECK(runtime.traceLog() == pressed);
  if (runtime.traceLog() != pressed) {
    for (const auto& trace : runtime.traceLog()) {
      std::fprintf(stderr, "    trace: %s\n", trace.c_str());
    }
  }
  CHECK(runtime.warnings().empty());
  for (const auto& warning : runtime.warnings()) {
    std::fprintf(stderr, "    %s\n", warning.c_str());
  }
}

}  // namespace

int main() {
  testButtonPressAndRelease();
  testClipMouseHandlers();
  testClipEventsAndKeyState();
  testKeyObjectAndMouseCoordinates();

  if (g_failures == 0) {
    std::printf("input: all checks passed\n");
    return 0;
  }
  std::fprintf(stderr, "input: %d check(s) failed\n", g_failures);
  return 1;
}
