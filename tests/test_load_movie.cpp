#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "avm/avm1/action.h"
#include "avm/avm1/clip.h"
#include "render/displaylist.h"
#include "render/sw/backend_sw.h"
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

using reflash::DisplayObject;
using reflash::MovieClipObject;
using reflash::MovieDefinition;
using reflash::Stage;
using namespace reflash::test;

constexpr swf::Rgba kRed{255, 0, 0, 255};

// --- action shorthands -----------------------------------------------------

void pushString(std::vector<std::uint8_t>& actions, const std::string& text) {
  appendTags(actions, actionPushStrings({text}));
}

void pushInt(std::vector<std::uint8_t>& actions, std::int32_t value) {
  appendTags(actions, actionPushInts({value}));
}

void op(std::vector<std::uint8_t>& actions, std::uint8_t opcode) {
  appendTags(actions, actionSimple(opcode));
}

/// `target.member` leaves the member on the stack.
void getMemberPath(std::vector<std::uint8_t>& actions, const std::string& base,
                   const std::vector<std::string>& members) {
  pushString(actions, base);
  op(actions, 0x1C);  // GetVariable
  for (const auto& member : members) {
    pushString(actions, member);
    op(actions, 0x4E);  // GetMember
  }
}

/// `base.member1.member2 = value`: SetMember wants [parent, name, value].
void setMemberPath(std::vector<std::uint8_t>& actions, const std::string& base,
                   const std::vector<std::string>& members,
                   const std::vector<std::uint8_t>& value) {
  const std::vector<std::string> parents(members.begin(), members.end() - 1);
  getMemberPath(actions, base, parents);
  pushString(actions, members.back());
  appendTags(actions, value);
  op(actions, 0x4F);  // SetMember
}

/// `name = value`: the name is pushed first and the value sits on top of it.
void setVariable(std::vector<std::uint8_t>& actions, const std::string& name,
                 const std::vector<std::uint8_t>& value) {
  pushString(actions, name);
  appendTags(actions, value);
  op(actions, 0x1D);  // SetVariable
}

using PushObject = std::function<void(std::vector<std::uint8_t>&)>;

PushObject pathPusher(std::string base, std::vector<std::string> members) {
  return [base = std::move(base), members = std::move(members)](
             std::vector<std::uint8_t>& actions) { getMemberPath(actions, base, members); };
}

void tracePath(std::vector<std::uint8_t>& actions, const std::string& base,
               const std::vector<std::string>& members) {
  getMemberPath(actions, base, members);
  op(actions, 0x26);  // Trace
}

/// `object.method(args...)`: CallMethod pops the name, the object and then the
/// argument count, so they are pushed in that order after the arguments.
void callMethod(std::vector<std::uint8_t>& actions, const PushObject& object,
                const std::string& name, const std::vector<std::vector<std::uint8_t>>& args) {
  for (auto it = args.rbegin(); it != args.rend(); ++it) {
    appendTags(actions, *it);
  }
  pushInt(actions, static_cast<std::int32_t>(args.size()));
  object(actions);
  pushString(actions, name);
  op(actions, 0x52);  // CallMethod
}

void callFunction(std::vector<std::uint8_t>& actions, const std::string& name,
                  const std::vector<std::vector<std::uint8_t>>& args) {
  for (auto it = args.rbegin(); it != args.rend(); ++it) {
    appendTags(actions, *it);
  }
  pushInt(actions, static_cast<std::int32_t>(args.size()));
  pushString(actions, name);
  op(actions, 0x3D);  // CallFunction
}

// --- movies ----------------------------------------------------------------

std::vector<std::uint8_t> childMovie(std::uint16_t frames, const std::string& label,
                                     const std::string& root_var) {
  auto tags = tagDefineShapeRect(5, swf::Rect{0, 2000, 0, 2000}, kRed);
  PlaceSpec place;
  place.depth = 1;
  place.character_id = 5;
  place.name = "inner";
  appendTags(tags, tagPlaceObject2(place));

  std::vector<std::uint8_t> actions;
  pushString(actions, label);
  op(actions, 0x26);
  // Frame 1 owns a variable of its own clip, so callers can read it back
  // through the container they loaded the movie into.
  setVariable(actions, root_var, actionPushInts({7}));
  appendTags(tags, tagDoAction(actions));
  appendTags(tags, tagShowFrame());
  for (std::uint16_t i = 1; i < frames; ++i) {
    appendTags(tags, tagShowFrame());
  }
  return buildMovie(swf::Rect{0, 4000, 0, 4000}, 24.0f, frames, tags);
}

/// Parent movie with an empty `mc_stg` sprite at depth 1 plus `script`.
std::vector<std::uint8_t> parentMovie(const std::vector<std::uint8_t>& script,
                                      const std::string& clip_name = "mc_stg") {
  std::vector<std::uint8_t> sprite;
  appendTags(sprite, tagShowFrame());
  auto tags = tagDefineSprite(10, 1, sprite);

  PlaceSpec place;
  place.depth = 1;
  place.character_id = 10;
  place.name = clip_name;
  appendTags(tags, tagPlaceObject2(place));
  appendTags(tags, tagDoAction(script));
  appendTags(tags, tagShowFrame());
  return buildMovie(swf::Rect{0, 4000, 0, 4000}, 24.0f, 1, tags);
}

void writeFile(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes) {
  std::ofstream out{path, std::ios::binary};
  out.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
}

/// A stage and runtime for `bytes`, with the movie base pointing at `dir`.
struct Harness {
  std::optional<swf::Reader> reader;
  std::optional<MovieDefinition> movie;
  std::optional<Stage> stage;
  std::optional<reflash::avm1::Runtime> runtime;

  Harness(const std::vector<std::uint8_t>& bytes, const std::filesystem::path& dir) {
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
    runtime.emplace(*movie, *stage);
    runtime->setMovieIdentity((dir / "parent.swf").string());
    runtime->installHooks();
  }

  bool ok() const { return runtime.has_value(); }
};

// --- tests -----------------------------------------------------------------

void testLoadMovieReplacesClipTimeline() {
  const auto dir = std::filesystem::temp_directory_path() / "reflash-loadmovie";
  std::error_code error;
  std::filesystem::remove_all(dir, error);
  std::filesystem::create_directories(dir);
  writeFile(dir / "child.swf", childMovie(2, "child frame1", "childVar"));

  std::vector<std::uint8_t> script;
  pushString(script, "parent");
  op(script, 0x26);
  // _root.mc_stg.loadMovie("child.swf")
  callMethod(script, pathPusher("_root", {"mc_stg"}), "loadMovie",
             {actionPushStrings({"child.swf"})});
  tracePath(script, "_root", {"mc_stg", "childVar"});
  tracePath(script, "_root", {"mc_stg", "_totalframes"});
  tracePath(script, "_root", {"mc_stg", "_currentframe"});

  Harness harness{parentMovie(script), dir};
  CHECK(harness.ok());
  if (!harness.ok()) {
    return;
  }
  harness.runtime->runFrameActions(harness.stage->root(), harness.movie->frames[0]);

  CHECK(harness.runtime->warnings().empty());
  for (const auto& warning : harness.runtime->warnings()) {
    std::fprintf(stderr, "    %s\n", warning.c_str());
  }
  CHECK(harness.runtime->loadedMovieCount() == 1);

  const auto& traces = harness.runtime->traceLog();
  const std::vector<std::string> expected{"parent", "child frame1", "7", "2", "1"};
  CHECK(traces == expected);
  if (traces != expected) {
    for (const auto& trace : traces) {
      std::fprintf(stderr, "    trace: %s\n", trace.c_str());
    }
  }

  // The clip now runs the child's timeline: frame 1 placed its shape.
  DisplayObject* clip = harness.stage->root().childAt(0);
  CHECK(clip != nullptr);
  if (clip != nullptr) {
    CHECK(clip->isMovieClip());
    auto* movie_clip = static_cast<MovieClipObject*>(clip);
    CHECK(movie_clip->totalFrames() == 2);
    CHECK(movie_clip->childCount() == 1);
    CHECK(movie_clip->dictionary() != nullptr);
  }

  // The child's artwork draws through the clip, from its own dictionary.
  reflash::BackendSW backend;
  harness.stage->render(backend);
  const auto pixel = harness.stage->surface().getPixel(10, 10);
  CHECK(pixel.r == kRed.r && pixel.g == kRed.g && pixel.b == kRed.b);
  CHECK(pixel.a == 255);

  // Advancing the stage runs the loaded clip's timeline.
  harness.stage->advanceFrame();
  harness.stage->render(backend);
  CHECK(harness.runtime->warnings().empty());
  harness.stage->releaseTextures(backend);

  std::filesystem::remove_all(dir, error);
}

void testMovieClipLoaderEventOrder() {
  const auto dir = std::filesystem::temp_directory_path() / "reflash-mcloader";
  std::error_code error;
  std::filesystem::remove_all(dir, error);
  std::filesystem::create_directories(dir);
  writeFile(dir / "child2.swf", childMovie(1, "child2 frame1", "ready"));

  std::vector<std::uint8_t> script;
  // mcl = new MovieClipLoader(); listener = new Object()
  std::vector<std::uint8_t> new_loader;
  pushInt(new_loader, 0);
  pushString(new_loader, "MovieClipLoader");
  op(new_loader, 0x40);  // NewObject
  setVariable(script, "mcl", new_loader);
  std::vector<std::uint8_t> new_listener;
  pushInt(new_listener, 0);
  pushString(new_listener, "Object");
  op(new_listener, 0x40);
  setVariable(script, "listener", new_listener);

  // Handlers trace a marker plus the target name, proving they ran.
  std::vector<std::uint8_t> start_body;
  pushString(start_body, "start:");
  pushString(start_body, "t");
  op(start_body, 0x1C);
  pushString(start_body, "_name");
  op(start_body, 0x4E);
  op(start_body, 0x47);  // Add2
  op(start_body, 0x26);
  pushString(script, "listener");
  op(script, 0x1C);
  pushString(script, "onLoadStart");
  appendTags(script, actionDefineFunction("", {"t"}, start_body));
  op(script, 0x4F);

  std::vector<std::uint8_t> complete_body;
  pushString(complete_body, "complete:");
  pushString(complete_body, "t");
  op(complete_body, 0x1C);
  pushString(complete_body, "_name");
  op(complete_body, 0x4E);
  op(complete_body, 0x47);
  op(complete_body, 0x26);
  pushString(script, "listener");
  op(script, 0x1C);
  pushString(script, "onLoadComplete");
  appendTags(script, actionDefineFunction("", {"t"}, complete_body));
  op(script, 0x4F);

  // onLoadInit reads a property the child sets in its own frame 1.
  std::vector<std::uint8_t> init_body;
  pushString(init_body, "init:");
  pushString(init_body, "t");
  op(init_body, 0x1C);
  pushString(init_body, "ready");
  op(init_body, 0x4E);
  op(init_body, 0x47);
  op(init_body, 0x26);
  pushString(script, "listener");
  op(script, 0x1C);
  pushString(script, "onLoadInit");
  appendTags(script, actionDefineFunction("", {"t"}, init_body));
  op(script, 0x4F);

  std::vector<std::uint8_t> listener_arg;
  pushString(listener_arg, "listener");
  op(listener_arg, 0x1C);  // GetVariable: the object, not its name
  callMethod(script, pathPusher("mcl", {}), "addListener", {listener_arg});
  std::vector<std::uint8_t> target;
  pushString(target, "_root.mc_stg");
  op(target, 0x1C);
  callMethod(script, pathPusher("mcl", {}), "loadClip",
             {actionPushStrings({"child2.swf"}), target});

  Harness harness{parentMovie(script), dir};
  CHECK(harness.ok());
  if (!harness.ok()) {
    return;
  }
  harness.runtime->runFrameActions(harness.stage->root(), harness.movie->frames[0]);
  CHECK(harness.runtime->warnings().empty());
  for (const auto& warning : harness.runtime->warnings()) {
    std::fprintf(stderr, "    %s\n", warning.c_str());
  }

  // The child's frame 1 runs before onLoadComplete, and onLoadInit last.
  const std::vector<std::string> expected{"start:mc_stg", "child2 frame1", "complete:mc_stg",
                                          "init:7"};
  CHECK(harness.runtime->traceLog() == expected);
  if (harness.runtime->traceLog() != expected) {
    for (const auto& trace : harness.runtime->traceLog()) {
      std::fprintf(stderr, "    trace: %s\n", trace.c_str());
    }
  }

  std::filesystem::remove_all(dir, error);
}

void testLoadMovieNumAndUnload() {
  const auto dir = std::filesystem::temp_directory_path() / "reflash-loadnum";
  std::error_code error;
  std::filesystem::remove_all(dir, error);
  std::filesystem::create_directories(dir);
  writeFile(dir / "level.swf", childMovie(1, "level frame1", "levelVar"));

  std::vector<std::uint8_t> script;
  callFunction(script, "loadMovieNum", {actionPushStrings({"level.swf"}), actionPushInts({1})});
  // _level1 is the loaded movie's root, so its _root variable is readable.
  tracePath(script, "_level1", {"levelVar"});
  tracePath(script, "_level1", {"_totalframes"});

  Harness harness{parentMovie(script), dir};
  CHECK(harness.ok());
  if (!harness.ok()) {
    return;
  }
  harness.runtime->runFrameActions(harness.stage->root(), harness.movie->frames[0]);
  CHECK(harness.runtime->warnings().empty());
  for (const auto& warning : harness.runtime->warnings()) {
    std::fprintf(stderr, "    %s\n", warning.c_str());
  }
  const std::vector<std::string> expected{"level frame1", "7", "1"};
  CHECK(harness.runtime->traceLog() == expected);
  if (harness.runtime->traceLog() != expected) {
    for (const auto& trace : harness.runtime->traceLog()) {
      std::fprintf(stderr, "    trace: %s\n", trace.c_str());
    }
  }

  // unloadMovieNum leaves the level clip placed but without a timeline.
  std::vector<std::uint8_t> unload;
  callFunction(unload, "unloadMovieNum", {actionPushInts({1})});
  harness.runtime->runFrameActions(harness.stage->root(), harness.movie->frames[0]);
  CHECK(harness.runtime->warnings().empty());

  std::filesystem::remove_all(dir, error);
}

void testMissingMovieWarns() {
  const auto dir = std::filesystem::temp_directory_path() / "reflash-loadmissing";
  std::error_code error;
  std::filesystem::remove_all(dir, error);
  std::filesystem::create_directories(dir);

  std::vector<std::uint8_t> script;
  callMethod(script, pathPusher("_root", {"mc_stg"}), "loadMovie",
             {actionPushStrings({"nope.swf"})});

  Harness harness{parentMovie(script), dir};
  CHECK(harness.ok());
  if (!harness.ok()) {
    return;
  }
  harness.runtime->runFrameActions(harness.stage->root(), harness.movie->frames[0]);
  CHECK(harness.runtime->loadedMovieCount() == 0);
  CHECK(!harness.runtime->warnings().empty());

  std::filesystem::remove_all(dir, error);
}

void testLoaderHookSuppliesBytes() {
  const auto dir = std::filesystem::temp_directory_path() / "reflash-loadhook";
  std::error_code error;
  std::filesystem::remove_all(dir, error);
  std::filesystem::create_directories(dir);

  std::vector<std::uint8_t> script;
  callMethod(script, pathPusher("_root", {"mc_stg"}), "loadMovie",
             {actionPushStrings({"https://example.invalid/movie.swf"})});

  Harness harness{parentMovie(script), dir};
  CHECK(harness.ok());
  if (!harness.ok()) {
    return;
  }
  // A host loader stands in for networking.
  const auto bytes = childMovie(1, "remote frame1", "remoteVar");
  std::string requested;
  harness.runtime->setLoader([&](std::string_view url) -> std::optional<std::vector<std::uint8_t>> {
    requested = url;
    return bytes;
  });
  harness.runtime->runFrameActions(harness.stage->root(), harness.movie->frames[0]);
  CHECK(harness.runtime->warnings().empty());
  CHECK(requested == "https://example.invalid/movie.swf");
  CHECK(harness.runtime->loadedMovieCount() == 1);
  CHECK(harness.runtime->traceLog() == std::vector<std::string>{"remote frame1"});

  std::filesystem::remove_all(dir, error);
}

/// A one-frame movie whose frame 1 does `_root.<name> = 7`.
std::vector<std::uint8_t> childMovieSettingRoot(const std::string& name) {
  auto tags = tagDefineShapeRect(5, swf::Rect{0, 2000, 0, 2000}, kRed);
  std::vector<std::uint8_t> actions;
  setMemberPath(actions, "_root", {name}, actionPushInts({7}));
  appendTags(tags, tagDoAction(actions));
  appendTags(tags, tagShowFrame());
  return buildMovie(swf::Rect{0, 4000, 0, 4000}, 24.0f, 1, tags);
}

/// `_root` inside a movie loaded into a clip is level 0, unless the container
/// asked for `lockroot`. hoshi1 depends on it: stg_1.swf's star finishes the
/// stage with `_root.gotoAndStop("stageclear")`, a label that only exists on
/// main.swf's timeline.
void testLoadedMovieRootScope() {
  const auto dir = std::filesystem::temp_directory_path() / "reflash-lockroot";
  std::error_code error;
  std::filesystem::remove_all(dir, error);
  std::filesystem::create_directories(dir);
  writeFile(dir / "child.swf", childMovieSettingRoot("mark"));

  const auto run = [&](bool lockroot, const std::vector<std::string>& expected) {
    std::vector<std::uint8_t> script;
    if (lockroot) {
      setMemberPath(script, "_root", {"mc_stg", "lockroot"}, actionPushInts({1}));
    }
    callMethod(script, pathPusher("_root", {"mc_stg"}), "loadMovie",
               {actionPushStrings({"child.swf"})});
    tracePath(script, "_root", {"mark"});
    tracePath(script, "_root", {"mc_stg", "mark"});

    Harness harness{parentMovie(script), dir};
    CHECK(harness.ok());
    if (!harness.ok()) {
      return;
    }
    harness.runtime->runFrameActions(harness.stage->root(), harness.movie->frames[0]);
    CHECK(harness.runtime->warnings().empty());
    for (const auto& warning : harness.runtime->warnings()) {
      std::fprintf(stderr, "    %s\n", warning.c_str());
    }
    CHECK(harness.runtime->traceLog() == expected);
    if (harness.runtime->traceLog() != expected) {
      for (const auto& trace : harness.runtime->traceLog()) {
        std::fprintf(stderr, "    trace: %s\n", trace.c_str());
      }
    }
  };

  // Without lockroot the loaded movie writes through to level 0.
  run(false, {"7", "undefined"});
  // With lockroot its `_root` stays on the container clip.
  run(true, {"undefined", "7"});

  std::filesystem::remove_all(dir, error);
}

/// hoshi1 re-enters a stage by calling `mc_stg.loadMovie("stg_1.swf")` a second
/// time on the same clip. The reload must re-adopt the timeline cleanly: the new
/// frame-1 placement replaces the old children (no stale duplicate left over)
/// and the artwork keeps drawing (no white screen).
void testLoadMovieTwiceReloads() {
  const auto dir = std::filesystem::temp_directory_path() / "reflash-loadtwice";
  std::error_code error;
  std::filesystem::remove_all(dir, error);
  std::filesystem::create_directories(dir);
  writeFile(dir / "child.swf", childMovie(2, "child frame1", "childVar"));

  std::vector<std::uint8_t> script;
  const auto load = [&script]() {
    callMethod(script, pathPusher("_root", {"mc_stg"}), "loadMovie",
               {actionPushStrings({"child.swf"})});
  };
  load();
  tracePath(script, "_root", {"mc_stg", "childVar"});
  load();
  tracePath(script, "_root", {"mc_stg", "childVar"});

  Harness harness{parentMovie(script), dir};
  CHECK(harness.ok());
  if (!harness.ok()) {
    return;
  }
  harness.runtime->runFrameActions(harness.stage->root(), harness.movie->frames[0]);

  CHECK(harness.runtime->warnings().empty());
  for (const auto& warning : harness.runtime->warnings()) {
    std::fprintf(stderr, "    %s\n", warning.c_str());
  }
  CHECK(harness.runtime->loadedMovieCount() == 2);

  const auto& traces = harness.runtime->traceLog();
  const std::vector<std::string> expected{"child frame1", "7", "child frame1", "7"};
  CHECK(traces == expected);
  if (traces != expected) {
    for (const auto& trace : traces) {
      std::fprintf(stderr, "    trace: %s\n", trace.c_str());
    }
  }

  DisplayObject* clip = harness.stage->root().childAt(0);
  CHECK(clip != nullptr);
  if (clip != nullptr) {
    auto* movie_clip = static_cast<MovieClipObject*>(clip);
    CHECK(movie_clip->totalFrames() == 2);
    // Re-adoption replaces the placed child instead of stacking a second copy.
    CHECK(movie_clip->childCount() == 1);
  }

  // The reloaded timeline still draws its artwork; a white stage would fail here.
  reflash::BackendSW backend;
  harness.stage->render(backend);
  const auto pixel = harness.stage->surface().getPixel(10, 10);
  CHECK(pixel.r == kRed.r && pixel.g == kRed.g && pixel.b == kRed.b);
  CHECK(pixel.a == 255);

  harness.stage->advanceFrame();
  harness.stage->render(backend);
  CHECK(harness.runtime->warnings().empty());
  harness.stage->releaseTextures(backend);

  std::filesystem::remove_all(dir, error);
}

}  // namespace

int main() {
  testLoadMovieReplacesClipTimeline();
  testMovieClipLoaderEventOrder();
  testLoadMovieNumAndUnload();
  testMissingMovieWarns();
  testLoaderHookSuppliesBytes();
  testLoadedMovieRootScope();
  testLoadMovieTwiceReloads();

  if (g_failures == 0) {
    std::printf("load_movie: all checks passed\n");
    return 0;
  }
  std::fprintf(stderr, "load_movie: %d check(s) failed\n", g_failures);
  return 1;
}
