#include <cstdlib>
#include "avm/avm1/clip.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <limits>
#include <fstream>
#include <cmath>
#include <string>
#include <utility>

#include "avm/avm1/shared_object.h"
#include "render/displaylist.h"

namespace reflash::avm1 {
namespace {

/// Splits a Flash path into segments: "/a/b", "a.b" and "_root.a" all work.
std::vector<std::string> splitPath(std::string_view path) {
  std::vector<std::string> parts;
  std::string current;
  for (const char ch : path) {
    if (ch == '.' || ch == '/') {
      if (!current.empty()) {
        parts.push_back(current);
        current.clear();
      }
      continue;
    }
    current.push_back(ch);
  }
  if (!current.empty()) {
    parts.push_back(current);
  }
  return parts;
}


constexpr double kRadiansPerDegree = 3.14159265358979323846 / 180.0;

/// ScriptObject view of an atom, or nullptr for non-objects and strings/doubles.
avm2::ScriptObject* asScriptObject(Atom value) {
  if (!value.isObject() || !isScriptObjectKind(value.asObject()->kind)) {
    return nullptr;
  }
  return static_cast<avm2::ScriptObject*>(value.asObject());
}

bool isStringValue(Atom value) {
  return value.isObject() && value.asObject()->kind == GcKind::String;
}

/// Rotation of a Mat2D in degrees, derived from its linear part.
double rotationOf(const Mat2D& matrix) {
  return std::atan2(static_cast<double>(matrix.b), static_cast<double>(matrix.a)) /
         kRadiansPerDegree;
}

}  // namespace

// --- ClipObject ------------------------------------------------------------

ClipObject::ClipObject(Runtime& runtime, DisplayObject* target)
    : avm2::ScriptObject(nullptr, GcKind::Object), runtime_(&runtime), target_(target) {}

bool ClipObject::tryGetProperty(avm2::MethodEnv* env, StringId name, Atom& out) {
  if (runtime_ == nullptr || target_ == nullptr) {
    return avm2::ScriptObject::tryGetProperty(env, name, out);
  }
  const std::string_view text = globalStrings().view(name);
  if (runtime_->readClipProperty(*target_, text, out)) {
    return true;
  }
  if (Atom method = runtime_->clipMethod(*target_, text); !method.isUndefined()) {
    out = method;
    return true;
  }
  // Child clips are reachable as members: _root.box, this.inner, ...
  if (DisplayObject* child = runtime_->childClip(*target_, text)) {
    out = runtime_->clipValue(*child);
    return true;
  }
  return avm2::ScriptObject::tryGetProperty(env, name, out);
}

bool ClipObject::trySetProperty(avm2::MethodEnv* env, StringId name, Atom value) {
  if (runtime_ != nullptr && target_ != nullptr) {
    const std::string_view text = globalStrings().view(name);
    if (runtime_->writeClipProperty(*target_, text, value)) {
      return true;
    }
  }
  return avm2::ScriptObject::trySetProperty(env, name, value);
}

// --- Runtime ---------------------------------------------------------------

Runtime::Runtime(MovieDefinition& movie, Stage& stage)
    : movie_(&movie), stage_(&stage), root_(&stage.root()) {
  setMovieIdentity(movie_identity_);
  clip_movies_[root_] = movie_;
  buildGlobals();
}

Runtime::~Runtime() = default;

void Runtime::buildGlobals() {
  globals_ = defaultHeap().allocate<avm2::ScriptObject>(nullptr, GcKind::Object);

  // Global functions the interpreter and common movies rely on.
  setGlobal("trace", FunctionObject::makeNative("trace", [](Runtime& runtime, Atom,
                                                           std::span<const Atom> args) {
              std::string line;
              for (std::size_t i = 0; i < args.size(); ++i) {
                if (i != 0) {
                  line += ' ';
                }
                line += toString(args[i]);
              }
              runtime.trace(line);
              return Atom::undefined();
            }));

  setGlobal("setInterval", FunctionObject::makeNative(
                               "setInterval", [](Runtime& runtime, Atom, std::span<const Atom> args) {
                                 if (args.empty()) {
                                   return Atom::undefined();
                                 }
                                 Atom callback = args[0];
                                 std::string name;
                                 std::string argument;
                                 double interval = 0.0;
                                 if (isFunction(callback)) {
                                   interval = args.size() > 1 ? toNumber(args[1]) : 0.0;
                                   argument = args.size() > 2 ? toString(args[2]) : std::string{};
                                 } else {
                                   name = toString(callback);
                                   interval = args.size() > 1 ? toNumber(args[1]) : 0.0;
                                   argument = args.size() > 2 ? toString(args[2]) : std::string{};
                                   callback = runtime.getGlobal(name);
                                 }
                                 return Atom::makeInt(static_cast<std::int32_t>(
                                     runtime.startInterval(callback, name, argument, interval)));
                               }));

  setGlobal("clearInterval", FunctionObject::makeNative(
                                 "clearInterval", [](Runtime& runtime, Atom, std::span<const Atom> args) {
                                   if (!args.empty()) {
                                     runtime.stopInterval(
                                         static_cast<std::uint32_t>(toNumber(args[0])));
                                   }
                                   return Atom::undefined();
                                 }));

  setGlobal("getTimer", FunctionObject::makeNative(
                            "getTimer", [](Runtime& runtime, Atom, std::span<const Atom>) {
                              return Atom::makeDouble(runtime.elapsedMilliseconds());
                            }));

  setGlobal("Number", FunctionObject::makeNative("Number", [](Runtime&, Atom, std::span<const Atom> args) {
              return Atom::makeDouble(args.empty() ? 0.0 : toNumber(args[0]));
            }));
  setGlobal("String", FunctionObject::makeNative("String", [](Runtime&, Atom, std::span<const Atom> args) {
              return makeString(args.empty() ? std::string{} : toString(args[0]));
            }));
  setGlobal("Boolean", FunctionObject::makeNative("Boolean", [](Runtime&, Atom, std::span<const Atom> args) {
              return Atom::boolean(!args.empty() && toBoolean(args[0]));
            }));
  setGlobal("isNaN", FunctionObject::makeNative("isNaN", [](Runtime&, Atom, std::span<const Atom> args) {
              return Atom::boolean(args.empty() || std::isnan(toNumber(args[0])));
            }));
  setGlobal("parseInt", FunctionObject::makeNative(
                            "parseInt", [](Runtime&, Atom, std::span<const Atom> args) {
                              if (args.empty()) {
                                return Atom::makeDouble(std::nan(""));
                              }
                              const std::string text = toString(args[0]);
                              int base = args.size() > 1 ? args[1].toInt32() : 10;
                              if (base < 2 || base > 36) {
                                base = 10;
                              }
                              char* end = nullptr;
                              const long value = std::strtol(text.c_str(), &end, base);
                              if (end == text.c_str()) {
                                return Atom::makeDouble(std::nan(""));
                              }
                              return Atom::makeDouble(static_cast<double>(value));
                            }));
  setGlobal("parseFloat", FunctionObject::makeNative(
                              "parseFloat", [](Runtime&, Atom, std::span<const Atom> args) {
                                if (args.empty()) {
                                  return Atom::makeDouble(std::nan(""));
                                }
                                const std::string text = toString(args[0]);
                                char* end = nullptr;
                                const double value = std::strtod(text.c_str(), &end);
                                if (end == text.c_str()) {
                                  return Atom::makeDouble(std::nan(""));
                                }
                                return Atom::makeDouble(value);
                              }));

  setGlobal("loadMovie", FunctionObject::makeNative(
                             "loadMovie", [](Runtime& runtime, Atom, std::span<const Atom> args) {
                               if (args.size() < 2) {
                                 return Atom::undefined();
                               }
                               DisplayObject* target = runtime.resolveClip(args[1]);
                               if (target == nullptr) {
                                 target = runtime.resolveTarget(toString(args[1]),
                                                                runtime.currentTarget());
                               }
                               if (target != nullptr) {
                                 (void)runtime.loadMovieInto(*target, toString(args[0]));
                               }
                               return Atom::undefined();
                             }));
  setGlobal("loadMovieNum", FunctionObject::makeNative(
                                "loadMovieNum", [](Runtime& runtime, Atom,
                                                   std::span<const Atom> args) {
                                  if (args.size() < 2) {
                                    return Atom::undefined();
                                  }
                                  (void)runtime.loadMovieIntoLevel(toString(args[0]),
                                                                   args[1].toInt32());
                                  return Atom::undefined();
                                }));
  setGlobal("unloadMovieNum", FunctionObject::makeNative(
                                  "unloadMovieNum", [](Runtime& runtime, Atom,
                                                       std::span<const Atom> args) {
                                    if (!args.empty()) {
                                      runtime.unloadMovieLevel(args[0].toInt32());
                                    }
                                    return Atom::undefined();
                                  }));
  setGlobal("MovieClipLoader", FunctionObject::makeNative(
                                   "MovieClipLoader", [](Runtime& runtime, Atom,
                                                         std::span<const Atom>) {
                                     return runtime.makeMovieClipLoader();
                                   }));

  // Sound: new Sound([targetClip]) binds later start() calls to that timeline.
  setGlobal("Sound", FunctionObject::makeNative("Sound", [](Runtime& runtime, Atom,
                                                            std::span<const Atom> args) {
              return runtime.makeSoundObject(args.empty() ? Atom::undefined() : args[0]);
            }));
  setGlobal("stopAllSounds", FunctionObject::makeNative(
                                 "stopAllSounds", [](Runtime& runtime, Atom,
                                                     std::span<const Atom>) {
                                   runtime.stopAllSounds();
                                   return Atom::undefined();
                                 }));

  // Math: AS1/AS2 exposes the ECMAScript functions and constants. Games lean on
  // it heavily for rotation maths, so an absent Math silently breaks scripts.
  {
    Atom math = makeObject();
    if (auto* object = asScriptObject(math)) {
      const auto add = [object](std::string_view name, FunctionObject::Native body) {
        object->setProperty(nullptr, internName(name),
                            FunctionObject::makeNative(std::string{name}, std::move(body)));
      };
      const auto unary = [&add](std::string_view name, double (*fn)(double)) {
        add(name, [fn](Runtime&, Atom, std::span<const Atom> args) {
          return Atom::makeDouble(fn(args.empty() ? std::nan("") : toNumber(args[0])));
        });
      };
      unary("abs", [](double value) { return std::fabs(value); });
      unary("acos", [](double value) { return std::acos(value); });
      unary("asin", [](double value) { return std::asin(value); });
      unary("atan", [](double value) { return std::atan(value); });
      unary("ceil", [](double value) { return std::ceil(value); });
      unary("cos", [](double value) { return std::cos(value); });
      unary("exp", [](double value) { return std::exp(value); });
      unary("floor", [](double value) { return std::floor(value); });
      unary("log", [](double value) { return std::log(value); });
      unary("sin", [](double value) { return std::sin(value); });
      unary("sqrt", [](double value) { return std::sqrt(value); });
      unary("tan", [](double value) { return std::tan(value); });
      // AS1 rounds halves towards +infinity, unlike C's round().
      unary("round", [](double value) { return std::floor(value + 0.5); });

      add("atan2", [](Runtime&, Atom, std::span<const Atom> args) {
        const double y = args.empty() ? std::nan("") : toNumber(args[0]);
        const double x = args.size() > 1 ? toNumber(args[1]) : std::nan("");
        return Atom::makeDouble(std::atan2(y, x));
      });
      add("pow", [](Runtime&, Atom, std::span<const Atom> args) {
        const double base = args.empty() ? std::nan("") : toNumber(args[0]);
        const double exponent = args.size() > 1 ? toNumber(args[1]) : std::nan("");
        return Atom::makeDouble(std::pow(base, exponent));
      });
      add("max", [](Runtime&, Atom, std::span<const Atom> args) {
        double result = -std::numeric_limits<double>::infinity();
        for (const auto& arg : args) {
          const double value = toNumber(arg);
          if (std::isnan(value)) {
            return Atom::makeDouble(std::nan(""));
          }
          result = std::fmax(result, value);
        }
        return Atom::makeDouble(result);
      });
      add("min", [](Runtime&, Atom, std::span<const Atom> args) {
        double result = std::numeric_limits<double>::infinity();
        for (const auto& arg : args) {
          const double value = toNumber(arg);
          if (std::isnan(value)) {
            return Atom::makeDouble(std::nan(""));
          }
          result = std::fmin(result, value);
        }
        return Atom::makeDouble(result);
      });
      add("random", [](Runtime&, Atom, std::span<const Atom>) {
        // Deterministic PRNG so a scripted run replays identically.
        static std::uint64_t state = 0x2545F4914F6CDD1Dull;
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return Atom::makeDouble(static_cast<double>(state >> 11) / 9007199254740992.0);
      });

      object->setProperty(nullptr, internName("E"), Atom::makeDouble(2.718281828459045));
      object->setProperty(nullptr, internName("LN10"), Atom::makeDouble(2.302585092994046));
      object->setProperty(nullptr, internName("LN2"), Atom::makeDouble(0.6931471805599453));
      object->setProperty(nullptr, internName("LOG10E"), Atom::makeDouble(0.4342944819032518));
      object->setProperty(nullptr, internName("LOG2E"), Atom::makeDouble(1.4426950408889634));
      object->setProperty(nullptr, internName("PI"), Atom::makeDouble(3.141592653589793));
      object->setProperty(nullptr, internName("SQRT1_2"), Atom::makeDouble(0.7071067811865476));
      object->setProperty(nullptr, internName("SQRT2"), Atom::makeDouble(1.4142135623730951));
      setGlobal("Math", math);
    }
  }

  // Key: isDown/getCode plus the onKeyDown/onKeyUp listener list.
  {
    Atom key = makeObject();
    if (auto* key_object = asScriptObject(key)) {
      key_object->setProperty(
          nullptr, internName("isDown"),
          FunctionObject::makeNative("isDown", [](Runtime& runtime, Atom,
                                                  std::span<const Atom> args) {
            return Atom::boolean(!args.empty() && runtime.isKeyDown(args[0].toInt32()));
          }));
      key_object->setProperty(
          nullptr, internName("getCode"),
          FunctionObject::makeNative("getCode", [](Runtime& runtime, Atom,
                                                   std::span<const Atom>) {
            return Atom::makeInt(runtime.lastKeyCode());
          }));
      key_object->setProperty(
          nullptr, internName("addListener"),
          FunctionObject::makeNative("addListener", [](Runtime& runtime, Atom,
                                                       std::span<const Atom> args) {
            if (!args.empty() &&
                std::find(runtime.key_listeners_.begin(), runtime.key_listeners_.end(),
                          args[0]) == runtime.key_listeners_.end()) {
              runtime.key_listeners_.push_back(args[0]);
            }
            return Atom::boolean(true);
          }));
      key_object->setProperty(
          nullptr, internName("removeListener"),
          FunctionObject::makeNative("removeListener", [](Runtime& runtime, Atom,
                                                          std::span<const Atom> args) {
            if (!args.empty()) {
              runtime.key_listeners_.erase(
                  std::remove(runtime.key_listeners_.begin(), runtime.key_listeners_.end(),
                              args[0]),
                  runtime.key_listeners_.end());
            }
            return Atom::boolean(true);
          }));
      setGlobal("Key", key);
    }
  }

  // SharedObject.getLocal(name, [localPath]): persistent per-movie storage.
  {
    Atom shared_object = makeObject();
    auto* object = static_cast<avm2::ScriptObject*>(shared_object.asObject());
    object->setProperty(nullptr, internName("getLocal"),
                        FunctionObject::makeNative(
                            "getLocal", [](Runtime& runtime, Atom,
                                           std::span<const Atom> args) -> Atom {
                              if (args.empty()) {
                                return Atom::undefined();
                              }
                              const std::string name = toString(args[0]);
                              const std::string local_path =
                                  args.size() > 1 ? toString(args[1]) : std::string{};
                              return runtime.getLocalSharedObject(name, local_path);
                            }));
    setGlobal("SharedObject", shared_object);
  }

  // _root / _level0 point at the main timeline.
  Atom root_value = clipValue(*root_);
  setGlobal("_root", root_value);
  setGlobal("_level0", root_value);
  setGlobal("_global", Atom::makeObject(globals_));
}

void Runtime::installHooks() {
  if (hooks_installed_) {
    return;
  }
  hooks_installed_ = true;
  // The stage hook runs after each PlaceObject applies its fields, which is
  // exactly when clip actions and variable-bound text need to be wired up.
  stage_->setPlaceHook([this](DisplayObject& object, const swf::PlaceObjectTag& place) {
    dispatchPlacement(object, place);
  });
  root_->setPlaceHook(stage_->placeHookRef());
  // Timeline removals destroy clips that scripts may still hold, so drop those
  // references before the object dies.
  stage_->setDetachHook([this](DisplayObject& object) { forgetObject(object); });
  root_->setDetachHook(stage_->detachHookRef());
  // Frame scripts run whenever the playhead enters a frame, including sprite
  // timelines (child clips inherit the sink through dispatchPlacement).
  root_->setFrameScriptHook(this);
  installHooksOn(*root_);
  // Movie-level DoInitAction blocks run once, before the first frame.
  for (const auto& actions : movie_->init_actions) {
    (void)runScript(*root_, actions);
  }
  seedTextFields();
}

void Runtime::startPlayback() {
  if (started_) {
    return;
  }
  started_ = true;
  installHooks();
  // The stage's constructor placed frame 1 before the hooks existed, so replay
  // the placements: that registers clip actions and fires their load events.
  root_->rebuild();
  // rebuild() ran the root's frame-1 actions; nested clips still need theirs.
  for (const auto& child : root_->children()) {
    startTimeline(*child);
  }
}

void Runtime::startTimeline(DisplayObject& object) {
  if (auto* clip = dynamic_cast<MovieClipObject*>(&object)) {
    const CharacterDictionary& characters =
        clip->dictionary() != nullptr ? *clip->dictionary() : movie_->characters;
    if (const auto* sprite = characters.findSprite(clip->characterId())) {
      runInitActions(object, *sprite);
    }
    if (const swf::TimelineFrame* frame = clip->frameAt(clip->currentFrame())) {
      runFrameActions(*clip, *frame);
    }
  }
  if (object.isContainer()) {
    for (const auto& child : static_cast<DisplayObjectContainer&>(object).children()) {
      startTimeline(*child);
    }
  }
}

void Runtime::installHooksOn(DisplayObject& object) {
  auto* clip = dynamic_cast<MovieClipObject*>(&object);
  if (clip == nullptr) {
    return;
  }
  clip->setFrameScriptHook(this);
  clip->setPlaceHook(stage_->placeHookRef());
  for (std::size_t i = 0; i < clip->childCount(); ++i) {
    installHooksOn(*clip->childAt(i));
  }
}

void Runtime::advance(double delta_ms) {
  elapsed_ms_ += delta_ms;
  updateDrag();
  for (auto& interval : intervals_) {
    interval.elapsed_ms += delta_ms;
    if (interval.interval_ms <= 0.0) {
      continue;
    }
    while (interval.elapsed_ms >= interval.interval_ms) {
      interval.elapsed_ms -= interval.interval_ms;
      ++interval_fires_;
      if (isFunction(interval.callback)) {
        std::vector<Atom> args;
        if (!interval.argument.empty()) {
          args.push_back(makeString(interval.argument));
        }
        (void)callFunction(interval.callback, Atom::undefined(), args);
      } else if (!interval.function_name.empty()) {
        std::vector<Atom> args;
        if (!interval.argument.empty()) {
          args.push_back(makeString(interval.argument));
        }
        (void)callFunction(getGlobal(interval.function_name), Atom::undefined(), args);
      }
      if (interval.interval_ms <= 0.0) {
        break;
      }
    }
  }
}

void Runtime::runFrameActions(DisplayObject& clip, const swf::TimelineFrame& frame) {
  for (const auto& actions : frame.actions) {
    const Result result = runScript(clip, actions);
    if (!result.ok()) {
      warn("frame action failed: " + result.message);
    }
  }
}

Result Runtime::runScript(DisplayObject& clip, std::span<const std::uint8_t> code) {
  Result result = run(*this, code, &clip);
  if (!result.ok()) {
    warn("script failed: " + result.message);
  }
  return result;
}

void Runtime::dispatchPlacement(DisplayObject& object, const swf::PlaceObjectTag& place) {
  // Per-instance clip actions (onLoad, onEnterFrame, ...).
  if (!place.clip_actions.empty()) {
    clip_actions_[&object] = place.clip_actions;
    // Attach an enter-frame tick to the owning clip so the handlers run.
    if (auto* owner = dynamic_cast<MovieClipObject*>(object.parent())) {
      owner->addFrameListener(&object);
    }
  }
  if (auto* clip = dynamic_cast<MovieClipObject*>(&object)) {
    // DoInitAction blocks run once, the first time the sprite appears.
    const CharacterDictionary& characters =
        clip->dictionary() != nullptr ? *clip->dictionary() : movie_->characters;
    if (const auto* sprite = characters.findSprite(clip->characterId())) {
      runInitActions(object, *sprite);
    }
    clip->setFrameScriptHook(this);
  }
  if (auto* edit = dynamic_cast<EditTextObject*>(&object)) {
    // Variable-bound fields take their text from the variable they point at.
    if (!edit->definition().variable_name.empty()) {
      Atom value = getVariable(edit->definition().variable_name, {}, Atom::undefined());
      if (!value.isUndefined()) {
        edit->setText(toString(value));
      }
    }
  }
  // Flash fires initialize and construct when the instance is created, and load
  // once its first frame is ready. Frame 1's actions run afterwards, from the
  // enterFrame() that follows this hook, so that they see the frame's display
  // list *and* whatever the clip actions just defined (hoshi1's tiles read
  // `stgnum`, which only their construct handler sets).
  fireClipEvent(object, swf::ClipEventInitialize);
  fireClipEvent(object, swf::ClipEventConstruct);
  fireClipEvent(object, swf::ClipEventLoad);
}

void Runtime::seedTextFields() {
  // Variable-bound fields pick up whatever the variable already holds; fields
  // with an empty variable keep their authored text.
  std::vector<DisplayObject*> stack{root_};
  while (!stack.empty()) {
    DisplayObject* object = stack.back();
    stack.pop_back();
    if (object == nullptr) {
      continue;
    }
    if (auto* edit = dynamic_cast<EditTextObject*>(object)) {
      const std::string& variable = edit->definition().variable_name;
      if (!variable.empty()) {
        const Atom value = getVariable(variable, {}, Atom::undefined());
        if (!value.isUndefined()) {
          edit->setText(toString(value));
        }
      }
    }
    if (const auto* container = dynamic_cast<const DisplayObjectContainer*>(object)) {
      for (const auto& child : container->children()) {
        stack.push_back(child.get());
      }
    }
  }
}

void Runtime::runInitActions(DisplayObject& object, const swf::SpriteDefinition& sprite) {
  if (sprite.init_actions.empty() || init_ran_[&object]) {
    return;
  }
  init_ran_[&object] = true;
  for (const auto& actions : sprite.init_actions) {
    runScript(object, actions);
  }
}

void Runtime::fireClipEvent(DisplayObject& object, std::uint32_t event) {
  const auto found = clip_actions_.find(&object);
  if (found == clip_actions_.end()) {
    return;
  }
  for (const auto& record : found->second) {
    if ((record.events & event) == 0) {
      continue;
    }
    (void)runScript(object, record.actions);
  }
}

void Runtime::fireClipHandler(DisplayObject& object, std::string_view handler) {
  const Atom target = clipValue(object);
  if (target.isUndefined()) {
    return;
  }
  const Atom callback = getMember(target, handler);
  if (std::getenv("REFLASH_TRACE_INPUT") != nullptr) {
    std::fprintf(stderr, "[handler] %s id=%u .%s function=%d\n", object.name().c_str(),
                 static_cast<unsigned>(object.characterId()), std::string(handler).c_str(),
                 isFunction(callback) ? 1 : 0);
  }
  if (isFunction(callback)) {
    (void)callFunction(callback, target, {});
  }
}

void Runtime::onClipEvent(DisplayObject& object, std::uint32_t event) {
  fireClipEvent(object, event);
}

// --- variables -------------------------------------------------------------

Atom Runtime::getVariable(std::string_view path, std::span<const Atom> scope, Atom this_value) {
  const auto parts = splitPath(path);
  if (parts.empty()) {
    return Atom::undefined();
  }

  // Innermost scope first, then `this`, then the current clip, then globals.
  Atom base = Atom::undefined();
  bool found_base = false;
  if (parts[0] == "this") {
    // `this` is the call's receiver, not a resolvable clip path.
    base = this_value;
    found_base = true;
  }
  for (auto it = scope.rbegin(); it != scope.rend() && !found_base; ++it) {
    auto* object = asScriptObject(*it);
    if (object == nullptr) {
      continue;
    }
    Atom candidate;
    if (object->tryGetProperty(nullptr, internName(parts[0]), candidate)) {
      base = candidate;
      found_base = true;
    }
  }
  if (!found_base) {
    if (auto* object = asScriptObject(this_value)) {
      Atom candidate;
      if (object->tryGetProperty(nullptr, internName(parts[0]), candidate)) {
        base = candidate;
        found_base = true;
      }
    }
  }
  if (!found_base && (parts[0] == "_root" || parts[0] == "_level0")) {
    // `_root` is per movie: inside a loadMovie() target it is that clip.
    base = clipValue(*rootFor(currentTarget()));
    found_base = true;
  }
  if (!found_base) {
    if (DisplayObject* clip = resolveTarget(parts[0], currentTarget())) {
      base = clipValue(*clip);
      found_base = true;
    }
  }
  if (!found_base) {
    base = getGlobal(parts[0]);
    if (base.isUndefined() && parts.size() > 1) {
      return Atom::undefined();
    }
  }
  for (std::size_t i = 1; i < parts.size(); ++i) {
    base = getMember(base, parts[i]);
    if (base.isUndefined()) {
      return base;
    }
  }
  return base;
}

void Runtime::setVariable(std::string_view path, Atom value, std::span<const Atom> scope,
                          Atom this_value) {
  const auto parts = splitPath(path);
  if (parts.empty()) {
    return;
  }
  if (parts.size() > 1) {
    Atom target = getVariable(parts.front(), scope, this_value);
    for (std::size_t i = 1; i + 1 < parts.size(); ++i) {
      target = getMember(target, parts[i]);
    }
    if (target.isObject()) {
      setMember(target, parts.back(), value);
    }
    syncTextFields(path, value);
    return;
  }

  // Existing binding in the scope chain wins; otherwise define on `this`.
  for (auto it = scope.rbegin(); it != scope.rend(); ++it) {
    auto* object = asScriptObject(*it);
    if (object == nullptr) {
      continue;
    }
    Atom existing;
    if (object->tryGetProperty(nullptr, internName(parts[0]), existing)) {
      object->trySetProperty(nullptr, internName(parts[0]), value);
      syncTextFields(path, value);
      return;
    }
  }
  if (auto* object = asScriptObject(this_value)) {
    object->trySetProperty(nullptr, internName(parts[0]), value);
  } else {
    setGlobal(parts[0], value);
  }
  syncTextFields(path, value);
}

void Runtime::deleteVariable(std::string_view path, std::span<const Atom> scope, Atom this_value) {
  const auto parts = splitPath(path);
  if (parts.empty()) {
    return;
  }
  for (auto it = scope.rbegin(); it != scope.rend(); ++it) {
    auto* object = asScriptObject(*it);
    if (object != nullptr && object->deleteProperty(internName(parts[0]))) {
      return;
    }
  }
  if (auto* object = asScriptObject(this_value)) {
    object->deleteProperty(internName(parts[0]));
  }
}

void Runtime::syncTextFields(std::string_view path, Atom value) {
  const std::string text = toString(value);
  // Walk every placed text field; a field is bound when its variable path ends
  // with the name just assigned (Flash resolves relative to the owner clip).
  std::vector<DisplayObject*> stack{root_};
  while (!stack.empty()) {
    DisplayObject* object = stack.back();
    stack.pop_back();
    if (object == nullptr) {
      continue;
    }
    if (auto* edit = dynamic_cast<EditTextObject*>(object)) {
      const std::string& variable = edit->definition().variable_name;
      if (!variable.empty()) {
        const bool matches =
            variable == path ||
            (variable.size() > path.size() &&
             variable.compare(variable.size() - path.size(), path.size(), path) == 0 &&
             variable[variable.size() - path.size() - 1] == '.');
        if (matches) {
          edit->setText(text);
        }
      }
    }
    if (const auto* container = dynamic_cast<const DisplayObjectContainer*>(object)) {
      for (const auto& child : container->children()) {
        stack.push_back(child.get());
      }
    }
  }
}

Atom Runtime::getGlobal(std::string_view name) {
  Atom value;
  if (globals_ != nullptr && globals_->tryGetProperty(nullptr, internName(name), value)) {
    return value;
  }
  return Atom::undefined();
}

void Runtime::setGlobal(std::string_view name, Atom value) {
  if (globals_ != nullptr) {
    globals_->trySetProperty(nullptr, internName(name), value);
  }
}

// --- members ---------------------------------------------------------------

Atom Runtime::getMember(Atom object, std::string_view name) {
  if (!object.isObject()) {
    if (isStringValue(object) && name == "length") {
      return Atom::makeInt(static_cast<std::int32_t>(toString(object).size()));
    }
    return Atom::undefined();
  }
  auto* script_object = asScriptObject(object);
  if (script_object == nullptr) {
    return Atom::undefined();
  }
  Atom out;
  if (script_object->tryGetProperty(nullptr, internName(name), out)) {
    return out;
  }
  return Atom::undefined();
}

void Runtime::setMember(Atom object, std::string_view name, Atom value) {
  if (auto* script_object = asScriptObject(object)) {
    script_object->trySetProperty(nullptr, internName(name), value);
  }
}

bool Runtime::deleteMember(Atom object, std::string_view name) {
  auto* script_object = asScriptObject(object);
  return script_object != nullptr && script_object->deleteProperty(internName(name));
}

Atom Runtime::callFunction(Atom function, Atom this_value, std::span<const Atom> args) {
  if (auto* fn = asFunction(function)) {
    return fn->invoke(*this, this_value, args);
  }
  return Atom::undefined();
}

Atom Runtime::makeEnumerator(Atom value) {
  std::vector<Atom> keys;
  if (auto* object = asScriptObject(value)) {
    for (const StringId key : object->ownKeys()) {
      keys.push_back(makeString(globalStrings().view(key)));
    }
  }
  return makeArray(std::move(keys));
}

// --- clips -----------------------------------------------------------------

Atom Runtime::clipValue(DisplayObject& object) {
  if (ClipObject* clip = clipObject(object)) {
    return Atom::makeObject(clip);
  }
  return Atom::undefined();
}

ClipObject* Runtime::clipObject(DisplayObject& object) {
  const auto found = clip_objects_.find(&object);
  if (found != clip_objects_.end()) {
    return found->second;
  }
  auto* clip = defaultHeap().allocate<ClipObject>(*this, &object);
  clip_objects_[&object] = clip;
  return clip;
}

DisplayObject* Runtime::resolveClip(Atom value, DisplayObject* relative_to) {
  if (!value.isObject()) {
    return nullptr;
  }
  if (value.asObject()->kind == GcKind::String) {
    const auto id = static_cast<StringObject*>(value.asObject())->id;
    return resolveTarget(globalStrings().view(id),
                         relative_to != nullptr ? relative_to : currentTarget());
  }
  auto* clip = dynamic_cast<ClipObject*>(value.asObject());
  return clip != nullptr ? clip->target() : nullptr;
}

std::size_t Runtime::clipBytes(const DisplayObject& target) const {
  const auto found = clip_bytes_.find(&target);
  return found != clip_bytes_.end() ? found->second : movie_bytes_;
}

DisplayObject* Runtime::childClip(DisplayObject& parent, std::string_view name) {
  const auto* container = dynamic_cast<const DisplayObjectContainer*>(&parent);
  if (container == nullptr || name.empty()) {
    return nullptr;
  }
  for (const auto& child : container->children()) {
    if (child->name() == name) {
      return child.get();
    }
  }
  return nullptr;
}

DisplayObject* Runtime::resolveTarget(std::string_view path, DisplayObject* relative_to) {
  const auto parts = splitPath(path);
  if (parts.empty()) {
    return relative_to != nullptr ? relative_to : root_;
  }
  DisplayObject* current = relative_to != nullptr ? relative_to : root_;
  std::size_t index = 0;
  if (parts[0] == "_root" || parts[0] == "_level0") {
    current = rootFor(relative_to != nullptr ? relative_to : currentTarget());
    index = 1;
  } else if (parts[0] == "_parent") {
    current = current->parent() != nullptr ? current->parent() : root_;
    index = 1;
  } else if (parts[0] == "this") {
    index = 1;
  }
  for (; index < parts.size(); ++index) {
    const std::string& segment = parts[index];
    if (segment == ".." || segment == "_parent") {
      current = current->parent() != nullptr ? current->parent() : root_;
      continue;
    }
    const auto* container = dynamic_cast<const DisplayObjectContainer*>(current);
    if (container == nullptr) {
      return nullptr;
    }
    DisplayObject* next = nullptr;
    for (const auto& child : container->children()) {
      if (child->name() == segment) {
        next = child.get();
        break;
      }
    }
    if (next == nullptr) {
      return nullptr;
    }
    current = next;
  }
  return current;
}

std::string Runtime::targetPath(const DisplayObject& object) const {
  std::vector<const DisplayObject*> chain;
  for (const DisplayObject* node = &object; node != nullptr; node = node->parent()) {
    chain.push_back(node);
  }
  std::string path = "_level0";
  for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
    if (*it == root_) {
      continue;
    }
    path += '.';
    path += (*it)->name().empty() ? "instance" : (*it)->name();
  }
  return path;
}

void Runtime::play(DisplayObject& clip) {
  if (auto* movie_clip = dynamic_cast<MovieClipObject*>(&clip)) {
    movie_clip->play();
  }
}

void Runtime::stop(DisplayObject& clip) {
  if (auto* movie_clip = dynamic_cast<MovieClipObject*>(&clip)) {
    movie_clip->stop();
  }
}

void Runtime::gotoFrame(DisplayObject& clip, std::string_view frame, bool play_after) {
  auto* movie_clip = dynamic_cast<MovieClipObject*>(&clip);
  if (movie_clip == nullptr) {
    return;
  }
  if (play_after) {
    movie_clip->gotoAndPlay(frame);
  } else {
    movie_clip->gotoAndStop(frame);
  }
}

void Runtime::gotoFrame(DisplayObject& clip, std::int32_t frame_number, bool play_after) {
  auto* movie_clip = dynamic_cast<MovieClipObject*>(&clip);
  if (movie_clip == nullptr) {
    return;
  }
  const auto frame = static_cast<std::uint16_t>(std::max<std::int32_t>(1, frame_number));
  if (play_after) {
    movie_clip->gotoAndPlay(frame);
  } else {
    movie_clip->gotoAndStop(frame);
  }
}

void Runtime::callFrameScript(Atom frame, DisplayObject* target) {
  auto* movie_clip = dynamic_cast<MovieClipObject*>(target != nullptr ? target : currentTarget());
  if (movie_clip == nullptr) {
    return;
  }
  std::uint16_t frame_number = 0;
  if (frame.isNumber()) {
    frame_number = static_cast<std::uint16_t>(std::max<std::int32_t>(1, frame.toInt32()));
  } else {
    const auto resolved = movie_clip->frameForLabel(toString(frame));
    if (!resolved) {
      warn("call(): unknown frame label '" + toString(frame) + "'");
      return;
    }
    frame_number = *resolved;
  }
  if (const auto* timeline = movie_clip->frameAt(frame_number)) {
    runFrameActions(*movie_clip, *timeline);
  }
}

// --- input -----------------------------------------------------------------

namespace {

// BUTTONCONDACTION condition bits.
constexpr std::uint16_t kCondIdleToOverUp = 0x0001;
constexpr std::uint16_t kCondOverUpToIdle = 0x0002;
constexpr std::uint16_t kCondOverUpToOverDown = 0x0004;
constexpr std::uint16_t kCondOverDownToOverUp = 0x0008;
constexpr std::uint16_t kCondOverDownToOutDown = 0x0010;
constexpr std::uint16_t kCondKeyPress = 0x0100;

void collectButtons(DisplayObject& object, std::vector<ButtonObject*>& out) {
  if (object.isButton()) {
    out.push_back(static_cast<ButtonObject*>(&object));
  }
  if (object.isContainer()) {
    for (const auto& child : static_cast<DisplayObjectContainer&>(object).children()) {
      collectButtons(*child, out);
    }
  }
}

/// Finds the topmost button whose hit area contains `point` (stage pixels).
ButtonObject* findButton(const DisplayObject& object, const Mat2D& parent_world, Vec2 point) {
  if (!object.visible()) {
    return nullptr;
  }
  if (object.isButton()) {
    const auto inverse = parent_world.inverse();
    if (inverse && static_cast<const ButtonObject&>(object).hitTest(inverse->apply(point))) {
      return const_cast<ButtonObject*>(static_cast<const ButtonObject*>(&object));
    }
  }
  if (object.isContainer()) {
    const auto& children = static_cast<const DisplayObjectContainer&>(object).children();
    const Mat2D world = parent_world * object.transform();
    for (auto it = children.rbegin(); it != children.rend(); ++it) {
      if (ButtonObject* found = findButton(**it, world, point)) {
        return found;
      }
    }
  }
  return nullptr;
}

void dumpShapeBoxes(const DisplayObject& object, const Mat2D& parent_world, int depth) {
  const Mat2D world = parent_world * object.transform();
  if (object.isShape()) {
    const auto* dictionary = object.dictionary();
    const auto* shape = dictionary != nullptr ? dictionary->findShape(object.characterId()) : nullptr;
    if (shape != nullptr) {
      const auto& b = shape->bounds;
      float xs[4] = {0, 0, 0, 0};
      float ys[4] = {0, 0, 0, 0};
      const float tw[4][2] = {{static_cast<float>(b.xmin), static_cast<float>(b.ymin)},
                              {static_cast<float>(b.xmax), static_cast<float>(b.ymin)},
                              {static_cast<float>(b.xmax), static_cast<float>(b.ymax)},
                              {static_cast<float>(b.xmin), static_cast<float>(b.ymax)}};
      for (int i = 0; i < 4; ++i) {
        const auto p = world.apply(Vec2{tw[i][0] / swf::kTwipsPerPixel, tw[i][1] / swf::kTwipsPerPixel});
        xs[i] = p.x;
        ys[i] = p.y;
      }
      std::fprintf(stderr, "%*sshape id=%u bbox=(%.0f,%.0f)-(%.0f,%.0f)\n", depth * 2, "",
                   static_cast<unsigned>(object.characterId()),
                   static_cast<double>(*std::min_element(xs, xs + 4)),
                   static_cast<double>(*std::min_element(ys, ys + 4)),
                   static_cast<double>(*std::max_element(xs, xs + 4)),
                   static_cast<double>(*std::max_element(ys, ys + 4)));
    }
  }
  if (object.isContainer()) {
    for (const auto& child : static_cast<const DisplayObjectContainer&>(object).children()) {
      if (child != nullptr) {
        dumpShapeBoxes(*child, world, depth + 1);
      }
    }
  }
}
Vec2 pointInObjectSpaceLocal(const DisplayObject& object, const Mat2D& parent_world, Vec2 point) {
  const Mat2D world = parent_world * object.transform();
  const auto inverse = world.inverse();
  return inverse ? inverse->apply(point) : point;
}

/// Topmost clip under `point` for which `wants` is true. Clips that only wrap
/// other interactive clips are skipped so the innermost one wins.
DisplayObject* findClip(const DisplayObject& object, const Mat2D& parent_world, Vec2 point,
                        const std::function<bool(const DisplayObject&)>& wants) {
  if (!object.visible() || !object.isContainer()) {
    return nullptr;
  }
  const Mat2D world = parent_world * object.transform();
  const auto& children = static_cast<const DisplayObjectContainer&>(object).children();
  for (auto it = children.rbegin(); it != children.rend(); ++it) {
    if (DisplayObject* found = findClip(**it, world, point, wants)) {
      return found;
    }
  }
  const bool wants_object = wants(object);
  if (wants_object) {
    const bool hit = hitTestContent(object, parent_world, point);
    if (std::getenv("REFLASH_TRACE_INPUT") != nullptr) {
      const auto local = pointInObjectSpaceLocal(object, parent_world, point);
      std::fprintf(stderr, "[hit] %s id=%u depth=%d wants=1 hit=%d pt=(%.1f,%.1f) local=(%.1f,%.1f)\n",
                   object.name().c_str(), static_cast<unsigned>(object.characterId()),
                   static_cast<int>(object.depth()), hit ? 1 : 0, point.x, point.y, local.x,
                   local.y);
      if (!hit) {
        dumpShapeBoxes(object, parent_world, 1);
      }
    }
    if (hit) {
      return const_cast<DisplayObject*>(&object);
    }
  }
  return nullptr;
}

/// World matrix of `object` (its own transform composed with every ancestor's).
Mat2D worldOf(const DisplayObject& object) {
  Mat2D world;
  for (const DisplayObject* node = &object; node->parent() != nullptr; node = node->parent()) {
    world = node->transform() * world;
  }
  return world;
}

/// Union of the drawn content's bounds in stage pixels; false when the clip
/// draws nothing (an empty clip never hit-tests).
bool contentBounds(const DisplayObject& object, const Mat2D& parent_world, float& x0, float& y0,
                   float& x1, float& y1) {
  if (!object.visible()) {
    return false;
  }
  const Mat2D world = parent_world * object.transform();
  bool any = false;
  const auto add_box = [&](const swf::Rect& box) {
    const float corners[4][2] = {{static_cast<float>(box.xmin), static_cast<float>(box.ymin)},
                                 {static_cast<float>(box.xmax), static_cast<float>(box.ymin)},
                                 {static_cast<float>(box.xmax), static_cast<float>(box.ymax)},
                                 {static_cast<float>(box.xmin), static_cast<float>(box.ymax)}};
    for (const auto& corner : corners) {
      const Vec2 p = world.apply(
          Vec2{corner[0] / swf::kTwipsPerPixel, corner[1] / swf::kTwipsPerPixel});
      if (!any) {
        x0 = x1 = p.x;
        y0 = y1 = p.y;
        any = true;
      } else {
        x0 = std::min(x0, p.x);
        y0 = std::min(y0, p.y);
        x1 = std::max(x1, p.x);
        y1 = std::max(y1, p.y);
      }
    }
  };
  if (object.isShape()) {
    const auto* dictionary = object.dictionary();
    const auto* shape = dictionary != nullptr ? dictionary->findShape(object.characterId()) : nullptr;
    const auto* morph =
        dictionary != nullptr ? dictionary->findMorphShape(object.characterId()) : nullptr;
    if (shape != nullptr) {
      add_box(shape->bounds);
    } else if (morph != nullptr) {
      add_box(morph->bounds);
    }
  }
  if (object.isContainer()) {
    for (const auto& child : static_cast<const DisplayObjectContainer&>(object).children()) {
      if (child != nullptr) {
        float cx0 = 0.0f, cy0 = 0.0f, cx1 = 0.0f, cy1 = 0.0f;
        if (contentBounds(*child, world, cx0, cy0, cx1, cy1)) {
          if (!any) {
            x0 = cx0;
            y0 = cy0;
            x1 = cx1;
            y1 = cy1;
            any = true;
          } else {
            x0 = std::min(x0, cx0);
            y0 = std::min(y0, cy0);
            x1 = std::max(x1, cx1);
            y1 = std::max(y1, cy1);
          }
        }
      }
    }
  }
  return any;
}

}  // namespace

Vec2 Runtime::pointInObjectSpace(const DisplayObject& object, double x, double y) const {
  Mat2D world;
  for (const DisplayObject* node = &object; node->parent() != nullptr; node = node->parent()) {
    world = node->transform() * world;
  }
  const auto inverse = world.inverse();
  return inverse ? inverse->apply(Vec2{static_cast<float>(x), static_cast<float>(y)})
                 : Vec2{static_cast<float>(x), static_cast<float>(y)};
}

namespace {

/// Topmost edit text whose bounds contain `point` (stage pixels).
EditTextObject* findEditText(const DisplayObject& object, const Mat2D& parent_world, Vec2 point) {
  if (!object.visible()) {
    return nullptr;
  }
  if (object.isEditText()) {
    const auto inverse = parent_world.inverse();
    if (inverse) {
      const auto& edit = static_cast<const EditTextObject&>(object);
      const swf::Rect& bounds = edit.definition().bounds;
      const Vec2 local = inverse->apply(point);
      const float x = local.x * swf::kTwipsPerPixel;
      const float y = local.y * swf::kTwipsPerPixel;
      if (x >= static_cast<float>(bounds.xmin) && x <= static_cast<float>(bounds.xmax) &&
          y >= static_cast<float>(bounds.ymin) && y <= static_cast<float>(bounds.ymax)) {
        return const_cast<EditTextObject*>(&edit);
      }
    }
  }
  if (object.isContainer()) {
    const auto& children = static_cast<const DisplayObjectContainer&>(object).children();
    const Mat2D world = parent_world * object.transform();
    for (auto it = children.rbegin(); it != children.rend(); ++it) {
      if (EditTextObject* found = findEditText(**it, world, point)) {
        return found;
      }
    }
  }
  return nullptr;
}

}  // namespace

EditTextObject* Runtime::editTextAt(double x, double y) const {
  const Vec2 point{static_cast<float>(x), static_cast<float>(y)};
  const auto& children = root_->children();
  for (auto it = children.rbegin(); it != children.rend(); ++it) {
    if (EditTextObject* found = findEditText(**it, Mat2D{}, point)) {
      return found;
    }
  }
  return nullptr;
}

void Runtime::focusEditText(double x, double y) {
  focused_edit_ = editTextAt(x, y);
}

void Runtime::insertText(std::string_view text) {
  if (focused_edit_ == nullptr || text.empty()) {
    return;
  }
  std::string updated = focused_edit_->text();
  updated.append(text);
  focused_edit_->setText(std::move(updated));
}

void Runtime::backspaceText() {
  if (focused_edit_ == nullptr) {
    return;
  }
  std::string updated = focused_edit_->text();
  if (updated.empty()) {
    return;
  }
  // UTF-8 aware: drop a whole trailing code point.
  std::size_t cut = updated.size() - 1;
  while (cut > 0 && (static_cast<unsigned char>(updated[cut]) & 0xC0u) == 0x80u) {
    --cut;
  }
  updated.resize(cut);
  focused_edit_->setText(std::move(updated));
}

bool Runtime::clipIsInteractive(const DisplayObject& object) {
  if (clip_actions_.find(&object) != clip_actions_.end()) {
    return true;
  }
  if (!object.isMovieClip()) {
    return false;
  }
  static constexpr std::string_view kHandlers[] = {"onPress", "onRelease", "onReleaseOutside",
                                                   "onRollOver", "onRollOut", "onDragOut",
                                                   "onDragOver"};
  auto* self = const_cast<DisplayObject*>(&object);
  const Atom target = clipValue(*self);
  if (target.isUndefined()) {
    return false;
  }
  for (const auto handler : kHandlers) {
    if (isFunction(getMember(target, handler))) {
      return true;
    }
  }
  return false;
}

DisplayObject* Runtime::interactiveClipAt(double x, double y) {
  const Vec2 point{static_cast<float>(x), static_cast<float>(y)};
  return findClip(*root_, Mat2D{}, point,
                  [this](const DisplayObject& object) { return clipIsInteractive(object); });
}

ButtonObject* Runtime::buttonAt(double x, double y) const {
  const Vec2 point{static_cast<float>(x), static_cast<float>(y)};
  const auto& children = root_->children();
  for (auto it = children.rbegin(); it != children.rend(); ++it) {
    if (ButtonObject* found = findButton(**it, Mat2D{}, point)) {
      return found;
    }
  }
  return nullptr;
}

void Runtime::setMousePosition(double x, double y) {
  mouse_x_ = x;
  mouse_y_ = y;
}

void Runtime::mouseMove(double x, double y) {
  setMousePosition(x, y);
  ButtonObject* hovered = buttonAt(x, y);
  if (hovered != hovered_button_) {
    if (hovered_button_ != nullptr && pressed_button_ == nullptr) {
      hovered_button_->setState(ButtonObject::State::Up);
      playButtonSound(*hovered_button_, swf::ButtonSoundTrigger::OverToUp);
      runButtonConditions(*hovered_button_, kCondOverUpToIdle);
    }
    hovered_button_ = hovered;
    if (hovered_button_ != nullptr) {
      hovered_button_->setState(pressed_button_ == hovered_button_
                                    ? ButtonObject::State::Down
                                    : ButtonObject::State::Over);
      if (pressed_button_ == nullptr) {
        playButtonSound(*hovered_button_, swf::ButtonSoundTrigger::UpToOver);
        runButtonConditions(*hovered_button_, kCondIdleToOverUp);
      }
    }
  }
  // Roll-over/roll-out only reach the clip under the pointer, as in Flash.
  DisplayObject* hovered_clip = interactiveClipAt(x, y);
  if (hovered_clip != hovered_clip_) {
    if (hovered_clip_ != nullptr) {
      fireClipEvent(*hovered_clip_, swf::ClipEventRollOut);
      fireClipHandler(*hovered_clip_, "onRollOut");
    }
    hovered_clip_ = hovered_clip;
    if (hovered_clip_ != nullptr) {
      fireClipEvent(*hovered_clip_, swf::ClipEventRollOver);
      fireClipHandler(*hovered_clip_, "onRollOver");
    }
  }
  if (pressed_clip_ != nullptr && hovered_clip != pressed_clip_) {
    fireClipEvent(*pressed_clip_, swf::ClipEventDragOut);
    fireClipHandler(*pressed_clip_, "onDragOut");
  }
  for (const auto& entry : clip_actions_) {
    fireClipEvent(const_cast<DisplayObject&>(*entry.first), swf::ClipEventMouseMove);
  }
}

void Runtime::mouseDown() {
  ButtonObject* button = buttonAt(mouse_x_, mouse_y_);
  if (button != nullptr) {
    pressed_button_ = button;
    button->setState(ButtonObject::State::Down);
    playButtonSound(*button, swf::ButtonSoundTrigger::OverToDown);
    runButtonConditions(*button, kCondOverUpToOverDown);
  }
  pressed_clip_ = interactiveClipAt(mouse_x_, mouse_y_);
  if (pressed_clip_ != nullptr) {
    fireClipEvent(*pressed_clip_, swf::ClipEventPress);
    fireClipHandler(*pressed_clip_, "onPress");
  }
  for (const auto& entry : clip_actions_) {
    fireClipEvent(const_cast<DisplayObject&>(*entry.first), swf::ClipEventMouseDown);
  }
}

void Runtime::mouseUp() {
  ButtonObject* button = pressed_button_;
  pressed_button_ = nullptr;
  if (button != nullptr) {
    const bool inside = buttonAt(mouse_x_, mouse_y_) == button;
    button->setState(inside ? ButtonObject::State::Over : ButtonObject::State::Up);
    hovered_button_ = inside ? button : nullptr;
    if (inside) {
      playButtonSound(*button, swf::ButtonSoundTrigger::DownToOver);
    }
    runButtonConditions(*button, inside ? kCondOverDownToOverUp : kCondOverDownToOutDown);
  }
  if (DisplayObject* pressed = pressed_clip_) {
    pressed_clip_ = nullptr;
    // Test the pressed clip itself: a frame change between press and release may
    // have replaced its handlers, which would hide it from interactiveClipAt.
    const Vec2 point{static_cast<float>(mouse_x_), static_cast<float>(mouse_y_)};
    const bool inside =
        findClip(*root_, Mat2D{}, point,
                 [pressed](const DisplayObject& object) { return &object == pressed; }) !=
        nullptr;
    fireClipEvent(*pressed, inside ? swf::ClipEventRelease : swf::ClipEventReleaseOutside);
    fireClipHandler(*pressed, inside ? "onRelease" : "onReleaseOutside");
  }
  for (const auto& entry : clip_actions_) {
    fireClipEvent(const_cast<DisplayObject&>(*entry.first), swf::ClipEventMouseUp);
  }
}

void Runtime::mouseWheel(int delta) {
  // AVM1 has no wheel event; report it so hosts can see unsupported input.
  (void)delta;
}

void Runtime::keyDown(int key_code) {
  last_key_code_ = key_code;
  keys_down_.insert(key_code);
  for (const auto& entry : clip_actions_) {
    fireClipEvent(const_cast<DisplayObject&>(*entry.first), swf::ClipEventKeyDown);
  }
  // Key-press button handlers match on the key code.
  std::vector<ButtonObject*> buttons;
  collectButtons(*root_, buttons);
  for (ButtonObject* button : buttons) {
    if (button->definition() == nullptr) {
      continue;
    }
    for (const auto& condition : button->definition()->conditions) {
      if ((condition.conditions & kCondKeyPress) != 0 && condition.key_code == key_code) {
        (void)runScript(*button, condition.actions);
      }
    }
  }
  for (const Atom listener : key_listeners_) {
    const Atom handler = getMember(listener, "onKeyDown");
    if (isFunction(handler)) {
      (void)callFunction(handler, listener, {});
    }
  }
}

void Runtime::keyUp(int key_code) {
  keys_down_.erase(key_code);
  for (const auto& entry : clip_actions_) {
    fireClipEvent(const_cast<DisplayObject&>(*entry.first), swf::ClipEventKeyUp);
  }
  for (const Atom listener : key_listeners_) {
    const Atom handler = getMember(listener, "onKeyUp");
    if (isFunction(handler)) {
      (void)callFunction(handler, listener, {});
    }
  }
}

bool Runtime::isKeyDown(int key_code) const {
  return keys_down_.find(key_code) != keys_down_.end();
}

void Runtime::runButtonConditions(DisplayObject& button, std::uint16_t condition_mask) {
  const auto* definition = dynamic_cast<const ButtonObject*>(&button) != nullptr
                               ? static_cast<const ButtonObject&>(button).definition()
                               : nullptr;
  if (definition == nullptr) {
    return;
  }
  for (const auto& condition : definition->conditions) {
    if ((condition.conditions & condition_mask) != 0) {
      (void)runScript(button, condition.actions);
    }
  }
}

// --- external movies -------------------------------------------------------

void Runtime::setMovieBase(std::filesystem::path base) {
  movie_base_ = std::move(base);
}

void Runtime::setMovieIdentity(std::string identity) {
  movie_identity_ = identity.empty() ? std::string{"anonymous"} : identity;
  shared_object_hash_ = movieIdentityHash(movie_identity_);
  std::error_code error;
  const std::filesystem::path path{movie_identity_};
  const bool looks_like_path = movie_identity_.find("://") == std::string::npos;
  if (looks_like_path) {
    auto parent = path.parent_path();
    movie_base_ = parent.empty() ? std::filesystem::current_path(error) : parent;
  } else {
    // URLs: keep everything up to the last slash as the base.
    const auto slash = movie_identity_.rfind('/');
    movie_base_ = slash == std::string::npos ? std::filesystem::path{} 
                                             : std::filesystem::path{movie_identity_.substr(0, slash)};
  }
}

std::string Runtime::resolveUrl(std::string_view url) const {
  if (url.empty()) {
    return {};
  }
  const std::string text{url};
  if (text.find("://") != std::string::npos || text.rfind("file:", 0) == 0) {
    return text;
  }
  const std::filesystem::path path{text};
  if (path.is_absolute()) {
    return path.lexically_normal().string();
  }
  if (movie_base_.empty()) {
    return path.lexically_normal().string();
  }
  return (movie_base_ / path).lexically_normal().string();
}

DisplayObject* Runtime::rootFor(const DisplayObject* clip) const {
  // Flash keeps `_root` pointing at level 0 even from inside a movie loaded into
  // a clip; only a container with `lockroot` set keeps `_root` inside the movie.
  // hoshi1 relies on this: stg_1.swf's star calls `_root.gotoAndStop("stageclear")`
  // and that label lives on main.swf's timeline, not on the container clip.
  for (const DisplayObject* node = clip; node != nullptr; node = node->parent()) {
    const auto found = movie_roots_.find(node);
    if (found != movie_roots_.end()) {
      return found->second ? const_cast<DisplayObject*>(node) : root_;
    }
  }
  return root_;
}

bool Runtime::loadMovieInto(DisplayObject& clip, std::string_view url, bool new_root) {
  auto* target = dynamic_cast<MovieClipObject*>(&clip);
  if (target == nullptr) {
    warn("loadMovie: target is not a movie clip");
    return false;
  }
  const std::string resolved = resolveUrl(url);
  if (std::getenv("REFLASH_TRACE_PLAY") != nullptr) {
    std::fprintf(stderr, "[load] %s -> %s\n", target->name().c_str(), resolved.c_str());
  }
  std::optional<std::vector<std::uint8_t>> bytes;
  if (loader_) {
    bytes = loader_(resolved);
  } else if (resolved.find("://") != std::string::npos) {
    warn("loadMovie: no network loader configured for '" + resolved + "'");
    return false;
  } else {
    std::ifstream input{resolved, std::ios::binary};
    if (input) {
      bytes = std::vector<std::uint8_t>{std::istreambuf_iterator<char>(input),
                                        std::istreambuf_iterator<char>()};
    }
  }
  if (!bytes.has_value()) {
    warn("loadMovie: cannot read '" + resolved + "'");
    return false;
  }

  swf::Diagnostic diagnostic;
  const auto reader = swf::Reader::open(*bytes, &diagnostic);
  if (!reader) {
    warn("loadMovie: '" + resolved + "': " + diagnostic.message);
    return false;
  }
  auto definition = buildMovieDefinition(*reader, &diagnostic);
  if (!definition) {
    warn("loadMovie: '" + resolved + "': " + diagnostic.message);
    return false;
  }

  auto loaded = std::make_unique<LoadedMovie>();
  loaded->identity = resolved;
  loaded->definition = std::move(*definition);

  // Only a container that asks for it keeps `_root` inside the loaded movie;
  // see rootFor.
  movie_roots_[target] =
      new_root || toBoolean(getMember(clipValue(*target), "lockroot"));

  // Movie-level DoInitAction blocks run once, before frame 1.
  for (const auto& actions : loaded->definition.init_actions) {
    (void)runScript(*target, actions);
  }
  loaded->byte_size = bytes->size();
  // Hooks first: adoptTimeline enters frame 1, which must already dispatch to
  // this movie's place and frame-script sinks.
  installHooksOn(*target);
  target->adoptTimeline(loaded->definition.characters, &loaded->definition.frames,
                        loaded->definition.frame_count, &loaded->definition.frame_labels);
  clip_movies_[target] = &loaded->definition;
  clip_bytes_[target] = loaded->byte_size;
  // DoInitAction blocks of sprites are handled by dispatchPlacement, which uses
  // the clip's own dictionary from here on.
  loaded_movies_.push_back(std::move(loaded));
  return true;
}

bool Runtime::loadMovieIntoLevel(std::string_view url, int level) {
  if (level <= 0) {
    return loadMovieInto(*root_, url);
  }
  const std::string name = "_level" + std::to_string(level);
  DisplayObject* target = childClip(*root_, name);
  if (target == nullptr) {
    auto clip = std::make_unique<MovieClipObject>(movie_->characters, &movie_->frames,
                                                  movie_->frame_count, &movie_->frame_labels, 0);
    clip->setName(name);
    // Levels stack above ordinary depths (Flash reserves 16384 and up).
    clip->setDepth(16384 + std::min(level, 100));
    clip->setPlaceHook(stage_->placeHookRef());
    clip->setFrameScriptHook(this);
    clip->markScriptCreated();
    target = root_->addChild(std::move(clip));
  }
  return loadMovieInto(*target, url, true);
}

void Runtime::unloadMovie(DisplayObject& clip) {
  if (auto* target = dynamic_cast<MovieClipObject*>(&clip)) {
    target->unloadTimeline();
    movie_roots_.erase(target);
    clip_bytes_.erase(target);
    // The container goes back to the movie it was authored in; keeping the
    // unloaded dictionary here would resolve later character ids against it.
    clip_movies_.erase(target);
  }
}

void Runtime::unloadMovieLevel(int level) {
  if (level <= 0) {
    return;
  }
  const std::string name = "_level" + std::to_string(level);
  if (DisplayObject* target = childClip(*root_, name)) {
    unloadMovie(*target);
  }
}

void Runtime::fireLoaderEvent(Atom loader, std::string_view event, DisplayObject* target,
                              double loaded, double total, std::string_view error) {
  auto* loader_object = asScriptObject(loader);
  if (loader_object == nullptr) {
    return;
  }
  const auto found = loader_listeners_.find(loader_object);
  if (found == loader_listeners_.end()) {
    return;
  }
  const Atom target_value = target != nullptr ? clipValue(*target) : Atom::undefined();
  for (const Atom listener : found->second) {
    const Atom handler = getMember(listener, event);
    if (!isFunction(handler)) {
      continue;
    }
    std::vector<Atom> args{target_value};
    if (event == "onLoadError") {
      args.push_back(makeString(error));
    } else if (event != "onLoadInit") {
      args.push_back(Atom::makeDouble(loaded));
      args.push_back(Atom::makeDouble(total));
    }
    (void)callFunction(handler, listener, args);
  }
}

Atom Runtime::makeMovieClipLoader() {
  Atom loader = makeObject();
  auto* object = static_cast<avm2::ScriptObject*>(loader.asObject());
  loader_listeners_[object] = {};

  object->setProperty(
      nullptr, internName("loadClip"),
      FunctionObject::makeNative("loadClip", [](Runtime& runtime, Atom self,
                                                std::span<const Atom> args) -> Atom {
        if (args.size() < 2) {
          return Atom::boolean(false);
        }
        const std::string url = toString(args[0]);
        DisplayObject* target = runtime.resolveClip(args[1]);
        if (target == nullptr) {
          target = runtime.resolveTarget(toString(args[1]), runtime.currentTarget());
        }
        if (target == nullptr) {
          runtime.fireLoaderEvent(self, "onLoadError", nullptr, 0.0, 0.0, "TargetNotFound");
          return Atom::boolean(false);
        }
        // The load is synchronous, so the whole event sequence happens here.
        runtime.fireLoaderEvent(self, "onLoadStart", target, 0.0, 0.0);
        const bool ok = runtime.loadMovieInto(*target, url);
        if (!ok) {
          runtime.fireLoaderEvent(self, "onLoadError", target, 0.0, 0.0, "URLNotFound");
          return Atom::boolean(false);
        }
        const auto total = static_cast<double>(runtime.loadedMovieCount());
        runtime.fireLoaderEvent(self, "onLoadProgress", target, total, total);
        runtime.fireLoaderEvent(self, "onLoadComplete", target, total, total);
        // onLoadInit fires last: the loaded movie's frame 1 has already run.
        runtime.fireLoaderEvent(self, "onLoadInit", target, total, total);
        return Atom::boolean(true);
      }));

  object->setProperty(
      nullptr, internName("addListener"),
      FunctionObject::makeNative("addListener", [](Runtime& runtime, Atom self,
                                                   std::span<const Atom> args) {
        if (args.empty()) {
          return Atom::boolean(false);
        }
        if (auto* loader_object = asScriptObject(self)) {
          auto& listeners = runtime.loader_listeners_[loader_object];
          if (std::find(listeners.begin(), listeners.end(), args[0]) == listeners.end()) {
            listeners.push_back(args[0]);
          }
        }
        return Atom::boolean(true);
      }));
  object->setProperty(
      nullptr, internName("removeListener"),
      FunctionObject::makeNative("removeListener", [](Runtime& runtime, Atom self,
                                                      std::span<const Atom> args) {
        if (args.empty()) {
          return Atom::boolean(false);
        }
        if (auto* loader_object = asScriptObject(self)) {
          auto& listeners = runtime.loader_listeners_[loader_object];
          listeners.erase(std::remove(listeners.begin(), listeners.end(), args[0]),
                          listeners.end());
        }
        return Atom::boolean(true);
      }));
  object->setProperty(
      nullptr, internName("unloadClip"),
      FunctionObject::makeNative("unloadClip", [](Runtime& runtime, Atom,
                                                  std::span<const Atom> args) {
        if (args.empty()) {
          return Atom::undefined();
        }
        if (DisplayObject* target = runtime.resolveClip(args[0])) {
          runtime.unloadMovie(*target);
        }
        return Atom::undefined();
      }));
  object->setProperty(
      nullptr, internName("getProgress"),
      FunctionObject::makeNative("getProgress", [](Runtime& runtime, Atom,
                                                   std::span<const Atom> args) {
        DisplayObject* target = args.empty() ? nullptr : runtime.resolveClip(args[0]);
        Atom progress = makeObject();
        if (auto* object = asScriptObject(progress)) {
          const auto bytes =
              target != nullptr ? static_cast<double>(runtime.clipBytes(*target)) : 0.0;
          object->setProperty(nullptr, internName("bytesLoaded"), Atom::makeDouble(bytes));
          object->setProperty(nullptr, internName("bytesTotal"), Atom::makeDouble(bytes));
        }
        return progress;
      }));
  return loader;
}

// --- shared objects --------------------------------------------------------

Atom Runtime::getLocalSharedObject(std::string_view name, std::string_view local_path) {
  std::string key{name};
  if (!local_path.empty()) {
    // localPath namespaces the same name for different paths of one movie.
    key = std::string{local_path} + "/" + key;
  }
  for (const auto& entry : shared_objects_) {
    if (entry.name == key) {
      return entry.object;
    }
  }

  Atom data = loadSharedObjectFile(sharedObjectHash(), key);
  if (!data.isObject() || !isScriptObjectKind(data.asObject()->kind) ||
      data.asObject()->kind == GcKind::Array) {
    data = makeObject();
  }

  Atom object = makeObject();
  auto* shared_object = static_cast<avm2::ScriptObject*>(object.asObject());
  shared_object->setProperty(nullptr, internName("data"), data);

  shared_object->setProperty(
      nullptr, internName("flush"),
      FunctionObject::makeNative("flush", [this, key](Runtime&, Atom, std::span<const Atom>) {
        return Atom::boolean(flushSharedObject(key));
      }));
  shared_object->setProperty(
      nullptr, internName("clear"),
      FunctionObject::makeNative("clear", [this, key](Runtime& runtime, Atom,
                                                      std::span<const Atom>) {
        for (auto& entry : shared_objects_) {
          if (entry.name != key) {
            continue;
          }
          // Reset `.data` to a fresh object and drop the file.
          Atom fresh = makeObject();
          entry.data = fresh;
          if (auto* so = asScriptObject(entry.object)) {
            so->setProperty(nullptr, internName("data"), fresh);
          }
          removeSharedObjectFile(runtime.sharedObjectHash(), key);
        }
        return Atom::undefined();
      }));
  shared_object->setProperty(
      nullptr, internName("getSize"),
      FunctionObject::makeNative("getSize", [](Runtime&, Atom, std::span<const Atom>) {
        // Persistence is JSON, so the exact byte count is not meaningful.
        return Atom::makeInt(0);
      }));

  shared_objects_.push_back(SharedObjectEntry{key, object, data, {}});
  return object;
}

bool Runtime::flushSharedObject(std::string_view name) {
  for (auto& entry : shared_objects_) {
    if (entry.name != name) {
      continue;
    }
    entry.saved = serializeSharedObject(entry.data);
    return saveSharedObjectFile(sharedObjectHash(), entry.name, entry.data);
  }
  return false;
}

bool Runtime::flushSharedObjects() {
  bool wrote = false;
  for (auto& entry : shared_objects_) {
    // Movies write on their own schedule (a title screen may only flush when a
    // stage is cleared), so the host flushes periodically; skip the write when
    // nothing changed since the last one.
    const std::string text = serializeSharedObject(entry.data);
    if (text == entry.saved) {
      continue;
    }
    if (saveSharedObjectFile(sharedObjectHash(), entry.name, entry.data)) {
      entry.saved = text;
      wrote = true;
    } else {
      warn("cannot write shared object '" + entry.name + "'");
    }
  }
  return wrote;
}

// --- clip methods ----------------------------------------------------------

Atom Runtime::clipMethod(DisplayObject& clip, std::string_view name) {
  DisplayObject* target = &clip;
  const auto bind = [](std::string label, FunctionObject::Native body) -> Atom {
    return FunctionObject::makeNative(std::move(label), std::move(body));
  };

  if (name == "play") {
    return bind("play", [target](Runtime&, Atom, std::span<const Atom>) {
      if (auto* movie_clip = dynamic_cast<MovieClipObject*>(target)) {
        movie_clip->play();
      }
      return Atom::undefined();
    });
  }
  if (name == "stop") {
    return bind("stop", [target](Runtime&, Atom, std::span<const Atom>) {
      if (auto* movie_clip = dynamic_cast<MovieClipObject*>(target)) {
        movie_clip->stop();
      }
      return Atom::undefined();
    });
  }
  if (name == "nextFrame" || name == "prevFrame") {
    const bool forward = name == "nextFrame";
    return bind(std::string{name}, [target, forward](Runtime&, Atom, std::span<const Atom>) {
      if (auto* movie_clip = dynamic_cast<MovieClipObject*>(target)) {
        if (forward) {
          movie_clip->nextFrame();
        } else {
          movie_clip->prevFrame();
        }
      }
      return Atom::undefined();
    });
  }
  if (name == "gotoAndPlay" || name == "gotoAndStop") {
    const bool play_after = name == "gotoAndPlay";
    return bind(std::string{name}, [target, play_after](Runtime& runtime, Atom,
                                                       std::span<const Atom> args) {
      if (args.empty()) {
        return Atom::undefined();
      }
      if (args[0].isNumber()) {
        runtime.gotoFrame(*target, args[0].toInt32(), play_after);
      } else {
        runtime.gotoFrame(*target, toString(args[0]), play_after);
      }
      return Atom::undefined();
    });
  }
  if (name == "getDepth") {
    return bind("getDepth", [target](Runtime&, Atom, std::span<const Atom>) {
      return Atom::makeInt(target->depth());
    });
  }
  if (name == "swapDepths") {
    return bind("swapDepths", [target](Runtime& runtime, Atom, std::span<const Atom> args) {
      if (args.empty()) {
        return Atom::undefined();
      }
      runtime.swapDepths(*target, args[0].toInt32());
      return Atom::undefined();
    });
  }
  if (name == "startDrag") {
    return bind("startDrag", [target](Runtime& runtime, Atom, std::span<const Atom> args) {
      auto* movie_clip = dynamic_cast<MovieClipObject*>(target);
      if (movie_clip == nullptr) {
        return Atom::undefined();
      }
      const bool lock_center = args.empty() || args[0].toBoolean();
      std::optional<swf::Rect> bounds;
      if (args.size() >= 5) {
        // startDrag passes (left, top, right, bottom); swf::Rect stores xmin,
        // xmax, ymin, ymax.
        bounds = swf::Rect{args[1].toInt32(), args[3].toInt32(), args[2].toInt32(),
                           args[4].toInt32()};
      }
      runtime.startDrag(*movie_clip, lock_center, bounds);
      return Atom::undefined();
    });
  }
  if (name == "stopDrag") {
    return bind("stopDrag", [](Runtime& runtime, Atom, std::span<const Atom>) {
      runtime.stopDrag();
      return Atom::undefined();
    });
  }
  if (name == "getNextHighestDepth") {
    return bind("getNextHighestDepth", [this, target](Runtime&, Atom, std::span<const Atom>) {
      return Atom::makeInt(getNextHighestDepth(*target));
    });
  }
  if (name == "duplicateMovieClip") {
    return bind("duplicateMovieClip",
                [target](Runtime& runtime, Atom, std::span<const Atom> args) -> Atom {
                  if (args.size() < 2) {
                    return Atom::undefined();
                  }
                  const Atom copy =
                      runtime.duplicateMovieClip(*target, toString(args[0]), args[1].toInt32());
                  // duplicateMovieClip(name, depth, initObject): the init object
                  // seeds the copy's variables before its frame 1 runs.
                  auto* init = args.size() > 2 && args[2].isObject()
                                  ? dynamic_cast<avm2::ScriptObject*>(args[2].asObject())
                                  : nullptr;
                  if (init != nullptr) {
                    for (const StringId key : init->ownKeys()) {
                      const std::string_view property = globalStrings().view(key);
                      runtime.setMember(copy, property, runtime.getMember(args[2], property));
                    }
                  }
                  return copy;
                });
  }
  if (name == "removeMovieClip") {
    return bind("removeMovieClip", [target](Runtime& runtime, Atom, std::span<const Atom>) {
      runtime.removeMovieClip(*target);
      return Atom::undefined();
    });
  }
  if (name == "attachMovie") {
    return bind("attachMovie",
                [target](Runtime& runtime, Atom, std::span<const Atom> args) -> Atom {
                  if (args.size() < 2) {
                    return Atom::undefined();
                  }
                  const std::string symbol = toString(args[0]);
                  const std::string instance_name = toString(args[1]);
                  const auto depth = args.size() > 2 ? args[2].toInt32() : 1;
                  return runtime.attachMovie(*target, symbol, instance_name, depth);
                });
  }
  if (name == "createEmptyMovieClip") {
    return bind("createEmptyMovieClip",
                [target](Runtime& runtime, Atom, std::span<const Atom> args) -> Atom {
                  if (args.size() < 2) {
                    return Atom::undefined();
                  }
                  return runtime.createEmptyMovieClip(*target, toString(args[0]),
                                                      args[1].toInt32());
                });
  }
  if (name == "loadMovie") {
    return bind("loadMovie", [target](Runtime& runtime, Atom, std::span<const Atom> args) {
      if (!args.empty()) {
        (void)runtime.loadMovieInto(*target, toString(args[0]));
      }
      return Atom::undefined();
    });
  }
  if (name == "unloadMovie") {
    return bind("unloadMovie", [target](Runtime& runtime, Atom, std::span<const Atom>) {
      runtime.unloadMovie(*target);
      return Atom::undefined();
    });
  }
  if (name == "getBytesLoaded" || name == "getBytesTotal") {
    return bind(std::string{name}, [this, target](Runtime&, Atom, std::span<const Atom>) {
      // Bytes, not frames: hoshi1 gates its stage transition on
      // getBytesLoaded() >= getBytesTotal(), so frame counts stall it.
      return Atom::makeInt(static_cast<std::int32_t>(clipBytes(*target)));
    });
  }
  if (name == "hitTest") {
    // hitTest(x, y, [shapeFlag]) tests a stage point against the clip's drawn
    // content; hitTest(target) tests two clips' bounding boxes against each
    // other. Both work at any nesting level, using the clip's world transform.
    return bind("hitTest", [target](Runtime& runtime, Atom,
                                    std::span<const Atom> args) -> Atom {
      if (args.empty()) {
        return Atom::boolean(false);
      }
      if (args[0].isNumber()) {
        if (args.size() < 2) {
          return Atom::boolean(false);
        }
        const Vec2 point{static_cast<float>(toNumber(args[0])),
                         static_cast<float>(toNumber(args[1]))};
        const DisplayObject* parent = target->parent();
        const Mat2D parent_world = parent != nullptr ? worldOf(*parent) : Mat2D{};
        return Atom::boolean(hitTestContent(*target, parent_world, point));
      }
      const DisplayObject* other = runtime.resolveClip(args[0]);
      if (other == nullptr) {
        return Atom::boolean(false);
      }
      float ax0 = 0.0f, ay0 = 0.0f, ax1 = 0.0f, ay1 = 0.0f;
      float bx0 = 0.0f, by0 = 0.0f, bx1 = 0.0f, by1 = 0.0f;
      const DisplayObject* target_parent = target->parent();
      const DisplayObject* other_parent = other->parent();
      const bool target_has_content =
          contentBounds(*target, target_parent != nullptr ? worldOf(*target_parent) : Mat2D{}, ax0,
                        ay0, ax1, ay1);
      const bool other_has_content =
          contentBounds(*other, other_parent != nullptr ? worldOf(*other_parent) : Mat2D{}, bx0, by0,
                        bx1, by1);
      if (!target_has_content || !other_has_content) {
        return Atom::boolean(false);
      }
      return Atom::boolean(!(ax1 < bx0 || bx1 < ax0 || ay1 < by0 || by1 < ay0));
    });
  }
  if (name == "localToGlobal" || name == "globalToLocal") {
    const bool to_global = name == "localToGlobal";
    return bind(std::string{name}, [target, to_global](Runtime& runtime, Atom,
                                                       std::span<const Atom> args) -> Atom {
      if (args.empty() || !args[0].isObject()) {
        return Atom::undefined();
      }
      Vec2 point{static_cast<float>(toNumber(runtime.getMember(args[0], "x"))),
                 static_cast<float>(toNumber(runtime.getMember(args[0], "y")))};
      const Mat2D world = worldOf(*target);
      if (to_global) {
        point = world.apply(point);
      } else {
        const auto inverse = world.inverse();
        if (!inverse) {
          return args[0];
        }
        point = inverse->apply(point);
      }
      runtime.setMember(args[0], "x", Atom::makeDouble(point.x));
      runtime.setMember(args[0], "y", Atom::makeDouble(point.y));
      return args[0];
    });
  }
  if (name == "toString") {
    return bind("toString", [this, target](Runtime&, Atom, std::span<const Atom>) {
      return makeString(targetPath(*target));
    });
  }
  if (name == "setInterval") {
    return bind("setInterval", [](Runtime& runtime, Atom, std::span<const Atom> args) {
      if (args.empty()) {
        return Atom::undefined();
      }
      const double interval = args.size() > 1 ? toNumber(args[1]) : 0.0;
      return Atom::makeInt(static_cast<std::int32_t>(runtime.startInterval(
          args[0], std::string{}, args.size() > 2 ? toString(args[2]) : std::string{}, interval)));
    });
  }
  if (name == "clearInterval") {
    return bind("clearInterval", [](Runtime& runtime, Atom, std::span<const Atom> args) {
      if (!args.empty()) {
        runtime.stopInterval(static_cast<std::uint32_t>(toNumber(args[0])));
      }
      return Atom::undefined();
    });
  }
  return Atom::undefined();
}

void Runtime::onFrameActions(MovieClipObject& clip, const swf::TimelineFrame& frame) {
  playFrameSounds(clip, frame);
  runFrameActions(clip, frame);
}

void Runtime::onEnterFrameTick(MovieClipObject& clip) {
  // A handler may unload clips, so tick a copy rather than the live vector.
  const std::vector<DisplayObject*> listeners = clip.frameListeners();
  for (DisplayObject* listener : listeners) {
    if (!isDisplayObjectAlive(&clip)) {
      return;
    }
    if (isDisplayObjectAlive(listener)) {
      fireClipEvent(*listener, swf::ClipEventEnterFrame);
    }
  }
  // A handler assigned from script (`clip.onEnterFrame = function () {...}`)
  // ticks once per frame, after the timeline's own actions.
  if (!isDisplayObjectAlive(&clip)) {
    return;
  }
  const Atom clip_atom = clipValue(clip);
  const Atom handler = getMember(clip_atom, "onEnterFrame");
  if (isFunction(handler)) {
    (void)callFunction(handler, clip_atom, {});
  }
}

// --- clip properties -------------------------------------------------------

bool Runtime::readClipProperty(const DisplayObject& clip, std::string_view name, Atom& out) {
  const Mat2D& transform = clip.transform();
  const ColorTransform& color = clip.colorTransform();
  if (name == "_x") {
    out = Atom::makeDouble(static_cast<double>(transform.tx));
    return true;
  }
  if (name == "_y") {
    out = Atom::makeDouble(static_cast<double>(transform.ty));
    return true;
  }
  if (name == "_xscale") {
    out = Atom::makeDouble(static_cast<double>(transform.a) * 100.0);
    return true;
  }
  if (name == "_yscale") {
    out = Atom::makeDouble(static_cast<double>(transform.d) * 100.0);
    return true;
  }
  if (name == "_rotation") {
    out = Atom::makeDouble(rotationOf(transform));
    return true;
  }
  if (name == "_alpha") {
    out = Atom::makeDouble(static_cast<double>(color.mul_a) * 100.0);
    return true;
  }
  if (name == "_visible") {
    out = Atom::boolean(clip.visible());
    return true;
  }
  if (name == "_name") {
    out = makeString(clip.name());
    return true;
  }
  if (name == "_target") {
    out = makeString(targetPath(clip));
    return true;
  }
  if (name == "_parent" || name == "_root" || name == "_level0") {
    DisplayObject* target = clip.parent() != nullptr ? clip.parent() : root_;
    out = clipValue(name == "_root" || name == "_level0" ? *rootFor(&clip) : *target);
    return true;
  }
  if (name == "_xmouse" || name == "_ymouse") {
    const Vec2 local = pointInObjectSpace(clip, mouse_x_, mouse_y_);
    out = Atom::makeDouble(name == "_xmouse" ? local.x : local.y);
    return true;
  }
  if (name == "_width" || name == "_height") {
    // Bounds are only tracked for shapes; approximate from the transform.
    out = Atom::makeDouble(0.0);
    return true;
  }
  if (const auto* movie_clip = dynamic_cast<const MovieClipObject*>(&clip)) {
    if (name == "_currentframe") {
      out = Atom::makeInt(movie_clip->currentFrame());
      return true;
    }
    if (name == "_totalframes") {
      out = Atom::makeInt(movie_clip->totalFrames());
      return true;
    }
    if (name == "_framesloaded") {
      out = Atom::makeInt(movie_clip->loadedFrames());
      return true;
    }
  }
  return false;
}

bool Runtime::writeClipProperty(DisplayObject& clip, std::string_view name, Atom value) {
  Mat2D transform = clip.transform();
  ColorTransform color = clip.colorTransform();
  const double numeric = toNumber(value);
  // Flash treats an undefined/NaN numeric assignment to _x/_y as 0: NaN coordinates
  // would otherwise make the clip invisible forever (stg_1's mc_star reads dx/nx
  // that the parent never defines, yielding NaN _x/_y).
  const auto finite_num = std::isnan(numeric) ? 0.0 : numeric;
  if (name == "_x") {
    transform.tx = static_cast<float>(finite_num);
  } else if (name == "_y") {
    transform.ty = static_cast<float>(finite_num);
  } else if (name == "_xscale") {
    transform.a = static_cast<float>(numeric / 100.0);
  } else if (name == "_yscale") {
    transform.d = static_cast<float>(numeric / 100.0);
  } else if (name == "_alpha") {
    color.mul_a = static_cast<float>(std::clamp(numeric / 100.0, 0.0, 1.0));
  } else if (name == "_visible") {
    clip.setVisible(toBoolean(value));
    return true;
  } else if (name == "_name") {
    clip.setName(toString(value));
    return true;
  } else if (name == "_rotation") {
    const double radians = numeric * kRadiansPerDegree;
    const float scale_x = transform.a;
    const float scale_y = transform.d;
    transform.a = static_cast<float>(std::cos(radians)) * scale_x;
    transform.b = static_cast<float>(std::sin(radians)) * scale_x;
    transform.c = static_cast<float>(-std::sin(radians)) * scale_y;
    transform.d = static_cast<float>(std::cos(radians)) * scale_y;
  } else {
    return false;
  }
  clip.setTransform(transform);
  clip.setColorTransform(color);
  return true;
}

// --- diagnostics -----------------------------------------------------------

void Runtime::trace(std::string_view line) {
  trace_log_.emplace_back(line);
  if (trace_sink_) {
    trace_sink_(trace_log_.back());
  }
}

void Runtime::warn(std::string message) {
  warnings_.push_back(std::move(message));
}

// --- timers ----------------------------------------------------------------

std::uint32_t Runtime::startInterval(Atom callback, std::string function_name,
                                     std::string argument, double interval_ms) {
  Interval interval;
  interval.id = next_interval_id_++;
  interval.callback = callback;
  interval.function_name = std::move(function_name);
  interval.argument = std::move(argument);
  interval.interval_ms = std::max(1.0, interval_ms);
  intervals_.push_back(std::move(interval));
  return intervals_.back().id;
}

void Runtime::stopInterval(std::uint32_t id) {
  intervals_.erase(std::remove_if(intervals_.begin(), intervals_.end(),
                                  [id](const Interval& interval) { return interval.id == id; }),
                   intervals_.end());
}

// --- dynamic clips -----------------------------------------------------------

namespace {

/// Script-assigned depths are int32 in Flash; only negatives (timeline-style
/// values) need clamping. hoshi1 orders its stage pieces with `_y * 1000 + _x`
/// and parks attached blocks at 10000000, so a 16-bit or 1048575 cap would
/// collapse distinct clips onto one depth.
std::int32_t scriptDepth(std::int32_t depth) { return std::max<std::int32_t>(0, depth); }

}  // namespace

Atom Runtime::attachMovie(DisplayObject& parent, std::string_view export_name,
                          std::string instance_name, std::int32_t depth) {
  auto* container = dynamic_cast<DisplayObjectContainer*>(&parent);
  if (container == nullptr) {
    return Atom::undefined();
  }
  const MovieDefinition* movie = movieForClip(&parent);
  const CharacterDictionary* dictionary =
      parent.dictionary() != nullptr ? parent.dictionary() : &movie_->characters;

  CharacterId character_id = 0;
  if (movie != nullptr) {
    for (const auto& [id, name] : movie->exports) {
      if (name == export_name) {
        character_id = id;
        break;
      }
    }
  }
  if (character_id == 0) {
    warn("attachMovie: no exported symbol named '" + std::string(export_name) + "'");
    return Atom::undefined();
  }
  const swf::SpriteDefinition* sprite = dictionary->findSprite(character_id);
  if (sprite == nullptr) {
    warn("attachMovie: export '" + std::string(export_name) + "' is not a movie clip");
    return Atom::undefined();
  }

  // A depth holds one clip: attaching over an occupant replaces it, as Flash
  // does, so a re-attached transition sprite cannot linger on top of the new one.
  (void)container->removeChildAtDepth(scriptDepth(depth));
  auto clip = std::make_unique<MovieClipObject>(character_id, *dictionary, *sprite);
  clip->setName(std::string{instance_name});
  clip->setDepth(scriptDepth(depth));
  clip->setPlaceHook(stage_->placeHookRef());
  clip->markScriptCreated();
  clip->deferFirstFrame();
  DisplayObject* raw = container->addChild(std::move(clip));
  // Go through the same placement path as a timeline instance: it installs the
  // frame-script hook, so the attached clip's later frames, DoAction blocks and
  // onEnterFrame handlers tick like any other clip. Frame 1 itself waits for
  // the next tick: Flash runs it after the attaching script returns, and
  // hoshi1's block_piece reads ix/iy that the caller sets once attachMovie
  // has returned.
  swf::PlaceObjectTag place;
  place.depth = static_cast<std::uint16_t>(raw->depth());
  place.character_id = character_id;
  place.has_character = true;
  const PlaceHook* hook = stage_->placeHookRef();
  if (hook != nullptr && *hook) {
    (*hook)(*raw, place);
    if (!isDisplayObjectAlive(raw)) {
      return Atom::undefined();
    }
  }
  return clipValue(*raw);
}

Atom Runtime::duplicateMovieClip(DisplayObject& source, std::string name, std::int32_t depth) {
  DisplayObject* parent = source.parent();
  if (parent == nullptr || !parent->isContainer()) {
    return Atom::undefined();
  }
  const CharacterDictionary& dictionary =
      source.dictionary() != nullptr ? *source.dictionary() : movie_->characters;
  const swf::SpriteDefinition* sprite = dictionary.findSprite(source.characterId());
  if (sprite == nullptr) {
    warn("duplicateMovieClip: '" + source.name() + "' is not a movie clip");
    return Atom::undefined();
  }
  auto& target_parent = *static_cast<DisplayObjectContainer*>(parent);
  (void)target_parent.removeChildAtDepth(scriptDepth(depth));
  auto clip = std::make_unique<MovieClipObject>(source.characterId(), dictionary, *sprite);
  clip->setName(std::move(name));
  clip->setDepth(scriptDepth(depth));
  clip->setTransform(source.transform());
  clip->setColorTransform(source.colorTransform());
  clip->setVisible(source.visible());
  clip->setRatio(source.ratio());
  clip->setPlaceHook(stage_->placeHookRef());
  clip->markScriptCreated();
  clip->deferFirstFrame();
  DisplayObject* raw = target_parent.addChild(std::move(clip));
  swf::PlaceObjectTag place;
  place.depth = static_cast<std::uint16_t>(raw->depth());
  place.character_id = source.characterId();
  place.has_character = true;
  const PlaceHook* hook = stage_->placeHookRef();
  if (hook != nullptr && *hook) {
    (*hook)(*raw, place);
    if (!isDisplayObjectAlive(raw)) {
      return Atom::undefined();
    }
  }
  const Atom copy = clipValue(*raw);
  // Flash seeds the copy with the source's variables (handlers included); its
  // own frame 1 still runs afterwards, because the copy defers that frame.
  const auto source_object = clip_objects_.find(&source);
  if (source_object != clip_objects_.end() && source_object->second != nullptr) {
    for (const StringId key : source_object->second->ownKeys()) {
      const std::string_view property = globalStrings().view(key);
      setMember(copy, property, getMember(clipValue(source), property));
    }
  }
  return copy;
}

std::int32_t Runtime::getNextHighestDepth(const DisplayObject& clip) const {
  const auto* container = dynamic_cast<const DisplayObjectContainer*>(&clip);
  if (container == nullptr) {
    return 0;
  }
  std::int32_t highest = 0;
  for (const auto& child : container->children()) {
    if (child != nullptr) {
      highest = std::max(highest, child->depth());
    }
  }
  return highest + 1;
}

Atom Runtime::createEmptyMovieClip(DisplayObject& parent, std::string name, std::int32_t depth) {
  auto* container = dynamic_cast<DisplayObjectContainer*>(&parent);
  if (container == nullptr) {
    return Atom::undefined();
  }
  const CharacterDictionary* dictionary =
      parent.dictionary() != nullptr ? parent.dictionary() : &movie_->characters;
  (void)container->removeChildAtDepth(scriptDepth(depth));
  auto clip = std::make_unique<MovieClipObject>(*dictionary, &empty_frames_, 1, nullptr);
  clip->setName(std::move(name));
  clip->setDepth(scriptDepth(depth));
  clip->setFrameScriptHook(this);
  clip->setPlaceHook(stage_->placeHookRef());
  clip->markScriptCreated();
  return clipValue(*container->addChild(std::move(clip)));
}

void Runtime::swapDepths(DisplayObject& clip, std::int32_t depth) {
  DisplayObject* parent = clip.parent();
  if (parent == nullptr || !parent->isContainer()) {
    return;
  }
  auto* container = static_cast<DisplayObjectContainer*>(parent);
  const std::int32_t target = scriptDepth(depth);
  if (DisplayObject* occupant = container->childAtDepth(target);
      occupant != nullptr && occupant != &clip) {
    const std::int32_t previous = clip.depth();
    occupant->setDepth(previous);
    clip.setDepth(target);
  } else if (occupant != &clip) {
    clip.setDepth(target);
  }
  container->sortChildren();
}

void Runtime::startDrag(MovieClipObject& clip, bool lock_center,
                        std::optional<swf::Rect> bounds) {
  DragState state;
  state.clip = &clip;
  if (bounds.has_value()) {
    state.has_bounds = true;
    state.bounds = *bounds;
  }
  if (!lock_center) {
    // Keep the grab point under the cursor: the mouse and the clip's position
    // are both resolved into the parent's coordinate space.
    Mat2D parent_world;
    if (DisplayObject* parent = clip.parent()) {
      parent_world = parent->transform();
      for (DisplayObject* up = parent->parent(); up != nullptr; up = up->parent()) {
        parent_world = up->transform() * parent_world;
      }
    }
    if (const auto inverse = parent_world.inverse()) {
      const Vec2 local = inverse->apply(
          Vec2{static_cast<float>(mouse_x_), static_cast<float>(mouse_y_)});
      state.offset_x = clip.transform().tx - local.x;
      state.offset_y = clip.transform().ty - local.y;
    }
  }
  drag_ = state;
}

void Runtime::updateDrag() {
  if (!drag_.has_value() || drag_->clip == nullptr) {
    return;
  }
  DragState& state = *drag_;
  Mat2D parent_world;
  if (DisplayObject* parent = state.clip->parent()) {
    parent_world = parent->transform();
    for (DisplayObject* up = parent->parent(); up != nullptr; up = up->parent()) {
      parent_world = up->transform() * parent_world;
    }
  }
  const auto inverse = parent_world.inverse();
  if (!inverse.has_value()) {
    return;
  }
  const Vec2 local =
      inverse->apply(Vec2{static_cast<float>(mouse_x_), static_cast<float>(mouse_y_)});
  float x = local.x + state.offset_x;
  float y = local.y + state.offset_y;
  if (state.has_bounds) {
    x = std::clamp(x, static_cast<float>(state.bounds.xmin), static_cast<float>(state.bounds.xmax));
    y = std::clamp(y, static_cast<float>(state.bounds.ymin), static_cast<float>(state.bounds.ymax));
  }
  Mat2D transform = state.clip->transform();
  transform.tx = x;
  transform.ty = y;
  state.clip->setTransform(transform);
}

void Runtime::removeMovieClip(DisplayObject& clip) {
  DisplayObject* parent = clip.parent();
  if (parent == nullptr || !parent->isContainer()) {
    return;
  }
  // Flash protects timeline depths (negative); our timeline placements use
  // positive 1-based depths, so the script-created flag is what tells a
  // removable instance from a timeline one. That holds at any level, not just
  // for the root timeline.
  if (!clip.isScriptCreated()) {
    warn("removeMovieClip: cannot remove a timeline-placed clip");
    return;
  }
  auto* container = static_cast<DisplayObjectContainer*>(parent);
  if (auto removed = container->removeChild(&clip)) {
    clip_objects_.erase(removed.get());
    clip_actions_.erase(removed.get());
  }
}

void Runtime::forgetObject(DisplayObject& object) {
  // The display list destroys a subtree with its root, so walk it all.
  if (object.isContainer()) {
    for (const auto& child : static_cast<DisplayObjectContainer&>(object).children()) {
      forgetObject(*child);
    }
  }
  clip_bytes_.erase(&object);
  const auto found = clip_objects_.find(&object);
  if (found != clip_objects_.end()) {
    if (found->second != nullptr) {
      found->second->setTarget(nullptr);
    }
    clip_objects_.erase(found);
  }
  clip_actions_.erase(&object);
  clip_movies_.erase(&object);
  init_ran_.erase(&object);
  if (auto* owner = dynamic_cast<MovieClipObject*>(object.parent())) {
    owner->removeFrameListener(&object);
  }
  if (pressed_clip_ == &object) {
    pressed_clip_ = nullptr;
  }
  if (hovered_clip_ == &object) {
    hovered_clip_ = nullptr;
  }
  if (pressed_button_ == &object) {
    pressed_button_ = nullptr;
  }
  if (hovered_button_ == &object) {
    hovered_button_ = nullptr;
  }
  if (focused_edit_ == &object) {
    focused_edit_ = nullptr;
  }
  std::erase(target_stack_, &object);
}

// --- audio ------------------------------------------------------------------

const MovieDefinition* Runtime::movieForClip(const DisplayObject* clip) const {
  const DisplayObject* node = clip;
  while (node != nullptr) {
    const auto found = clip_movies_.find(node);
    if (found != clip_movies_.end()) {
      return found->second;
    }
    node = node->parent();
  }
  return movie_;
}

const swf::DefineSound* Runtime::resolveSound(DisplayObject* clip, Atom id) const {
  const CharacterDictionary* dictionary = clip != nullptr ? clip->dictionary() : nullptr;
  if (dictionary == nullptr) {
    dictionary = &movie_->characters;
  }
  if (!id.isNumber()) {
    const std::string name = toString(id);
    const MovieDefinition* movie = movieForClip(clip);
    if (movie != nullptr) {
      for (const auto& [character_id, export_name] : movie->exports) {
        if (export_name == name) {
          return dictionary->findSound(character_id);
        }
      }
    }
    return nullptr;
  }
  const auto character_id = static_cast<CharacterId>(id.toInt32());
  const auto* sound = dictionary->findSound(character_id);
  if (sound != nullptr) {
    return sound;
  }
  return movie_ != nullptr ? movie_->characters.findSound(character_id) : nullptr;
}

std::uint64_t Runtime::playSoundCharacter(CharacterId id, DisplayObject* clip,
                                          const swf::SoundInfo& info, float volume, float pan) {
  if (mixer_ == nullptr) {
    return 0;
  }
  const swf::DefineSound* definition = resolveSound(clip, Atom::makeInt(static_cast<int>(id)));
  if (definition == nullptr) {
    return 0;
  }
  auto decoded = mixer_->soundFor(*definition);
  if (decoded == nullptr || decoded->empty()) {
    return 0;
  }
  audio::ChannelOptions options;
  options.begin_frame = info.has_in_point ? info.in_point : 0;
  options.end_frame = info.has_out_point ? info.out_point : 0;
  options.loops = info.loop_count <= 1 ? 0 : info.loop_count;
  options.volume = volume;
  options.pan = pan;
  return mixer_->start(std::move(decoded), options);
}

void Runtime::playFrameSounds(MovieClipObject& clip, const swf::TimelineFrame& frame) {
  if (mixer_ == nullptr) {
    return;
  }
  for (const auto& op : frame.ops) {
    if (op.kind != swf::ControlOpKind::StartSound) {
      continue;
    }
    const auto channel = playSoundCharacter(op.start_sound.sound_id, &clip, op.start_sound.info);
    if (channel == 0) {
      warn("StartSound: sound " + std::to_string(op.start_sound.sound_id) + " is unavailable");
    }
  }

  if (!frame.stream_block.has_value()) {
    return;
  }
  pumpStreamAudio(clip, clip.currentFrame());
}

void Runtime::pumpStreamAudio(MovieClipObject& clip, std::uint16_t frame_number) {
  if (mixer_ == nullptr) {
    return;
  }
  const MovieDefinition* movie = movieForClip(&clip);
  if (movie == nullptr || !movie->stream_head.has_value()) {
    return;
  }
  const auto current = static_cast<int>(frame_number);
  // A jump or loop leaves the decoder's reservoir pointing at audio that will
  // not be played, so it restarts from the playhead.
  if (stream_decoder_ == nullptr || stream_decoder_head_ != &*movie->stream_head ||
      current < next_stream_frame_ - 1 || current > next_stream_frame_ + 1) {
    stream_decoder_ = std::make_unique<audio::StreamDecoder>(*movie->stream_head);
    stream_decoder_head_ = &*movie->stream_head;
    next_stream_frame_ = current;
  }
  // Feed until the mixer holds its pre-roll cushion. An encoder's blocks swing
  // around the frame duration (3456 or 4608 samples where 3675 play), and the
  // browser's audio callback only holds one 1024-frame buffer, so decoding a
  // single frame ahead starves the stream whenever a movie frame runs long.
  constexpr int kMaxLookaheadFrames = 8;
  while (next_stream_frame_ <= current + kMaxLookaheadFrames &&
         (next_stream_frame_ <= current + 1 ||
          mixer_->streamFramesQueued() < audio::AudioMixer::kStreamPreRollFrames)) {
    const auto ahead = static_cast<std::uint16_t>(next_stream_frame_);
    ++next_stream_frame_;
    const swf::TimelineFrame* frame = clip.frameAt(ahead);
    if (frame == nullptr || !frame->stream_block.has_value()) {
      continue;
    }
    audio::Sound sound;
    if (!stream_decoder_->decode(frame->stream_block->data, sound)) {
      warn("SoundStreamBlock: undecodable block");
      continue;
    }
    if (!sound.empty()) {
      mixer_->queueStream(std::make_shared<audio::Sound>(std::move(sound)));
    }
  }
}

void Runtime::playButtonSound(ButtonObject& button, swf::ButtonSoundTrigger trigger) {
  if (mixer_ == nullptr) {
    return;
  }
  const CharacterDictionary* dictionary = button.dictionary();
  if (dictionary == nullptr) {
    return;
  }
  const swf::ButtonSoundTag* sounds = dictionary->findButtonSound(button.characterId());
  if (sounds == nullptr) {
    return;
  }
  const auto& entry = sounds->trigger(trigger);
  if (!entry.has_value()) {
    return;
  }
  (void)playSoundCharacter(entry->sound_id, &button, entry->info);
}

void Runtime::stopAllSounds() {
  if (mixer_ != nullptr) {
    mixer_->stopAll();
  }
  for (const auto& handle : sound_handles_) {
    handle->channel = 0;
  }
}

void Runtime::processAudio() {
  if (mixer_ == nullptr) {
    return;
  }
  (void)mixer_->takeStopped();
  for (const auto channel : mixer_->takeFinished()) {
    for (const auto& handle : sound_handles_) {
      if (handle->channel != channel) {
        continue;
      }
      handle->channel = 0;
      const Atom handler = getMember(handle->object, "onSoundComplete");
      if (isFunction(handler)) {
        (void)callFunction(handler, handle->object, {});
      }
    }
  }
}

Atom Runtime::makeSoundObject(Atom target) {
  Atom object = makeObject();
  auto* script = static_cast<avm2::ScriptObject*>(object.asObject());

  auto handle = std::make_shared<SoundHandle>();
  handle->object = object;
  handle->target = resolveClip(target);
  if (handle->target == nullptr) {
    handle->target = root_;
  }
  sound_handles_.push_back(handle);
  SoundHandle* state = handle.get();

  script->setProperty(nullptr, internName("attachSound"),
                      FunctionObject::makeNative(
                          "attachSound",
                          [state](Runtime& runtime, Atom, std::span<const Atom> args) -> Atom {
                            if (args.empty()) {
                              return Atom::undefined();
                            }
                            const auto* sound = runtime.resolveSound(state->target, args[0]);
                            if (sound == nullptr) {
                              runtime.warn("Sound.attachSound: no sound named '" +
                                           toString(args[0]) + "'");
                              return Atom::undefined();
                            }
                            state->attached = sound;
                            state->decoded =
                                runtime.mixer_ != nullptr ? runtime.mixer_->soundFor(*sound)
                                                          : nullptr;
                            return Atom::undefined();
                          }));

  script->setProperty(
      nullptr, internName("start"),
      FunctionObject::makeNative("start", [state](Runtime& runtime, Atom,
                                                  std::span<const Atom> args) -> Atom {
        if (state->attached == nullptr) {
          runtime.warn("Sound.start: attachSound() was not called");
          return Atom::undefined();
        }
        if (runtime.mixer_ == nullptr) {
          return Atom::undefined();
        }
        audio::ChannelOptions options;
        if (!args.empty()) {
          const double offset_seconds = std::max(0.0, toNumber(args[0]));
          options.begin_frame = static_cast<std::size_t>(offset_seconds * audio::kSampleRate);
        }
        const int loops = args.size() > 1 ? args[1].toInt32() : 0;
        options.loops = loops > 1 ? loops : 0;
        options.volume = state->volume;
        options.pan = state->pan;
        auto decoded = state->decoded;
        if (decoded == nullptr) {
          decoded = runtime.mixer_->soundFor(*state->attached);
          state->decoded = decoded;
        }
        state->channel = runtime.mixer_->start(std::move(decoded), options);
        return Atom::undefined();
      }));

  script->setProperty(
      nullptr, internName("stop"),
      FunctionObject::makeNative("stop", [state](Runtime& runtime, Atom,
                                                 std::span<const Atom>) -> Atom {
        if (runtime.mixer_ != nullptr && state->channel != 0) {
          runtime.mixer_->stop(state->channel);
        }
        state->channel = 0;
        return Atom::undefined();
      }));

  script->setProperty(
      nullptr, internName("setVolume"),
      FunctionObject::makeNative("setVolume", [state](Runtime& runtime, Atom,
                                                      std::span<const Atom> args) -> Atom {
        if (args.empty()) {
          return Atom::undefined();
        }
        const double volume = std::clamp(toNumber(args[0]), 0.0, 100.0);
        state->volume = static_cast<float>(volume / 100.0);
        if (runtime.mixer_ != nullptr && state->channel != 0) {
          runtime.mixer_->setVolume(state->channel, state->volume);
        }
        return Atom::undefined();
      }));

  script->setProperty(
      nullptr, internName("getVolume"),
      FunctionObject::makeNative("getVolume", [state](Runtime&, Atom,
                                                      std::span<const Atom>) -> Atom {
        return Atom::makeDouble(static_cast<double>(state->volume) * 100.0);
      }));

  script->setProperty(
      nullptr, internName("setPan"),
      FunctionObject::makeNative("setPan", [state](Runtime& runtime, Atom,
                                                   std::span<const Atom> args) -> Atom {
        if (args.empty()) {
          return Atom::undefined();
        }
        const double pan = std::clamp(toNumber(args[0]), -100.0, 100.0);
        state->pan = static_cast<float>(pan / 100.0);
        if (runtime.mixer_ != nullptr && state->channel != 0) {
          runtime.mixer_->setPan(state->channel, state->pan);
        }
        return Atom::undefined();
      }));

  script->setProperty(
      nullptr, internName("getPan"),
      FunctionObject::makeNative("getPan", [state](Runtime&, Atom,
                                                   std::span<const Atom>) -> Atom {
        return Atom::makeDouble(static_cast<double>(state->pan) * 100.0);
      }));

  script->setProperty(
      nullptr, internName("getDuration"),
      FunctionObject::makeNative("getDuration", [state](Runtime&, Atom,
                                                        std::span<const Atom>) -> Atom {
        if (state->decoded == nullptr) {
          return Atom::makeInt(0);
        }
        return Atom::makeDouble(static_cast<double>(state->decoded->durationSeconds()) * 1000.0);
      }));

  return object;
}

}  // namespace reflash::avm1
