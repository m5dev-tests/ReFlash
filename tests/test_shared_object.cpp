#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "avm/avm1/action.h"
#include "avm/avm1/clip.h"
#include "avm/avm1/shared_object.h"
#include "core/scriptobject.h"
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

using reflash::MovieDefinition;
using reflash::Stage;
using namespace reflash::test;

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

/// Runs `actions` on a one-frame movie and returns the runtime's traces.
struct RunResult {
  std::vector<std::string> traces;
  std::vector<std::string> warnings;
};

RunResult runActions(const std::vector<std::uint8_t>& actions, const std::string& identity,
                     bool flush_on_shutdown = false) {
  RunResult result;
  auto tags = tagDoAction(actions);
  appendTags(tags, tagShowFrame());
  const auto bytes = buildMovie(swf::Rect{0, 0, 400, 400}, 24.0f, 1, tags);
  Fixture fixture{bytes};
  if (!fixture.ok()) {
    result.warnings.push_back("fixture failed");
    return result;
  }
  reflash::avm1::Runtime runtime{*fixture.movie, *fixture.stage};
  runtime.setMovieIdentity(identity);
  runtime.installHooks();
  runtime.runFrameActions(fixture.stage->root(), fixture.movie->frames[0]);
  if (flush_on_shutdown) {
    runtime.flushSharedObjects();
  }
  result.traces = runtime.traceLog();
  result.warnings = runtime.warnings();
  return result;
}

/// ActionCallFunction pops (name, count, args...), so the stack is
/// pushed as args..., count, name.
void appendCallFunction(std::vector<std::uint8_t>& actions, const std::string& name,
                        const std::vector<std::vector<std::uint8_t>>& args) {
  for (const auto& arg : args) {
    appendTags(actions, arg);
  }
  appendTags(actions, actionPushInts({static_cast<std::int32_t>(args.size())}));
  appendTags(actions, actionPushStrings({name}));
  appendTags(actions, actionSimple(0x3D));  // CallFunction
}

/// `so = SharedObject.getLocal("save")`
std::vector<std::uint8_t> actionsGetLocal() {
  std::vector<std::uint8_t> actions;
  appendCallFunction(actions, "SharedObject.getLocal", {actionPushStrings({"save"})});
  appendTags(actions, actionPushStrings({"so"}));
  appendTags(actions, actionSimple(0x1D));  // SetVariable
  return actions;
}

/// `so.data.<key> = <value>`, where `value` pushes one atom.
void appendSetData(std::vector<std::uint8_t>& actions, const std::string& key,
                   const std::vector<std::uint8_t>& value) {
  appendTags(actions, actionPushStrings({"so"}));
  appendTags(actions, actionSimple(0x1C));  // GetVariable
  appendTags(actions, actionPushStrings({"data"}));
  appendTags(actions, actionSimple(0x4E));  // GetMember
  appendTags(actions, actionPushStrings({key}));
  appendTags(actions, value);
  appendTags(actions, actionSimple(0x4F));  // SetMember
}

/// `trace(so.data.<key>)` or `trace(so.data.<key>.<member>)`.
void appendTraceData(std::vector<std::uint8_t>& actions, const std::string& key,
                     const std::string& member = {}) {
  appendTags(actions, actionPushStrings({"so"}));
  appendTags(actions, actionSimple(0x1C));
  appendTags(actions, actionPushStrings({"data"}));
  appendTags(actions, actionSimple(0x4E));
  appendTags(actions, actionPushStrings({key}));
  appendTags(actions, actionSimple(0x4E));
  if (!member.empty()) {
    appendTags(actions, actionPushStrings({member}));
    appendTags(actions, actionSimple(0x4E));
  }
  appendTags(actions, actionSimple(0x26));  // Trace
}

/// `so.<method>()`
void appendCallSharedObjectMethod(std::vector<std::uint8_t>& actions, const std::string& method) {
  appendTags(actions, actionPushInts({0}));
  appendTags(actions, actionPushStrings({"so"}));
  appendTags(actions, actionSimple(0x1C));
  appendTags(actions, actionPushStrings({method}));
  appendTags(actions, actionSimple(0x52));  // CallMethod
}

// --- tests -----------------------------------------------------------------

void testJsonRoundTrip() {
  const std::string json =
      R"({"count":5,"name":"hi \"x\"\n","ok":true,"none":null,"pi":1.5,)"
      R"("list":[1,2,3],"nested":{"a":1}})";
  const auto value = reflash::avm1::deserializeSharedObject(json);
  CHECK(!value.isUndefined());
  CHECK(value.isObject());

  auto* object = static_cast<reflash::avm2::ScriptObject*>(value.asObject());
  CHECK(object->getProperty(nullptr, reflash::avm1::internName("count")).isInt());
  CHECK(object->getProperty(nullptr, reflash::avm1::internName("count")).toInt32() == 5);
  CHECK(reflash::avm1::toString(object->getProperty(nullptr, reflash::avm1::internName("name"))) ==
        "hi \"x\"\n");
  CHECK(object->getProperty(nullptr, reflash::avm1::internName("ok")).isBool());
  CHECK(object->getProperty(nullptr, reflash::avm1::internName("none")).isNull());
  CHECK(object->getProperty(nullptr, reflash::avm1::internName("pi")).asDouble() == 1.5);

  const auto list = object->getProperty(nullptr, reflash::avm1::internName("list"));
  CHECK(list.isObject());
  CHECK(list.asObject()->kind == reflash::GcKind::Array);
  CHECK(static_cast<reflash::avm2::ArrayObject*>(list.asObject())->length() == 3);

  // Re-serializing a re-parsed value is idempotent.
  const std::string written = reflash::avm1::serializeSharedObject(value);
  const auto again = reflash::avm1::deserializeSharedObject(written);
  const std::string rewritten = reflash::avm1::serializeSharedObject(again);
  const std::string twice = reflash::avm1::serializeSharedObject(
      reflash::avm1::deserializeSharedObject(rewritten));
  CHECK(rewritten == twice);
  CHECK(rewritten == written);

  CHECK(reflash::avm1::deserializeSharedObject("{not json").isUndefined());
}

void testSharedObjectPersistsAcrossRuns() {
  const auto root = std::filesystem::temp_directory_path() / "reflash-so-test";
  std::error_code error;
  std::filesystem::remove_all(root, error);
  reflash::avm1::setSharedObjectRootOverride(root);

  const std::string identity = "/games/hoshi1.swf";

  // Run 1: write values and flush.
  std::vector<std::uint8_t> write = actionsGetLocal();
  appendSetData(write, "count", actionPushInts({5}));
  appendSetData(write, "name", actionPushStrings({"hello"}));
  {
    // so.data.list = [1, 2, 3]
    appendTags(write, actionPushStrings({"so"}));
    appendTags(write, actionSimple(0x1C));
    appendTags(write, actionPushStrings({"data"}));
    appendTags(write, actionSimple(0x4E));
    appendTags(write, actionPushStrings({"list"}));
    appendTags(write, actionPushInts({1, 2, 3}));
    appendTags(write, actionInitArray(3));
    appendTags(write, actionSimple(0x4F));  // SetMember
  }
  appendCallSharedObjectMethod(write, "flush");
  const auto first = runActions(write, identity);
  CHECK(first.warnings.empty());
  for (const auto& warning : first.warnings) {
    std::fprintf(stderr, "    %s\n", warning.c_str());
  }

  const std::string hash = reflash::avm1::movieIdentityHash(identity);
  const auto path = reflash::avm1::sharedObjectPath(hash, "save");
  CHECK(std::filesystem::exists(path));

  // Run 2: a fresh runtime reloads the file.
  std::vector<std::uint8_t> read = actionsGetLocal();
  appendTraceData(read, "count");
  appendTraceData(read, "name");
  appendTraceData(read, "list", "length");
  const auto second = runActions(read, identity);
  CHECK(second.warnings.empty());
  CHECK(second.traces.size() == 3);
  if (second.traces.size() == 3) {
    CHECK(second.traces[0] == "5");
    CHECK(second.traces[1] == "hello");
    CHECK(second.traces[2] == "3");
  }

  // Run 3: clear() wipes the data and deletes the file.
  std::vector<std::uint8_t> clear = actionsGetLocal();
  appendCallSharedObjectMethod(clear, "clear");
  appendTraceData(clear, "count");
  const auto third = runActions(clear, identity);
  CHECK(third.warnings.empty());
  CHECK(third.traces.size() == 1);
  if (third.traces.size() == 1) {
    CHECK(third.traces[0] == "undefined");
  }
  CHECK(!std::filesystem::exists(path));

  std::filesystem::remove_all(root, error);
  reflash::avm1::setSharedObjectRootOverride(std::nullopt);
}

void testSharedObjectAutoFlushOnShutdown() {
  const auto root = std::filesystem::temp_directory_path() / "reflash-so-autosave";
  std::error_code error;
  std::filesystem::remove_all(root, error);
  reflash::avm1::setSharedObjectRootOverride(root);

  const std::string identity = "/games/autosave.swf";
  std::vector<std::uint8_t> write = actionsGetLocal();
  appendSetData(write, "score", actionPushInts({42}));
  const auto first = runActions(write, identity, /*flush_on_shutdown=*/true);
  CHECK(first.warnings.empty());

  std::vector<std::uint8_t> read = actionsGetLocal();
  appendTraceData(read, "score");
  const auto second = runActions(read, identity);
  CHECK(second.traces.size() == 1);
  if (second.traces.size() == 1) {
    CHECK(second.traces[0] == "42");
  }

  std::filesystem::remove_all(root, error);
  reflash::avm1::setSharedObjectRootOverride(std::nullopt);
}

void testSharedObjectsAreSeparatedPerMovie() {
  const auto root = std::filesystem::temp_directory_path() / "reflash-so-scope";
  std::error_code error;
  std::filesystem::remove_all(root, error);
  reflash::avm1::setSharedObjectRootOverride(root);

  std::vector<std::uint8_t> write = actionsGetLocal();
  appendSetData(write, "only", actionPushStrings({"first"}));
  appendCallSharedObjectMethod(write, "flush");
  (void)runActions(write, "/games/a.swf");

  std::vector<std::uint8_t> read = actionsGetLocal();
  appendTraceData(read, "only");
  const auto other = runActions(read, "/games/b.swf");
  CHECK(other.traces.size() == 1);
  if (other.traces.size() == 1) {
    CHECK(other.traces[0] == "undefined");
  }

  std::filesystem::remove_all(root, error);
  reflash::avm1::setSharedObjectRootOverride(std::nullopt);
}

}  // namespace

int main() {
  testJsonRoundTrip();
  testSharedObjectPersistsAcrossRuns();
  testSharedObjectAutoFlushOnShutdown();
  testSharedObjectsAreSeparatedPerMovie();

  if (g_failures == 0) {
    std::printf("shared_object: all checks passed\n");
    return 0;
  }
  std::fprintf(stderr, "shared_object: %d check(s) failed\n", g_failures);
  return 1;
}
