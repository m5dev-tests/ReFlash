#include "avm/avm1/clip.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <utility>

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
                            "getTimer", [](Runtime&, Atom, std::span<const Atom>) {
                              return Atom::makeDouble(static_cast<double>(std::clock()) * 1000.0 /
                                                      static_cast<double>(CLOCKS_PER_SEC));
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
  // Frame scripts run whenever the playhead enters a frame, including sprite
  // timelines (child clips inherit the sink through dispatchPlacement).
  root_->setFrameScriptHook(this);
  // Movie-level DoInitAction blocks run once, before the first frame.
  for (const auto& actions : movie_->init_actions) {
    (void)runScript(*root_, actions);
  }
  seedTextFields();
}

void Runtime::advance(double delta_ms) {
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
    if (const auto* sprite = movie_->characters.findSprite(clip->characterId())) {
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
  fireClipEvent(object, swf::ClipEventLoad);
  fireClipEvent(object, swf::ClipEventInitialize);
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

void Runtime::fireClipEvent(DisplayObject& object, std::uint16_t event) {
  const auto found = clip_actions_.find(&object);
  if (found == clip_actions_.end()) {
    return;
  }
  for (const auto& record : found->second) {
    if ((record.events & event) == 0) {
      continue;
    }
    runScript(object, record.actions);
  }
}

void Runtime::onClipEvent(DisplayObject& object, std::uint16_t event) {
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

DisplayObject* Runtime::resolveClip(Atom value) {
  if (!value.isObject()) {
    return nullptr;
  }
  auto* clip = dynamic_cast<ClipObject*>(value.asObject());
  return clip != nullptr ? clip->target() : nullptr;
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
    current = root_;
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
    return bind("swapDepths", [target](Runtime&, Atom, std::span<const Atom> args) {
      if (args.empty()) {
        return Atom::undefined();
      }
      const auto depth = static_cast<std::uint16_t>(std::max<std::int32_t>(1, args[0].toInt32()));
      target->setDepth(depth);
      return Atom::undefined();
    });
  }
  if (name == "duplicateMovieClip" || name == "removeMovieClip") {
    // Dynamic instance creation is not modelled yet.
    return bind(std::string{name}, [](Runtime& runtime, Atom, std::span<const Atom>) {
      runtime.warn("duplicateMovieClip/removeMovieClip is not supported yet");
      return Atom::undefined();
    });
  }
  if (name == "attachMovie") {
    return bind("attachMovie", [](Runtime& runtime, Atom, std::span<const Atom>) {
      runtime.warn("attachMovie is not supported yet");
      return Atom::undefined();
    });
  }
  if (name == "hitTest") {
    return bind("hitTest", [target](Runtime&, Atom, std::span<const Atom> args) {
      if (args.size() < 2) {
        return Atom::boolean(false);
      }
      const Vec2 point{static_cast<float>(toNumber(args[0])),
                       static_cast<float>(toNumber(args[1]))};
      if (const auto* button = dynamic_cast<const ButtonObject*>(target)) {
        return Atom::boolean(button->hitTest(point));
      }
      if (const auto* shape = dynamic_cast<const ShapeObject*>(target)) {
        const swf::Rect& bounds = shape->shape()->bounds;
        return Atom::boolean(point.x >= static_cast<float>(bounds.xmin) / swf::kTwipsPerPixel &&
                             point.x <= static_cast<float>(bounds.xmax) / swf::kTwipsPerPixel &&
                             point.y >= static_cast<float>(bounds.ymin) / swf::kTwipsPerPixel &&
                             point.y <= static_cast<float>(bounds.ymax) / swf::kTwipsPerPixel);
      }
      return Atom::boolean(false);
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
  runFrameActions(clip, frame);
  for (DisplayObject* listener : clip.frameListeners()) {
    if (listener != nullptr) {
      fireClipEvent(*listener, swf::ClipEventEnterFrame);
    }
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
    out = clipValue(name == "_root" || name == "_level0" ? *root_ : *target);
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
  if (name == "_x") {
    transform.tx = static_cast<float>(numeric);
  } else if (name == "_y") {
    transform.ty = static_cast<float>(numeric);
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

}  // namespace reflash::avm1
