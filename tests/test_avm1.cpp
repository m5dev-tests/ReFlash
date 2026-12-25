#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "avm/avm1/action.h"
#include "avm/avm1/clip.h"
#include "render/displaylist.h"
#include "support/swf_builder.h"
#include "swf/action_tags.h"
#include "swf/display_tags.h"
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

/// Fails like CHECK but prints the runtime's warnings first, so interpreter
/// failures point at the action that broke.
void checkNoWarnings(const reflash::avm1::Runtime& runtime, int line) {
  if (!runtime.warnings().empty()) {
    std::fprintf(stderr, "  FAIL (line %d): unexpected warnings\n", line);
    for (const auto& warning : runtime.warnings()) {
      std::fprintf(stderr, "    %s\n", warning.c_str());
    }
    ++g_failures;
  }
}

using reflash::CharacterId;
using reflash::MovieDefinition;
using reflash::Stage;
using namespace reflash::test;

// --- fixtures --------------------------------------------------------------

/// Parses `movie_bytes` into a definition and a stage, keeping the reader alive.
struct Fixture {
  std::optional<swf::Reader> reader;
  std::optional<MovieDefinition> movie;
  std::optional<Stage> stage;

  explicit Fixture(const std::vector<std::uint8_t>& bytes) {
    swf::Diagnostic diagnostic;
    reader = swf::Reader::open(bytes, &diagnostic);
    if (!reader) {
      std::fprintf(stderr, "  reader: %s\n", diagnostic.message.c_str());
      return;
    }
    movie = reflash::buildMovieDefinition(*reader);
    if (!movie) {
      return;
    }
    stage.emplace(*movie);
  }

  bool ok() const { return movie.has_value() && stage.has_value(); }
};

swf::Matrix translate(float x, float y) {
  swf::Matrix matrix;
  matrix.translate_x = x;
  matrix.translate_y = y;
  return matrix;
}

// --- action parsing --------------------------------------------------------

void testDoActionParsing() {
  // DoAction with a Push of one string, then Stop.
  auto actions = actionPushStrings({"hello"});
  appendTags(actions, actionSimple(0x07));  // ActionStop
  auto tags = tagDoAction(actions);
  appendTags(tags, tagShowFrame());
  const auto movie = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  Fixture fixture{movie};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  const auto& frames = fixture.movie->frames;
  CHECK(frames.size() == 1);
  if (frames.empty()) {
    return;
  }
  CHECK(frames[0].actions.size() == 1);
  CHECK(frames[0].actions[0] == actions);
}

void testClipActionsParsing() {
  // PlaceObject2 on a shape with an onLoad handler that stops the clip.
  const auto shape_tags = tagDefineShapeRect(2, swf::Rect{0, 2000, 0, 2000},
                                             swf::Rgba{0, 0, 255, 255});
  auto place_spec = PlaceSpec{};
  place_spec.depth = 1;
  place_spec.character_id = 2;
  place_spec.clip_actions =
      clipActionBlock({{swf::ClipEventLoad, actionSimple(0x07)},
                       {swf::ClipEventEnterFrame, actionPushStrings({"tick"})}});
  auto tags = shape_tags;
  appendTags(tags, tagPlaceObject2(place_spec));
  appendTags(tags, tagShowFrame());

  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  const auto& frames = fixture.movie->frames;
  CHECK(!frames.empty());
  if (frames.empty() || frames[0].ops.empty()) {
    return;
  }
  const auto& place = frames[0].ops.front().place;
  CHECK(place.clip_actions.size() == 2);
  if (place.clip_actions.size() != 2) {
    return;
  }
  CHECK(place.clip_actions[0].events == swf::ClipEventLoad);
  CHECK(place.clip_actions[1].events == swf::ClipEventEnterFrame);
  CHECK(place.clip_actions[1].actions == actionPushStrings({"tick"}));
}

void testButtonParsing() {
  // DefineButton2 with up/over/down records and a press handler.
  ButtonSpec spec;
  spec.button_id = 5;
  spec.records = {
      {swf::ButtonStateUp, 2, 1},
      {swf::ButtonStateOver, 3, 1},
      {swf::ButtonStateDown, 4, 1},
      {swf::ButtonStateHitTest, 2, 2},
  };
  spec.conditions = {{swf::ButtonOverUpToOverDown, actionSimple(0x07)}};
  auto tags = tagDefineShapeRect(2, swf::Rect{0, 2000, 0, 2000}, swf::Rgba{255, 0, 0, 255});
  appendTags(tags, tagDefineShapeRect(3, swf::Rect{0, 2000, 0, 2000}, swf::Rgba{0, 255, 0, 255}));
  appendTags(tags, tagDefineShapeRect(4, swf::Rect{0, 2000, 0, 2000}, swf::Rgba{0, 0, 255, 255}));
  appendTags(tags, tagDefineButton2(spec));
  appendTags(tags, tagShowFrame());

  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  const auto* button = fixture.movie->characters.findButton(5);
  CHECK(button != nullptr);
  if (button == nullptr) {
    return;
  }
  CHECK(button->records.size() == 4);
  CHECK(button->conditions.size() == 1);
  if (!button->conditions.empty()) {
    CHECK(button->conditions[0].conditions == swf::ButtonOverUpToOverDown);
    CHECK(button->conditions[0].actions == actionSimple(0x07));
  }
}

/// ActionPush of one type-6 double, given its raw little-endian bit pattern.
std::vector<std::uint8_t> actionPushDoubleBits(std::uint64_t bits) {
  std::vector<std::uint8_t> out{0x96, 0x09, 0x00, 0x06};
  for (int i = 0; i < 8; ++i) {
    out.push_back(static_cast<std::uint8_t>((bits >> (8 * i)) & 0xFFu));
  }
  return out;
}

std::uint64_t doubleBits(double value) {
  std::uint64_t bits = 0;
  static_assert(sizeof bits == sizeof value);
  std::memcpy(&bits, &value, sizeof bits);
  return bits;
}

// --- interpreter -----------------------------------------------------------

void testInterpreterArithmetic() {
  auto tags = tagDefineShapeRect(2, swf::Rect{0, 2000, 0, 2000}, swf::Rgba{0, 0, 0, 255});
  auto actions = actionPushStrings({"x"});
  appendTags(actions, actionPushInts({7, 5}));
  appendTags(actions, actionSimple(0x47));  // Add2
  appendTags(actions, actionSimple(0x1D));  // SetVariable
  auto body = tagDoAction(actions);
  appendTags(tags, body);
  appendTags(tags, tagShowFrame());
  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);

  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.installHooks();
  fixture.stage->root().rebuild();

  const auto& frame = fixture.movie->frames[0];
  CHECK(frame.actions.size() == 1);
  runtime.runFrameActions(fixture.stage->root(), frame);
  checkNoWarnings(runtime, __LINE__);

  const auto value = runtime.getMember(runtime.clipValue(fixture.stage->root()), "x");
  CHECK(value.isNumber());
  CHECK(value.asDouble() == 12.0);
}

/// Runs `comparison` against 1 and 2, tracing "taken" only when it holds.
std::size_t runBranchTrace(std::uint8_t comparison) {
  const auto trace_taken = actionPushStrings({"taken"});
  std::vector<std::uint8_t> actions;
  appendTags(actions, actionPushInts({1, 2}));
  appendTags(actions, actionSimple(comparison));
  // If: jump into the then-block; the Jump after it skips the block otherwise.
  appendTags(actions, actionBranch(0x9D, 5));
  appendTags(actions, actionBranch(0x99, static_cast<std::int16_t>(trace_taken.size() + 1)));
  appendTags(actions, trace_taken);
  appendTags(actions, actionSimple(0x26));  // Trace (pops the value)

  auto tags = tagDoAction(actions);
  appendTags(tags, tagShowFrame());
  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return 0;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.runFrameActions(fixture.stage->root(), fixture.movie->frames[0]);
  checkNoWarnings(runtime, __LINE__);
  if (!runtime.traceLog().empty()) {
    CHECK(runtime.traceLog()[0] == "taken");
  }
  return runtime.traceLog().size();
}

void testInterpreterBranch() {
  CHECK(runBranchTrace(0x48) == 1);  // 1 < 2 holds
  CHECK(runBranchTrace(0x67) == 0);  // 1 > 2 does not
}

void testInterpreterFunction() {
  // function add(a, b) { return a + b } trace(add(2, 3))
  std::vector<std::uint8_t> body;
  appendTags(body, actionPushStrings({"a"}));
  appendTags(body, actionSimple(0x1C));  // GetVariable
  appendTags(body, actionPushStrings({"b"}));
  appendTags(body, actionSimple(0x1C));  // GetVariable
  appendTags(body, actionSimple(0x47));  // Add2
  appendTags(body, actionSimple(0x3E));  // Return

  std::vector<std::uint8_t> actions;
  appendTags(actions, actionDefineFunction("add", {"a", "b"}, body));
  appendTags(actions, actionSimple(0x17));  // Pop the function value
  // Stack for CallFunction: arg1, arg2, numArgs, name.
  appendTags(actions, actionPushInts({2, 3}));
  appendTags(actions, actionPushInts({2}));
  appendTags(actions, actionPushStrings({"add"}));
  appendTags(actions, actionSimple(0x3D));  // CallFunction
  appendTags(actions, actionSimple(0x26));  // Trace (pops the result)

  auto tags = tagDoAction(actions);
  appendTags(tags, tagShowFrame());
  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.runFrameActions(fixture.stage->root(), fixture.movie->frames[0]);
  checkNoWarnings(runtime, __LINE__);
  CHECK(runtime.traceLog().size() == 1);
  if (!runtime.traceLog().empty()) {
    CHECK(runtime.traceLog()[0] == "5");
  }
}

void testInterpreterFunction2Registers() {
  // DefineFunction2 with the parameter preloaded into register 1, plus a local
  // register slot, matching what Flash emits for real movies.
  std::vector<std::uint8_t> body;
  appendTags(body, actionWithPayload(0x96, {0x04, 0x01}));  // Push register 1
  appendTags(body, actionPushInts({2}));
  appendTags(body, actionSimple(0x47));  // Add2
  appendTags(body, actionSimple(0x3E));  // Return

  std::vector<std::uint8_t> actions;
  appendTags(actions, actionDefineFunction2("double", {{1, "n"}}, 2, 0x0000, body));
  appendTags(actions, actionSimple(0x17));  // Pop the function value
  // Stack for CallFunction: arg1, numArgs, name.
  appendTags(actions, actionPushInts({20}));
  appendTags(actions, actionPushInts({1}));
  appendTags(actions, actionPushStrings({"double"}));
  appendTags(actions, actionSimple(0x3D));  // CallFunction
  appendTags(actions, actionSimple(0x26));  // Trace

  auto tags = tagDoAction(actions);
  appendTags(tags, tagShowFrame());
  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.runFrameActions(fixture.stage->root(), fixture.movie->frames[0]);
  checkNoWarnings(runtime, __LINE__);
  CHECK(runtime.traceLog().size() == 1);
  if (!runtime.traceLog().empty()) {
    CHECK(runtime.traceLog()[0] == "22");
  }
}

void testFunctionBodyUsesDefiningConstantPool() {
  // A function body resolves pooled strings against the pool of the script that
  // defined it, and PreloadThis puts the clip in register 1.
  std::vector<std::uint8_t> body;
  appendTags(body, actionWithPayload(0x96, {0x04, 0x01}));  // register 1
  appendTags(body, actionPushConstants({0}));  // pooled "hit"
  appendTags(body, actionWithPayload(0x96, {0x05, 0x01}));  // true
  appendTags(body, actionSimple(0x4F));  // SetMember

  std::vector<std::uint8_t> actions;
  appendTags(actions, actionConstantPool({"hit", "mark"}));
  appendTags(actions, actionDefineFunction2("mark", {}, 2, 0x0001, body));
  appendTags(actions, actionSimple(0x17));  // Pop the function value
  // CallFunction stack: numArgs, name.
  appendTags(actions, actionPushInts({0}));
  appendTags(actions, actionPushStrings({"mark"}));
  appendTags(actions, actionSimple(0x3D));  // CallFunction
  appendTags(actions, actionSimple(0x17));  // Pop the result
  appendTags(actions, actionPushStrings({"this"}));
  appendTags(actions, actionSimple(0x1C));  // GetVariable
  appendTags(actions, actionPushStrings({"hit"}));
  appendTags(actions, actionSimple(0x4E));  // GetMember
  appendTags(actions, actionSimple(0x26));  // Trace

  auto tags = tagDoAction(actions);
  appendTags(tags, tagShowFrame());
  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.runFrameActions(fixture.stage->root(), fixture.movie->frames[0]);
  checkNoWarnings(runtime, __LINE__);
  CHECK(runtime.traceLog().size() == 1);
  if (!runtime.traceLog().empty()) {
    CHECK(runtime.traceLog()[0] == "true");
  }
}

void testClipHandlerRegistersFollowRoleOrder() {
  // A handler defined with PreloadThis/PreloadArguments preloads this, _root and
  // _parent into registers 1..3; one that suppresses `this` starts at _parent.
  // The inner clip tags every candidate object so the body can report which one
  // each register actually holds.
  const auto member_trace = [](std::uint8_t slot) {
    std::vector<std::uint8_t> body;
    appendTags(body, actionWithPayload(0x96, {0x04, slot}));  // Push register
    appendTags(body, actionPushStrings({"marker"}));
    appendTags(body, actionSimple(0x4E));  // GetMember
    appendTags(body, actionSimple(0x26));  // Trace
    return body;
  };

  std::vector<std::uint8_t> full_body;
  for (std::uint8_t slot = 1; slot <= 3; ++slot) {
    const auto piece = member_trace(slot);
    full_body.insert(full_body.end(), piece.begin(), piece.end());
  }

  std::vector<std::uint8_t> parent_body;
  appendTags(parent_body, actionWithPayload(0x96, {0x04, 0x01}));
  appendTags(parent_body, actionPushStrings({"marker"}));
  appendTags(parent_body, actionSimple(0x4E));
  appendTags(parent_body, actionSimple(0x26));

  const auto build_script = [](std::uint16_t flags, std::uint8_t registers,
                               const std::vector<std::uint8_t>& body) {
    std::vector<std::uint8_t> script;
    for (const auto& [path, value] : std::vector<std::pair<std::string, std::string>>{
             {"this", "inner"}, {"_parent", "outer"}, {"_root", "root"}}) {
      appendTags(script, actionPushStrings({path}));
      appendTags(script, actionSimple(0x1C));  // GetVariable
      appendTags(script, actionPushStrings({"marker", value}));
      appendTags(script, actionSimple(0x4F));  // SetMember
    }
    appendTags(script, actionDefineFunction2("probe", {}, registers, flags, body));
    appendTags(script, actionSimple(0x17));  // Pop the function value
    appendTags(script, actionPushInts({0}));
    appendTags(script, actionPushStrings({"probe"}));
    appendTags(script, actionSimple(0x3D));  // CallFunction
    appendTags(script, actionSimple(0x17));  // Pop the result
    auto tags = tagDoAction(script);
    appendTags(tags, tagShowFrame());
    return tags;
  };

  const auto build_movie = [&](std::uint16_t flags, std::uint8_t registers,
                               const std::vector<std::uint8_t>& body) {
    auto tags = tagDefineSprite(10, 1, build_script(flags, registers, body));
    PlaceSpec place_inner{};
    place_inner.depth = 1;
    place_inner.character_id = 10;
    auto outer_tags = tagPlaceObject2(place_inner);
    appendTags(outer_tags, tagShowFrame());
    appendTags(tags, tagDefineSprite(11, 1, outer_tags));
    PlaceSpec place_outer{};
    place_outer.depth = 1;
    place_outer.character_id = 11;
    appendTags(tags, tagPlaceObject2(place_outer));
    appendTags(tags, tagShowFrame());
    return buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  };

  {
    // PreloadThis | SuppressSuper | SuppressArguments | PreloadArguments |
    // SuppressThis: this -> 1, _root -> 2, _parent -> 3.
    Fixture fixture{build_movie(0x00E9, 4, full_body)};
    CHECK(fixture.ok());
    if (fixture.ok()) {
      reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
      runtime.startPlayback();
      fixture.stage->advanceFrame();
      checkNoWarnings(runtime, __LINE__);
      const auto& log = runtime.traceLog();
      CHECK(log.size() >= 3);
      if (log.size() >= 3) {
        CHECK(log[0] == "inner");
        CHECK(log[1] == "root");
        CHECK(log[2] == "outer");
      }
    }
  }
  {
    // PreloadParent | SuppressSuper | SuppressArguments | SuppressThis: the
    // suppressed `this` frees register 1 for _parent.
    Fixture fixture{build_movie(0x00AA, 2, parent_body)};
    CHECK(fixture.ok());
    if (fixture.ok()) {
      reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
      runtime.startPlayback();
      fixture.stage->advanceFrame();
      fixture.stage->advanceFrame();
      checkNoWarnings(runtime, __LINE__);
      const auto& log = runtime.traceLog();
      CHECK(!log.empty());
      if (!log.empty()) {
        CHECK(log[0] == "outer");
      }
    }
  }
}

void testInterpreterMembersAndArrays() {
  // obj = {}; obj.n = 4; arr = [obj.n, 1]
  std::vector<std::uint8_t> actions;
  appendTags(actions, actionPushStrings({"obj"}));
  appendTags(actions, actionInitObject(0));
  appendTags(actions, actionSimple(0x1D));  // SetVariable
  appendTags(actions, actionPushStrings({"obj"}));
  appendTags(actions, actionSimple(0x1C));  // GetVariable
  appendTags(actions, actionPushStrings({"n"}));
  appendTags(actions, actionPushInts({4}));
  appendTags(actions, actionSimple(0x4F));  // SetMember
  appendTags(actions, actionPushInts({4, 1}));
  appendTags(actions, actionInitArray(2));
  appendTags(actions, actionSimple(0x17));  // Pop

  auto tags = tagDoAction(actions);
  appendTags(tags, tagShowFrame());
  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.runFrameActions(fixture.stage->root(), fixture.movie->frames[0]);
  checkNoWarnings(runtime, __LINE__);

  const auto object = runtime.getMember(runtime.clipValue(fixture.stage->root()), "obj");
  CHECK(object.isObject());
  const auto member = runtime.getMember(object, "n");
  CHECK(member.isNumber());
  CHECK(member.asDouble() == 4.0);
}

// --- runtime ---------------------------------------------------------------

void testRuntimeStopsTimeline() {
  // A one-frame movie whose DoAction calls stop().
  auto tags = tagDefineShapeRect(2, swf::Rect{0, 2000, 0, 2000}, swf::Rgba{9, 9, 9, 255});
  auto place_spec = PlaceSpec{};
  place_spec.depth = 1;
  place_spec.character_id = 2;
  appendTags(tags, tagPlaceObject2(place_spec));
  // CallMethod: arg count, object (_root), then the method name.
  std::vector<std::uint8_t> actions = actionPushInts({0});
  appendTags(actions, actionPushStrings({"_root"}));
  appendTags(actions, actionSimple(0x1C));  // GetVariable
  appendTags(actions, actionPushStrings({"stop"}));
  appendTags(actions, actionSimple(0x52));  // CallMethod
  appendTags(tags, tagDoAction(actions));
  appendTags(tags, tagShowFrame());

  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.installHooks();
  fixture.stage->root().rebuild();
  fixture.stage->root().play();
  CHECK(fixture.stage->root().isPlaying());
  runtime.runFrameActions(fixture.stage->root(), fixture.movie->frames[0]);
  checkNoWarnings(runtime, __LINE__);
  CHECK(!fixture.stage->root().isPlaying());
}

void testSelfReferencingGotoDoesNotRecurse() {
  // A frame whose action gotos its own frame: Flash replays it over time, so the
  // seek must not recurse into itself (that used to blow the stack).
  auto tags = tagDefineShapeRect(2, swf::Rect{0, 2000, 0, 2000}, swf::Rgba{9, 9, 9, 255});
  PlaceSpec place_spec{};
  place_spec.depth = 1;
  place_spec.character_id = 2;
  appendTags(tags, tagPlaceObject2(place_spec));
  appendTags(tags, tagShowFrame());

  // this.gotoAndPlay(2) on frame 2.
  std::vector<std::uint8_t> actions = actionPushInts({2, 1});
  appendTags(actions, actionPushStrings({"this"}));
  appendTags(actions, actionSimple(0x1C));  // GetVariable
  appendTags(actions, actionPushStrings({"gotoAndPlay"}));
  appendTags(actions, actionSimple(0x52));  // CallMethod
  appendTags(tags, tagDoAction(actions));
  appendTags(tags, tagShowFrame());

  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 2, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.installHooks();
  auto& root = fixture.stage->root();
  root.rebuild();
  CHECK(root.currentFrame() == 1);
  runtime.runFrameActions(root, fixture.movie->frames[0]);
  fixture.stage->advanceFrame();  // enters frame 2, whose action gotos frame 2
  checkNoWarnings(runtime, __LINE__);
  CHECK(root.currentFrame() == 2);
  CHECK(root.isPlaying());
  // A goto to the frame already playing is a no-op, so the clip keeps cycling
  // instead of recursing.
  for (int tick = 0; tick < 6; ++tick) {
    fixture.stage->advanceFrame();
    CHECK(root.currentFrame() == 1 || root.currentFrame() == 2);
  }
  checkNoWarnings(runtime, __LINE__);
  CHECK(root.isPlaying());
}

void testScriptOnEnterFrameTicks() {
  // this.onEnterFrame = function () { count = 1; };
  // Handlers installed from script tick once per frame; without that the
  // hoshi1 preloader waits forever for a progress check that never runs.
  std::vector<std::uint8_t> body = actionPushStrings({"count"});
  appendTags(body, actionPushInts({1}));
  appendTags(body, actionSimple(0x1D));  // SetVariable

  const auto body_size = static_cast<std::uint16_t>(body.size());
  std::vector<std::uint8_t> actions = actionPushStrings({"this"});
  appendTags(actions, actionSimple(0x1C));  // GetVariable
  appendTags(actions, actionPushStrings({"onEnterFrame"}));
  // DefineFunction2: empty name, no parameters, one register. The body follows
  // the header rather than living inside the action length.
  appendTags(actions, actionWithPayload(0x8E, {0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
                                               static_cast<std::uint8_t>(body_size & 0xFF),
                                               static_cast<std::uint8_t>(body_size >> 8)}));
  appendTags(actions, body);
  appendTags(actions, actionSimple(0x4F));  // SetMember

  auto tags = tagDoAction(actions);
  appendTags(tags, tagShowFrame());
  appendTags(tags, tagShowFrame());

  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 2, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.installHooks();
  auto& root = fixture.stage->root();
  root.rebuild();
  runtime.runFrameActions(root, fixture.movie->frames[0]);
  checkNoWarnings(runtime, __LINE__);
  CHECK(runtime.getVariable("count", {}, reflash::Atom::undefined()).isUndefined());

  for (int tick = 0; tick < 2; ++tick) {
    fixture.stage->advanceFrame();
  }
  checkNoWarnings(runtime, __LINE__);
  // The only writer of `count` is the installed handler, so a value here means
  // the runtime ticked it.
  const reflash::Atom count = runtime.getVariable("count", {}, runtime.clipValue(root));
  CHECK(count.toNumber() == 1.0);
}

void testScriptOnEnterFrameTicksWhenStopped() {
  // stop(); this.onEnterFrame = function () { count = 1; };
  // The hoshi1 select screen parks the root at frame 20 and waits on an
  // onEnterFrame handler: a stopped clip must still tick it.
  std::vector<std::uint8_t> body = actionPushStrings({"count"});
  appendTags(body, actionPushInts({1}));
  appendTags(body, actionSimple(0x1D));  // SetVariable

  const auto body_size = static_cast<std::uint16_t>(body.size());
  std::vector<std::uint8_t> actions = actionPushStrings({"this"});
  appendTags(actions, actionSimple(0x1C));  // GetVariable
  appendTags(actions, actionPushStrings({"onEnterFrame"}));
  appendTags(actions, actionWithPayload(0x8E, {0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
                                               static_cast<std::uint8_t>(body_size & 0xFF),
                                               static_cast<std::uint8_t>(body_size >> 8)}));
  appendTags(actions, body);
  appendTags(actions, actionSimple(0x4F));  // SetMember
  appendTags(actions, actionSimple(0x07));  // Stop

  auto tags = tagDoAction(actions);
  appendTags(tags, tagShowFrame());
  appendTags(tags, tagShowFrame());

  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 2, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.installHooks();
  auto& root = fixture.stage->root();
  root.rebuild();
  runtime.runFrameActions(root, fixture.movie->frames[0]);
  checkNoWarnings(runtime, __LINE__);
  CHECK(!root.isPlaying());
  CHECK(runtime.getVariable("count", {}, runtime.clipValue(root)).isUndefined());

  for (int tick = 0; tick < 2; ++tick) {
    fixture.stage->advanceFrame();
    CHECK(root.currentFrame() == 1);
  }
  checkNoWarnings(runtime, __LINE__);
  CHECK(runtime.getVariable("count", {}, runtime.clipValue(root)).toNumber() == 1.0);
}

void testAttachedClipTicksAndRunsLaterFrames() {
  // attachMovie("sym", "inst", 3) must behave like a timeline instance: its
  // later frames' actions run and its onEnterFrame handlers tick. hoshi1 parks
  // the loading screen on an attached clip's handler, so without the hook the
  // player never leaves the select screen.
  // Sprite frame 1: count = count + 1; stop(); frame 2: done = 1;
  std::vector<std::uint8_t> frame_one = actionPushStrings({"count"});
  appendTags(frame_one, actionPushInts({1}));
  appendTags(frame_one, actionSimple(0x1D));  // SetVariable
  appendTags(frame_one, actionSimple(0x07));  // Stop

  std::vector<std::uint8_t> sprite_tags = tagDoAction(frame_one);
  appendTags(sprite_tags, tagShowFrame());
  std::vector<std::uint8_t> frame_two = actionPushStrings({"done"});
  appendTags(frame_two, actionPushInts({1}));
  appendTags(frame_two, actionSimple(0x1D));  // SetVariable
  appendTags(sprite_tags, tagDoAction(frame_two));
  appendTags(sprite_tags, tagShowFrame());

  auto tags = tagDefineSprite(7, 2, sprite_tags);
  appendTags(tags, tagExportAssets({{7, "sym"}}));
  appendTags(tags, tagShowFrame());

  const auto bytes = buildMovie(swf::Rect{0, 0, 100, 100}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.installHooks();
  auto& root = fixture.stage->root();
  root.rebuild();
  runtime.runFrameActions(root, fixture.movie->frames[0]);

  const auto attached = runtime.attachMovie(root, "sym", "inst", 3);
  checkNoWarnings(runtime, __LINE__);
  CHECK(attached.isObject());
  auto* clip = dynamic_cast<reflash::MovieClipObject*>(runtime.resolveClip(attached));
  CHECK(clip != nullptr);
  if (clip == nullptr) {
    return;
  }
  CHECK(clip->totalFrames() == 2);
  // Frame 1 waits for the next tick, so the attaching script can seed the
  // instance first (hoshi1 sets ix/iy right after attachMovie and block_piece's
  // frame 1 reads them).
  CHECK(runtime.getVariable("count", {}, attached).isUndefined());
  CHECK(clip->frameScriptHook() != nullptr);

  // A stopped attached clip still ticks; play() lets it reach frame 2, whose
  // actions only run because the frame-script hook was installed.
  fixture.stage->advanceFrame();
  CHECK(clip->currentFrame() == 1);
  CHECK(runtime.getVariable("count", {}, attached).toNumber() == 1.0);
  clip->play();
  fixture.stage->advanceFrame();
  checkNoWarnings(runtime, __LINE__);
  CHECK(clip->currentFrame() == 2);
  CHECK(runtime.getVariable("done", {}, attached).toNumber() == 1.0);
}

std::vector<std::uint8_t> pushClipProperty(std::string_view path, int index) {
  std::vector<std::uint8_t> code = actionPushStrings({std::string{path}});
  appendTags(code, actionPushInts({index}));
  appendTags(code, actionSimple(0x22));  // GetProperty
  return code;
}

void testGetPropertyResolvesTargetPaths() {
  // hoshi1's loading bar loops with `this.gotoAndPlay(_currentframe - 1)`,
  // which the compiler emits as GetProperty("", 4). Property targets are target
  // paths, so "" must name the clip running the script and "_root.inst" the
  // clip at that path; resolving neither to a clip made the frame number NaN.
  std::vector<std::uint8_t> sprite_tags = tagShowFrame();
  std::vector<std::uint8_t> frame_two = pushClipProperty("", 4);
  appendTags(frame_two, actionSimple(0x26));  // Trace
  appendTags(frame_two, pushClipProperty("_root.inst", 4));
  appendTags(frame_two, actionSimple(0x26));  // Trace
  appendTags(sprite_tags, tagDoAction(frame_two));
  appendTags(sprite_tags, tagShowFrame());

  auto tags = tagDefineSprite(7, 2, sprite_tags);
  appendTags(tags, tagExportAssets({{7, "sym"}}));
  appendTags(tags, tagShowFrame());

  const auto bytes = buildMovie(swf::Rect{0, 0, 100, 100}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.installHooks();
  auto& root = fixture.stage->root();
  root.rebuild();
  runtime.runFrameActions(root, fixture.movie->frames[0]);

  const auto attached = runtime.attachMovie(root, "sym", "inst", 3);
  auto* clip = dynamic_cast<reflash::MovieClipObject*>(runtime.resolveClip(attached));
  CHECK(clip != nullptr);
  if (clip == nullptr) {
    return;
  }
  fixture.stage->advanceFrame();  // deferred frame 1
  checkNoWarnings(runtime, __LINE__);
  CHECK(clip->currentFrame() == 1);
  fixture.stage->advanceFrame();
  checkNoWarnings(runtime, __LINE__);
  CHECK(clip->currentFrame() == 2);
  CHECK(runtime.traceLog().size() == 2);
  if (runtime.traceLog().size() == 2) {
    CHECK(runtime.traceLog()[0] == "2");
    CHECK(runtime.traceLog()[1] == "2");
  }
}

void testScriptGotoAndPlayFromCurrentFrame() {
  // The loading bar's frame 2 is `this.gotoAndPlay(_currentframe - 1)`: it
  // polls frame 1 until the load finishes. NaN there restarts the wrong frame.
  std::vector<std::uint8_t> sprite_tags = tagShowFrame();
  std::vector<std::uint8_t> frame_two = pushClipProperty("", 4);
  appendTags(frame_two, actionSimple(0x4C));            // PushDuplicate
  appendTags(frame_two, actionSimple(0x26));            // Trace
  appendTags(frame_two, actionPushInts({1}));
  appendTags(frame_two, actionSimple(0x0B));            // Subtract
  appendTags(frame_two, actionPushInts({1}));           // one argument
  appendTags(frame_two, actionPushStrings({"this"}));
  appendTags(frame_two, actionSimple(0x1C));            // GetVariable
  appendTags(frame_two, actionPushStrings({"gotoAndPlay"}));
  appendTags(frame_two, actionSimple(0x52));            // CallMethod
  appendTags(frame_two, actionSimple(0x17));            // Pop
  appendTags(sprite_tags, tagDoAction(frame_two));
  appendTags(sprite_tags, tagShowFrame());
  appendTags(sprite_tags, tagShowFrame());

  auto tags = tagDefineSprite(7, 3, sprite_tags);
  appendTags(tags, tagExportAssets({{7, "sym"}}));
  appendTags(tags, tagShowFrame());

  const auto bytes = buildMovie(swf::Rect{0, 0, 100, 100}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.installHooks();
  auto& root = fixture.stage->root();
  root.rebuild();
  runtime.runFrameActions(root, fixture.movie->frames[0]);

  const auto attached = runtime.attachMovie(root, "sym", "loop", 3);
  auto* clip = dynamic_cast<reflash::MovieClipObject*>(runtime.resolveClip(attached));
  CHECK(clip != nullptr);
  if (clip == nullptr) {
    return;
  }
  CHECK(clip->totalFrames() == 3);
  fixture.stage->advanceFrame();  // deferred frame 1
  fixture.stage->advanceFrame();
  checkNoWarnings(runtime, __LINE__);
  CHECK(runtime.traceLog().size() == 1);
  if (runtime.traceLog().size() == 1) {
    CHECK(runtime.traceLog()[0] == "2");
  }
  CHECK(clip->currentFrame() == 1);
}

void testGotoForwardSkipsIntermediateFrameActions() {
  // hoshi1's stage wipe ends with `_root.gotoAndStop("main")`. Replaying every
  // frame on the way there re-ran the loader and restarted the stage, so a goto
  // must apply the skipped frames' control tags without running their actions.
  auto shape_tags = tagDefineShapeRect(2, swf::Rect{0, 2000, 0, 2000}, swf::Rgba{40, 90, 200, 255});
  auto tags = std::move(shape_tags);

  std::vector<std::uint8_t> first = tagShowFrame();
  appendTags(tags, first);

  std::vector<std::uint8_t> second = actionPushStrings({"mid"});
  appendTags(second, actionPushInts({1}));
  appendTags(second, actionSimple(0x1D));  // SetVariable
  appendTags(tags, tagDoAction(second));
  appendTags(tags, tagShowFrame());

  std::vector<std::uint8_t> third = actionPushStrings({"last"});
  appendTags(third, actionPushInts({1}));
  appendTags(third, actionSimple(0x1D));  // SetVariable
  appendTags(tags, tagFrameLabel("last"));
  appendTags(tags, tagDoAction(third));
  appendTags(tags, tagShowFrame());

  const auto bytes = buildMovie(swf::Rect{0, 0, 100, 100}, 24.0f, 3, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.installHooks();
  auto& root = fixture.stage->root();
  root.rebuild();
  runtime.runFrameActions(root, fixture.movie->frames[0]);
  CHECK(root.currentFrame() == 1);

  runtime.gotoFrame(root, "last", true);
  checkNoWarnings(runtime, __LINE__);
  CHECK(root.currentFrame() == 3);
  const reflash::Atom root_atom = runtime.clipValue(root);
  CHECK(runtime.getVariable("mid", {}, root_atom).isUndefined());
  CHECK(runtime.getVariable("last", {}, root_atom).toNumber() == 1.0);
}

void testScriptCreatedClipCanBeRemovedAtRootDepth() {
  // hoshi1's loading screen only advances once _root.mc_load.removeMovieClip()
  // succeeds, and mc_load was created by attachMovie at root level. Script
  // instances must stay removable there; timeline instances must not.
  auto tags = tagDefineShapeRect(2, swf::Rect{0, 2000, 0, 2000}, swf::Rgba{9, 9, 9, 255});
  auto place_spec = PlaceSpec{};
  place_spec.depth = 1;
  place_spec.character_id = 2;
  appendTags(tags, tagPlaceObject2(place_spec));
  appendTags(tags, tagShowFrame());

  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.installHooks();
  auto& root = fixture.stage->root();
  root.rebuild();
  runtime.runFrameActions(root, fixture.movie->frames[0]);
  checkNoWarnings(runtime, __LINE__);

  const auto created = runtime.createEmptyMovieClip(root, "tmp", 5);
  auto* instance = dynamic_cast<reflash::MovieClipObject*>(runtime.resolveClip(created));
  CHECK(instance != nullptr);
  if (instance == nullptr) {
    return;
  }
  CHECK(instance->isScriptCreated());
  runtime.removeMovieClip(*instance);
  checkNoWarnings(runtime, __LINE__);
  CHECK(root.childAtDepth(5) == nullptr);

  auto* timeline = root.childAtDepth(1);
  CHECK(timeline != nullptr);
  if (timeline != nullptr) {
    CHECK(!timeline->isScriptCreated());
    runtime.removeMovieClip(*timeline);
    CHECK(root.childAtDepth(1) == timeline);
    CHECK(!runtime.warnings().empty());
  }
}

void testSetVariablePutsValueOnTop() {
  // `so = SharedObject.getLocal("save"); so.data.hits = 1; trace(so.data.hits)`
  // The Flash compiler pushes the assignment target first and lets the call
  // result land on top of it; popping the name first made `so` stay undefined,
  // which is what left hoshi1 reporting "not found sharedObject".
  std::vector<std::uint8_t> actions = actionPushStrings({"so", "save"});
  appendTags(actions, actionPushInts({1}));            // one argument
  appendTags(actions, actionPushStrings({"SharedObject"}));
  appendTags(actions, actionSimple(0x1C));             // GetVariable
  appendTags(actions, actionPushStrings({"getLocal"}));
  appendTags(actions, actionSimple(0x52));             // CallMethod
  appendTags(actions, actionSimple(0x1D));             // SetVariable

  appendTags(actions, actionPushStrings({"so"}));
  appendTags(actions, actionSimple(0x1C));             // GetVariable
  appendTags(actions, actionPushStrings({"data"}));
  appendTags(actions, actionSimple(0x4E));             // GetMember
  appendTags(actions, actionPushStrings({"hits"}));
  appendTags(actions, actionPushInts({1}));
  appendTags(actions, actionSimple(0x4F));             // SetMember

  appendTags(actions, actionPushStrings({"so"}));
  appendTags(actions, actionSimple(0x1C));             // GetVariable
  appendTags(actions, actionPushStrings({"data"}));
  appendTags(actions, actionSimple(0x4E));             // GetMember
  appendTags(actions, actionPushStrings({"hits"}));
  appendTags(actions, actionSimple(0x4E));             // GetMember
  appendTags(actions, actionSimple(0x26));             // Trace

  auto tags = tagDoAction(actions);
  appendTags(tags, tagShowFrame());
  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.installHooks();
  auto& root = fixture.stage->root();
  root.rebuild();
  runtime.runFrameActions(root, fixture.movie->frames[0]);
  checkNoWarnings(runtime, __LINE__);
  CHECK(runtime.getVariable("so", {}, runtime.clipValue(root)).isObject());
  CHECK(!runtime.traceLog().empty());
  if (!runtime.traceLog().empty()) {
    CHECK(runtime.traceLog().back() == "1");
  }
}

void testRuntimeClipProperties() {
  // _x = 40; _alpha = 50 on a placed clip, via SetProperty.
  auto tags = tagDefineShapeRect(2, swf::Rect{0, 2000, 0, 2000}, swf::Rgba{1, 2, 3, 255});
  auto place_spec = PlaceSpec{};
  place_spec.depth = 1;
  place_spec.character_id = 2;
  place_spec.name = std::string{"box"};
  place_spec.matrix = translate(0.0f, 0.0f);
  appendTags(tags, tagPlaceObject2(place_spec));

  // SetProperty(target, index, value): value, target, index on the stack.
  std::vector<std::uint8_t> actions;
  appendTags(actions, actionPushInts({40}));
  appendTags(actions, actionPushStrings({"_root.box"}));
  appendTags(actions, actionSimple(0x1C));  // GetVariable
  appendTags(actions, actionPushInts({0}));  // _x
  appendTags(actions, actionSimple(0x23));  // SetProperty
  appendTags(actions, actionPushInts({50}));
  appendTags(actions, actionPushStrings({"_root.box"}));
  appendTags(actions, actionSimple(0x1C));
  appendTags(actions, actionPushInts({6}));  // _alpha
  appendTags(actions, actionSimple(0x23));
  appendTags(tags, tagDoAction(actions));
  appendTags(tags, tagShowFrame());

  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.installHooks();
  fixture.stage->root().rebuild();
  runtime.runFrameActions(fixture.stage->root(), fixture.movie->frames[0]);
  checkNoWarnings(runtime, __LINE__);

  reflash::DisplayObject* box = runtime.resolveTarget("_root.box");
  CHECK(box != nullptr);
  if (box == nullptr) {
    return;
  }
  // Clip transforms store translations in stage pixels.
  CHECK(std::abs(box->transform().tx - 40.0f) < 0.01f);
  CHECK(std::abs(box->colorTransform().mul_a - 0.5f) < 0.001f);
}

void testRuntimeInterval() {
  // setInterval(callback, 100) with a bytecode callback that traces.
  std::vector<std::uint8_t> callback_body = actionPushStrings({"tick"});
  appendTags(callback_body, actionSimple(0x26));  // Trace
  appendTags(callback_body, actionSimple(0x17));  // Pop
  appendTags(callback_body, actionSimple(0x3E));  // Return undefined? use push undefined
  callback_body.pop_back();
  appendTags(callback_body, actionPushUndefined());
  appendTags(callback_body, actionSimple(0x3E));

  std::vector<std::uint8_t> actions;
  appendTags(actions, actionDefineFunction("tick", {}, callback_body));
  appendTags(actions, actionSimple(0x17));  // Pop the defined function
  // Arguments go on the stack last-to-first: interval, then the callback.
  appendTags(actions, actionPushInts({100}));
  appendTags(actions, actionPushStrings({"tick"}));
  appendTags(actions, actionSimple(0x1C));  // GetVariable
  appendTags(actions, actionPushInts({2}));
  appendTags(actions, actionPushStrings({"setInterval"}));
  appendTags(actions, actionSimple(0x3D));  // CallFunction

  auto tags = tagDoAction(actions);
  appendTags(tags, tagShowFrame());
  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.runFrameActions(fixture.stage->root(), fixture.movie->frames[0]);
  checkNoWarnings(runtime, __LINE__);
  CHECK(runtime.intervalCount() == 1);

  runtime.advance(250.0);
  CHECK(runtime.intervalFires() == 2);
  CHECK(runtime.traceLog().size() == 2);
  if (!runtime.traceLog().empty()) {
    CHECK(runtime.traceLog()[0] == "tick");
  }
}

void testRuntimeVariableBoundText() {
  // A dynamic text field bound to `score` shows the value assigned by script.
  auto tags = tagDefineShapeRect(2, swf::Rect{0, 2000, 0, 2000}, swf::Rgba{0, 0, 0, 255});
  auto place_spec = PlaceSpec{};
  place_spec.depth = 1;
  place_spec.character_id = 2;
  place_spec.name = std::string{"box"};
  appendTags(tags, tagPlaceObject2(place_spec));
  std::vector<std::uint8_t> actions;
  appendTags(actions, actionPushStrings({"score"}));
  appendTags(actions, actionPushStrings({"hello"}));
  appendTags(actions, actionSimple(0x1D));  // SetVariable
  appendTags(tags, tagDoAction(actions));
  appendTags(tags, tagShowFrame());

  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.runFrameActions(fixture.stage->root(), fixture.movie->frames[0]);
  checkNoWarnings(runtime, __LINE__);
  const auto value = runtime.getMember(runtime.clipValue(fixture.stage->root()), "score");
  CHECK(reflash::avm1::toString(value) == "hello");
}

void testRuntimeTargetResolution() {
  auto tags = tagDefineShapeRect(2, swf::Rect{0, 2000, 0, 2000}, swf::Rgba{0, 0, 0, 255});
  auto place_spec = PlaceSpec{};
  place_spec.depth = 1;
  place_spec.character_id = 2;
  place_spec.name = std::string{"box"};
  appendTags(tags, tagPlaceObject2(place_spec));
  appendTags(tags, tagShowFrame());
  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.installHooks();
  fixture.stage->root().rebuild();

  reflash::DisplayObject* box = runtime.resolveTarget("_root.box");
  CHECK(box != nullptr);
  if (box == nullptr) {
    return;
  }
  CHECK(runtime.targetPath(*box) == "_level0.box");
  CHECK(runtime.resolveClip(runtime.clipValue(*box)) == box);
  CHECK(runtime.resolveTarget("_root.missing") == nullptr);
}

void testGetTimerCountsMovieTime() {
  // getTimer() reports the movie time fed to advance(), not CPU time.
  std::vector<std::uint8_t> actions;
  appendTags(actions, actionPushInts({0}));              // no arguments
  appendTags(actions, actionPushStrings({"getTimer"}));
  appendTags(actions, actionSimple(0x3D));               // CallFunction
  appendTags(actions, actionSimple(0x26));               // Trace

  auto tags = tagDoAction(actions);
  appendTags(tags, tagShowFrame());
  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.advance(500.0);
  runtime.runFrameActions(fixture.stage->root(), fixture.movie->frames[0]);
  checkNoWarnings(runtime, __LINE__);
  CHECK(runtime.traceLog().size() == 1);
  if (runtime.traceLog().size() == 1) {
    CHECK(runtime.traceLog()[0] == "500");
  }
}

void testByteSizeGettersReportBytes() {
  // hoshi1's loader only leaves the select screen once
  // mc_stg.getBytesLoaded() equals mc_stg.getBytesTotal(), and both used to
  // report frame counts. A load is synchronous here, so the sizes match.
  std::vector<std::uint8_t> actions;
  for (const char* getter : {"getBytesTotal", "getBytesLoaded"}) {
    appendTags(actions, actionPushInts({0}));             // no arguments
    appendTags(actions, actionPushStrings({"_root"}));
    appendTags(actions, actionSimple(0x1C));             // GetVariable
    appendTags(actions, actionPushStrings({getter}));
    appendTags(actions, actionSimple(0x52));             // CallMethod
    appendTags(actions, actionSimple(0x26));             // Trace
  }

  auto tags = tagDoAction(actions);
  appendTags(tags, tagShowFrame());
  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.setMovieBytes(4096);
  runtime.runFrameActions(fixture.stage->root(), fixture.movie->frames[0]);
  checkNoWarnings(runtime, __LINE__);
  CHECK(runtime.traceLog().size() == 2);
  if (runtime.traceLog().size() == 2) {
    CHECK(runtime.traceLog()[0] == "4096");
    CHECK(runtime.traceLog()[1] == "4096");
  }
}

}  // namespace


void testVisibleMemberAssignmentReachesDisplayFlag() {
  // `this.inner._visible = false` has to reach the display flag: hoshi1's
  // stage-select tiles hide their "found" markers with the member form rather
  // than SetProperty, so a script-property-only path leaves them all visible.
  std::vector<std::uint8_t> actions;
  appendTags(actions, actionPushStrings({"this"}));
  appendTags(actions, actionSimple(0x1C));  // GetVariable
  appendTags(actions, actionPushStrings({"inner"}));
  appendTags(actions, actionSimple(0x4E));  // GetMember
  appendTags(actions, actionPushStrings({"_visible"}));
  appendTags(actions, actionPushInts({0}));
  appendTags(actions, actionSimple(0x4F));  // SetMember

  auto sprite_tags = tagPlaceObject2(PlaceSpec{});
  appendTags(sprite_tags, tagShowFrame());
  auto tags = tagDefineSprite(10, 1, sprite_tags);

  PlaceSpec place{};
  place.depth = 3;
  place.character_id = 10;
  place.name = std::string{"inner"};
  appendTags(tags, tagPlaceObject2(place));
  appendTags(tags, tagDoAction(actions));
  appendTags(tags, tagShowFrame());
  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.runFrameActions(fixture.stage->root(), fixture.movie->frames[0]);
  checkNoWarnings(runtime, __LINE__);
  reflash::DisplayObject* inner = fixture.stage->root().childAtDepth(3);
  CHECK(inner != nullptr);
  if (inner != nullptr) {
    CHECK(inner->name() == "inner");
    CHECK(!inner->visible());
  }
}


namespace {
/// Records how many children the clip has when its frame actions are dispatched.
class CountingFrameSink final : public reflash::FrameScriptSink {
 public:
  void onFrameActions(reflash::MovieClipObject& clip, const swf::TimelineFrame&) override {
    ++calls;
    children_at_call = clip.children().size();
  }
  void onEnterFrameTick(reflash::MovieClipObject&) override {}
  int calls{0};
  std::size_t children_at_call{0};
};
}  // namespace

void testFrameActionsWaitForFramePlacements() {
  // hoshi1's stage-select tiles write their DoAction *before* the Place tags of
  // the same frame. Flash builds the frame's display list first and runs the
  // actions afterwards; dispatching while the frame is still empty silently
  // drops the tile's whole setup (`this.mc_spv.gotoAndStop(...)`, `_visible`).
  auto tags = tagDefineShapeRect(3, swf::Rect{0, 200, 0, 200}, swf::Rgba{0, 0, 255, 255});
  PlaceSpec marker{};
  marker.depth = 1;
  marker.character_id = 3;
  marker.name = std::string{"marker"};
  auto sprite_tags = tagPlaceObject2(marker);
  appendTags(sprite_tags, tagDoAction(actionSimple(0x07)));  // stop
  appendTags(sprite_tags, tagShowFrame());
  appendTags(tags, tagDefineSprite(22, 1, sprite_tags));
  PlaceSpec holder{};
  holder.depth = 1;
  holder.character_id = 22;
  appendTags(tags, tagPlaceObject2(holder));
  appendTags(tags, tagShowFrame());

  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  const auto* sprite = fixture.movie->characters.findSprite(22);
  CHECK(sprite != nullptr);
  if (sprite == nullptr) {
    return;
  }
  reflash::MovieClipObject clip{22, fixture.movie->characters, *sprite};
  CountingFrameSink sink;
  clip.setFrameScriptHook(&sink);
  // The placement hook may ask for the actions before the frame is built.
  clip.dispatchFrameActions();
  CHECK(sink.calls == 0);
  clip.enterFrame(1);
  CHECK(sink.calls == 1);
  CHECK(sink.children_at_call == 1);
  CHECK(sink.children_at_call == clip.children().size());
}

void testClipActionConstructRunsBeforeFrameActions() {
  // The per-instance clip actions define the variables the instance's own
  // frame 1 reads (hoshi1 sets `stgnum` from onClipEvent(construct)).
  auto frame_actions = actionPushStrings({"stgnum"});
  appendTags(frame_actions, actionSimple(0x1C));  // GetVariable
  appendTags(frame_actions, actionSimple(0x26));  // Trace
  auto sprite_tags = tagDoAction(frame_actions);
  appendTags(sprite_tags, tagShowFrame());

  auto tags = tagDefineSprite(21, 1, sprite_tags);
  PlaceSpec place{};
  place.depth = 1;
  place.character_id = 21;
  std::vector<std::uint8_t> handler = actionPushStrings({"stgnum"});
  appendTags(handler, actionPushInts({4}));
  appendTags(handler, actionSimple(0x1D));  // SetVariable
  place.clip_actions = clipActionBlock({{swf::ClipEventConstruct, handler}});
  appendTags(tags, tagPlaceObject2(place));
  appendTags(tags, tagShowFrame());

  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.startPlayback();
  fixture.stage->advanceFrame();
  checkNoWarnings(runtime, __LINE__);
  CHECK(!runtime.traceLog().empty());
  if (!runtime.traceLog().empty()) {
    CHECK(runtime.traceLog()[0] == "4");
  }
}

void testClipActionKeyPressCarriesKeyInActionData() {
  // SWF 6+ key-press records put the key code in the first byte of the action
  // data and count it in the record length; a separate field desyncs the tag.
  auto place = PlaceSpec{};
  place.depth = 1;
  place.character_id = 2;
  place.clip_actions =
      clipActionBlock({{swf::ClipEventKeyPress, actionSimple(0x07), 65}});
  auto tags = tagDefineShapeRect(2, swf::Rect{0, 2000, 0, 2000}, swf::Rgba{0, 0, 255, 255});
  appendTags(tags, tagPlaceObject2(place));
  appendTags(tags, tagShowFrame());

  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  const auto& frames = fixture.movie->frames;
  CHECK(!frames.empty());
  if (frames.empty() || frames[0].ops.empty()) {
    return;
  }
  const auto& parsed = frames[0].ops.front().place;
  CHECK(parsed.clip_actions.size() == 1);
  if (parsed.clip_actions.size() != 1) {
    return;
  }
  CHECK(parsed.clip_actions[0].events == swf::ClipEventKeyPress);
  CHECK(parsed.clip_actions[0].key_code == 65);
  CHECK(parsed.clip_actions[0].actions == actionSimple(0x07));
}

void testMathGlobal() {
  // x = Math.floor(2.7); y = Math.atan2(1, 1) * 180 / Math.PI
  std::vector<std::uint8_t> actions;
  appendTags(actions, actionPushStrings({"x"}));
  appendTags(actions, actionPushDoubleBits(doubleBits(2.7)));
  appendTags(actions, actionPushInts({1}));  // argument count
  appendTags(actions, actionPushStrings({"Math"}));
  appendTags(actions, actionSimple(0x1C));  // GetVariable
  appendTags(actions, actionPushStrings({"floor"}));
  appendTags(actions, actionSimple(0x52));  // CallMethod
  appendTags(actions, actionSimple(0x1D));  // SetVariable

  appendTags(actions, actionPushStrings({"y"}));
  appendTags(actions, actionPushInts({1, 1, 2}));
  appendTags(actions, actionPushStrings({"Math"}));
  appendTags(actions, actionSimple(0x1C));  // GetVariable
  appendTags(actions, actionPushStrings({"atan2"}));
  appendTags(actions, actionSimple(0x52));  // CallMethod
  appendTags(actions, actionPushInts({180}));
  appendTags(actions, actionSimple(0x0C));  // Multiply
  appendTags(actions, actionPushStrings({"Math"}));
  appendTags(actions, actionSimple(0x1C));  // GetVariable
  appendTags(actions, actionPushStrings({"PI"}));
  appendTags(actions, actionSimple(0x4E));  // GetMember
  appendTags(actions, actionSimple(0x0D));  // Divide
  appendTags(actions, actionSimple(0x1D));  // SetVariable

  auto tags = tagDoAction(actions);
  appendTags(tags, tagShowFrame());
  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);

  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.installHooks();
  fixture.stage->root().rebuild();
  runtime.runFrameActions(fixture.stage->root(), fixture.movie->frames[0]);
  checkNoWarnings(runtime, __LINE__);

  const auto target = runtime.clipValue(fixture.stage->root());
  const auto floor_value = runtime.getMember(target, "x");
  CHECK(floor_value.isNumber());
  CHECK(floor_value.asDouble() == 2.0);
  const auto atan_value = runtime.getMember(target, "y");
  CHECK(atan_value.isNumber());
  CHECK(std::abs(atan_value.asDouble() - 45.0) < 1e-9);
}

void testSwappedDoubleConstant() {
  // Some SWF writers store doubles with their 32-bit halves swapped; the plain
  // reading of this one is a denormal, so the swapped value has to win.
  const std::uint64_t swapped = (doubleBits(0.017453292519943295) << 32) |
                                (doubleBits(0.017453292519943295) >> 32);
  std::vector<std::uint8_t> actions;
  appendTags(actions, actionPushStrings({"rad"}));
  appendTags(actions, actionPushDoubleBits(swapped));
  appendTags(actions, actionSimple(0x1D));  // SetVariable
  // Ordinary constants keep their exact bits.
  appendTags(actions, actionPushStrings({"half"}));
  appendTags(actions, actionPushDoubleBits(doubleBits(0.5)));
  appendTags(actions, actionSimple(0x1D));  // SetVariable

  auto tags = tagDoAction(actions);
  appendTags(tags, tagShowFrame());
  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);

  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.installHooks();
  fixture.stage->root().rebuild();
  runtime.runFrameActions(fixture.stage->root(), fixture.movie->frames[0]);
  checkNoWarnings(runtime, __LINE__);

  const auto target = runtime.clipValue(fixture.stage->root());
  const auto radians = runtime.getMember(target, "rad");
  CHECK(radians.isNumber());
  CHECK(std::abs(radians.asDouble() - 0.017453292519943295) < 1e-15);
  const auto half = runtime.getMember(target, "half");
  CHECK(half.isNumber());
  CHECK(half.asDouble() == 0.5);
}

void testSwapDepthsWidensBeyond16Bits() {
  // Depths are int32: script depths run to 1048575, so a uint16 cast used to
  // wrap 218518 to 21910 and 100000 to 34464, inverting the stacking order.
  auto tags = tagDefineShapeRect(2, swf::Rect{0, 2000, 0, 2000}, swf::Rgba{9, 9, 9, 255});
  auto place_spec = PlaceSpec{};
  place_spec.depth = 1;
  place_spec.character_id = 2;
  appendTags(tags, tagPlaceObject2(place_spec));
  appendTags(tags, tagShowFrame());

  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.installHooks();
  auto& root = fixture.stage->root();
  root.rebuild();

  auto* lower = dynamic_cast<reflash::MovieClipObject*>(
      runtime.resolveClip(runtime.createEmptyMovieClip(root, "lower", 10)));
  auto* upper = dynamic_cast<reflash::MovieClipObject*>(
      runtime.resolveClip(runtime.createEmptyMovieClip(root, "upper", 11)));
  CHECK(lower != nullptr && upper != nullptr);
  if (lower == nullptr || upper == nullptr) {
    return;
  }

  // Nothing occupies the target depths, so each just moves there. Ordering by
  // the true int32 values (100000 < 218518) keeps `upper` on top.
  runtime.swapDepths(*lower, 100000);
  runtime.swapDepths(*upper, 218518);
  checkNoWarnings(runtime, __LINE__);
  CHECK(lower->depth() == 100000);
  CHECK(upper->depth() == 218518);
  CHECK(root.childAtDepth(100000) == lower);
  CHECK(root.childAtDepth(218518) == upper);
  CHECK(root.childAt(1) == lower);
  CHECK(root.childAt(2) == upper);

  // swapDepths at an occupied depth exchanges the two depths, then re-sorts.
  runtime.swapDepths(*upper, 100000);
  checkNoWarnings(runtime, __LINE__);
  CHECK(upper->depth() == 100000);
  CHECK(lower->depth() == 218518);
  CHECK(root.childAt(1) == upper);
  CHECK(root.childAt(2) == lower);
}

void testDuplicateMovieClipCopiesVariablesAndDepth() {
  // duplicateMovieClip(name, depth, initObject) must clone the source clip's
  // variables, land on the requested depth and keep its own frame 1 for the
  // next tick so the init object lands first.
  std::vector<std::uint8_t> sprite_actions = actionPushStrings({"born"});
  appendTags(sprite_actions, actionPushInts({1}));
  appendTags(sprite_actions, actionSimple(0x1D));  // SetVariable
  std::vector<std::uint8_t> sprite_tags = tagDoAction(sprite_actions);
  appendTags(sprite_tags, tagShowFrame());

  auto tags = tagDefineSprite(7, 1, sprite_tags);
  appendTags(tags, tagExportAssets({{7, "sym"}}));
  appendTags(tags, tagShowFrame());

  const auto bytes = buildMovie(swf::Rect{0, 0, 100, 100}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.installHooks();
  auto& root = fixture.stage->root();
  root.rebuild();
  runtime.runFrameActions(root, fixture.movie->frames[0]);

  const auto source = runtime.attachMovie(root, "sym", "src", 3);
  auto* source_clip = dynamic_cast<reflash::MovieClipObject*>(runtime.resolveClip(source));
  CHECK(source_clip != nullptr);
  if (source_clip == nullptr) {
    return;
  }
  runtime.setMember(source, "hp", reflash::Atom::makeInt(5));

  // getNextHighestDepth is one above the deepest child (depth 3 here).
  CHECK(runtime.getNextHighestDepth(root) == 4);

  const auto copy = runtime.duplicateMovieClip(*source_clip, "twin", 9);
  checkNoWarnings(runtime, __LINE__);
  auto* copy_clip = dynamic_cast<reflash::MovieClipObject*>(runtime.resolveClip(copy));
  CHECK(copy_clip != nullptr);
  if (copy_clip == nullptr) {
    return;
  }
  CHECK(copy_clip->depth() == 9);
  CHECK(copy_clip->name() == "twin");
  CHECK(runtime.getVariable("hp", {}, copy).toNumber() == 5.0);
  CHECK(root.childAtDepth(9) == copy_clip);
  CHECK(runtime.getNextHighestDepth(root) == 10);

  // The clone's own frame 1 waits for the next tick.
  CHECK(runtime.getVariable("born", {}, copy).isUndefined());
  fixture.stage->advanceFrame();
  CHECK(runtime.getVariable("born", {}, copy).toNumber() == 1.0);
}

void testAttachMovieReplacesDepthOccupant() {
  // A depth holds one clip. Attaching over an occupant replaces it, so a
  // transition sprite re-attached on a second visit cannot stack on the old one.
  auto tags = tagDefineSprite(7, 1, tagShowFrame());
  appendTags(tags, tagExportAssets({{7, "sym"}}));
  appendTags(tags, tagShowFrame());

  const auto bytes = buildMovie(swf::Rect{0, 0, 100, 100}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.installHooks();
  auto& root = fixture.stage->root();
  root.rebuild();
  runtime.runFrameActions(root, fixture.movie->frames[0]);

  const auto first = runtime.attachMovie(root, "sym", "first", 3);
  CHECK(root.childCount() == 1);
  const auto second = runtime.attachMovie(root, "sym", "second", 3);
  checkNoWarnings(runtime, __LINE__);
  CHECK(root.childCount() == 1);
  CHECK(root.childAtDepth(3) == runtime.resolveClip(second));
  CHECK(runtime.resolveClip(first) == nullptr || runtime.resolveClip(first) != runtime.resolveClip(second));
  CHECK(runtime.getNextHighestDepth(root) == 4);
}

void testStartDragFollowsMouseAndStops() {
  // startDrag(lock, l, t, r, b) moves the clip with the cursor each tick and
  // clamps it to the given parent-space rectangle; stopDrag releases it.
  auto tags = tagDefineSprite(7, 1, tagShowFrame());
  appendTags(tags, tagExportAssets({{7, "sym"}}));
  appendTags(tags, tagShowFrame());

  const auto bytes = buildMovie(swf::Rect{0, 0, 200, 200}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.installHooks();
  auto& root = fixture.stage->root();
  root.rebuild();
  runtime.runFrameActions(root, fixture.movie->frames[0]);

  const auto clip_atom = runtime.attachMovie(root, "sym", "piece", 2);
  auto* clip = dynamic_cast<reflash::MovieClipObject*>(runtime.resolveClip(clip_atom));
  CHECK(clip != nullptr);
  if (clip == nullptr) {
    return;
  }
  runtime.setMember(clip_atom, "_x", reflash::Atom::makeInt(10));
  runtime.setMember(clip_atom, "_y", reflash::Atom::makeInt(20));

  // Locked drag: the registration point snaps to the cursor.
  runtime.setMousePosition(40.0, 50.0);
  runtime.startDrag(*clip, true, std::nullopt);
  runtime.advance(10.0);
  CHECK(clip->transform().tx == 40.0f);
  CHECK(clip->transform().ty == 50.0f);

  // Bounds clamp the drag to the rectangle.
  runtime.setMousePosition(400.0, 400.0);
  runtime.startDrag(*clip, true, swf::Rect{0, 100, 0, 120});
  runtime.advance(10.0);
  CHECK(clip->transform().tx == 100.0f);
  CHECK(clip->transform().ty == 120.0f);

  // stopDrag freezes the clip where it is.
  runtime.stopDrag();
  runtime.setMousePosition(5.0, 5.0);
  runtime.advance(10.0);
  CHECK(clip->transform().tx == 100.0f);
  CHECK(clip->transform().ty == 120.0f);

  // Unlocked drag keeps the grab offset: grabbing 10 px right of the origin
  // leaves the clip 10 px right of the cursor.
  runtime.setMember(clip_atom, "_x", reflash::Atom::makeInt(60));
  runtime.setMember(clip_atom, "_y", reflash::Atom::makeInt(70));
  runtime.setMousePosition(50.0, 60.0);
  runtime.startDrag(*clip, false, std::nullopt);
  runtime.setMousePosition(90.0, 100.0);
  runtime.advance(10.0);
  CHECK(clip->transform().tx == 100.0f);
  CHECK(clip->transform().ty == 110.0f);
  checkNoWarnings(runtime, __LINE__);
}

int main() {
  testDoActionParsing();
  testClipActionsParsing();
  testButtonParsing();
  testInterpreterArithmetic();
  testInterpreterBranch();
  testInterpreterFunction();
  testInterpreterFunction2Registers();
  testFunctionBodyUsesDefiningConstantPool();
  testClipHandlerRegistersFollowRoleOrder();
  testInterpreterMembersAndArrays();
  testRuntimeStopsTimeline();
  testRuntimeClipProperties();
  testRuntimeInterval();
  testRuntimeVariableBoundText();
  testSelfReferencingGotoDoesNotRecurse();
  testScriptOnEnterFrameTicks();
  testScriptOnEnterFrameTicksWhenStopped();
  testAttachedClipTicksAndRunsLaterFrames();
  testScriptCreatedClipCanBeRemovedAtRootDepth();
  testSwapDepthsWidensBeyond16Bits();
  testDuplicateMovieClipCopiesVariablesAndDepth();
  testAttachMovieReplacesDepthOccupant();
  testStartDragFollowsMouseAndStops();
  testSetVariablePutsValueOnTop();
  testRuntimeTargetResolution();
  testGetTimerCountsMovieTime();
  testByteSizeGettersReportBytes();
  testGetPropertyResolvesTargetPaths();
  testScriptGotoAndPlayFromCurrentFrame();
  testGotoForwardSkipsIntermediateFrameActions();
  testVisibleMemberAssignmentReachesDisplayFlag();
  testFrameActionsWaitForFramePlacements();
  testClipActionConstructRunsBeforeFrameActions();
  testClipActionKeyPressCarriesKeyInActionData();
  testMathGlobal();
  testSwappedDoubleConstant();

  if (g_failures == 0) {
    std::printf("avm1: all checks passed\n");
    return 0;
  }
  std::fprintf(stderr, "avm1: %d check(s) failed\n", g_failures);
  return 1;
}
