#include "avm/native/display_natives.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>

namespace reflash::avm2 {
namespace {

/// Active bridge. Natives are plain function pointers, so one at a time.
DisplayBridge* g_bridge = nullptr;

constexpr float kDegreesPerRadian = 57.29577951308232f;
constexpr float kRadiansPerDegree = 0.017453292519943295f;

DisplayObject* thisObject(MethodEnv* env) {
  return DisplayBridge::unwrap(env->this_value);
}

MovieClipObject* thisClip(MethodEnv* env) {
  return DisplayBridge::unwrapClip(env->this_value);
}

/// Parent containers are typed as DisplayObject; recover the container view.
DisplayObjectContainer* thisContainerOf(DisplayObject* object) {
  return object != nullptr && object->isContainer()
             ? static_cast<DisplayObjectContainer*>(object)
             : nullptr;
}

DisplayObjectContainer* thisContainer(MethodEnv* env) {
  return DisplayBridge::unwrapContainer(env->this_value);
}

float argFloat(int argc, Atom* argv, int index, float fallback) {
  return index < argc && !argv[index].isUndefined() ? static_cast<float>(argv[index].toNumber())
                                                    : fallback;
}

// --- DisplayObject ---------------------------------------------------------

Atom displayobject_get_x(MethodEnv* env, int, Atom*) {
  DisplayObject* object = thisObject(env);
  return object == nullptr ? Atom::undefined() : env->vm->makeNumber(object->transform().tx);
}

Atom displayobject_set_x(MethodEnv* env, int argc, Atom* argv) {
  if (DisplayObject* object = thisObject(env)) {
    Mat2D transform = object->transform();
    transform.tx = argFloat(argc, argv, 0, transform.tx);
    object->setTransform(transform);
  }
  return Atom::undefined();
}

Atom displayobject_get_y(MethodEnv* env, int, Atom*) {
  DisplayObject* object = thisObject(env);
  return object == nullptr ? Atom::undefined() : env->vm->makeNumber(object->transform().ty);
}

Atom displayobject_set_y(MethodEnv* env, int argc, Atom* argv) {
  if (DisplayObject* object = thisObject(env)) {
    Mat2D transform = object->transform();
    transform.ty = argFloat(argc, argv, 0, transform.ty);
    object->setTransform(transform);
  }
  return Atom::undefined();
}

Atom displayobject_get_scale_x(MethodEnv* env, int, Atom*) {
  DisplayObject* object = thisObject(env);
  if (object == nullptr) {
    return Atom::undefined();
  }
  const Mat2D& transform = object->transform();
  return env->vm->makeNumber(std::hypot(transform.a, transform.b));
}

Atom displayobject_set_scale_x(MethodEnv* env, int argc, Atom* argv) {
  if (DisplayObject* object = thisObject(env)) {
    Mat2D transform = object->transform();
    const float scale = argFloat(argc, argv, 0, 1.0f);
    const float radians = std::atan2(transform.b, transform.a);
    transform.a = std::cos(radians) * scale;
    transform.b = std::sin(radians) * scale;
    object->setTransform(transform);
  }
  return Atom::undefined();
}

Atom displayobject_get_scale_y(MethodEnv* env, int, Atom*) {
  DisplayObject* object = thisObject(env);
  if (object == nullptr) {
    return Atom::undefined();
  }
  const Mat2D& transform = object->transform();
  return env->vm->makeNumber(std::hypot(transform.c, transform.d));
}

Atom displayobject_set_scale_y(MethodEnv* env, int argc, Atom* argv) {
  if (DisplayObject* object = thisObject(env)) {
    Mat2D transform = object->transform();
    const float scale = argFloat(argc, argv, 0, 1.0f);
    const float radians = std::atan2(-transform.c, transform.d);
    transform.c = -std::sin(radians) * scale;
    transform.d = std::cos(radians) * scale;
    object->setTransform(transform);
  }
  return Atom::undefined();
}

Atom displayobject_get_rotation(MethodEnv* env, int, Atom*) {
  DisplayObject* object = thisObject(env);
  if (object == nullptr) {
    return Atom::undefined();
  }
  const Mat2D& transform = object->transform();
  return env->vm->makeNumber(std::atan2(transform.b, transform.a) * kDegreesPerRadian);
}

Atom displayobject_set_rotation(MethodEnv* env, int argc, Atom* argv) {
  if (DisplayObject* object = thisObject(env)) {
    Mat2D transform = object->transform();
    const float degrees = argFloat(argc, argv, 0, 0.0f);
    const float scale_x = std::hypot(transform.a, transform.b);
    const float scale_y = std::hypot(transform.c, transform.d);
    const float radians = degrees * kRadiansPerDegree;
    transform.a = std::cos(radians) * scale_x;
    transform.b = std::sin(radians) * scale_x;
    transform.c = -std::sin(radians) * scale_y;
    transform.d = std::cos(radians) * scale_y;
    object->setTransform(transform);
  }
  return Atom::undefined();
}

Atom displayobject_get_alpha(MethodEnv* env, int, Atom*) {
  DisplayObject* object = thisObject(env);
  return object == nullptr ? Atom::undefined()
                           : env->vm->makeNumber(object->colorTransform().mul_a);
}

Atom displayobject_set_alpha(MethodEnv* env, int argc, Atom* argv) {
  if (DisplayObject* object = thisObject(env)) {
    ColorTransform color = object->colorTransform();
    color.mul_a = std::clamp(argFloat(argc, argv, 0, 1.0f), 0.0f, 1.0f);
    object->setColorTransform(color);
  }
  return Atom::undefined();
}

Atom displayobject_get_visible(MethodEnv* env, int, Atom*) {
  DisplayObject* object = thisObject(env);
  return object == nullptr ? Atom::undefined() : Atom::boolean(object->visible());
}

Atom displayobject_set_visible(MethodEnv* env, int argc, Atom* argv) {
  if (DisplayObject* object = thisObject(env)) {
    object->setVisible(argc > 0 && argv[0].toBoolean());
  }
  return Atom::undefined();
}

Atom displayobject_get_name(MethodEnv* env, int, Atom*) {
  DisplayObject* object = thisObject(env);
  return object == nullptr ? Atom::undefined() : env->vm->makeString(object->name());
}

Atom displayobject_set_name(MethodEnv* env, int argc, Atom* argv) {
  if (DisplayObject* object = thisObject(env); object != nullptr && argc > 0) {
    object->setName(atomToString(argv[0]));
  }
  return Atom::undefined();
}

Atom displayobject_get_width(MethodEnv* env, int, Atom*) {
  DisplayObject* object = thisObject(env);
  if (object == nullptr || !object->isShape()) {
    return env->vm->makeNumber(0.0);
  }
  const auto* shape = static_cast<const ShapeObject*>(object)->shape();
  if (shape == nullptr) {
    return env->vm->makeNumber(0.0);
  }
  const Mat2D& transform = object->transform();
  return env->vm->makeNumber(shape->bounds.widthPx() * std::hypot(transform.a, transform.b));
}

// --- DisplayObjectContainer ------------------------------------------------

Atom container_add_child(MethodEnv* env, int argc, Atom* argv) {
  DisplayObjectContainer* container = thisContainer(env);
  if (container == nullptr || argc == 0) {
    return Atom::undefined();
  }
  DisplayObject* child = DisplayBridge::unwrap(argv[0]);
  if (child == nullptr || child == container) {
    return Atom::undefined();
  }
  if (DisplayObjectContainer* old_parent = thisContainerOf(child->parent());
      old_parent != nullptr && old_parent != container) {
    // Reparenting: the old container hands ownership over.
    if (auto owned = old_parent->removeChild(child)) {
      container->addChild(std::move(owned));
    }
  }
  return argv[0];
}

Atom container_remove_child(MethodEnv* env, int argc, Atom* argv) {
  DisplayObjectContainer* container = thisContainer(env);
  if (container == nullptr || argc == 0) {
    return Atom::undefined();
  }
  DisplayObject* child = DisplayBridge::unwrap(argv[0]);
  return container->removeChild(child) != nullptr ? argv[0] : Atom::undefined();
}

Atom container_get_num_children(MethodEnv* env, int, Atom*) {
  DisplayObjectContainer* container = thisContainer(env);
  return container == nullptr
             ? Atom::makeInt(0)
             : Atom::makeInt(static_cast<std::int32_t>(container->childCount()));
}

Atom container_get_child_at(MethodEnv* env, int argc, Atom* argv) {
  DisplayObjectContainer* container = thisContainer(env);
  if (container == nullptr || argc == 0) {
    return Atom::null();
  }
  DisplayObject* child = container->childAt(static_cast<std::size_t>(argv[0].toInt32()));
  return child != nullptr ? g_bridge->wrap(child) : Atom::null();
}

Atom container_get_child_by_name(MethodEnv* env, int argc, Atom* argv) {
  DisplayObjectContainer* container = thisContainer(env);
  if (container == nullptr || argc == 0) {
    return Atom::null();
  }
  DisplayObject* child = container->childByName(atomToString(argv[0]));
  return child != nullptr ? g_bridge->wrap(child) : Atom::null();
}

// --- MovieClip -------------------------------------------------------------

Atom movieclip_get_current_frame(MethodEnv* env, int, Atom*) {
  MovieClipObject* clip = thisClip(env);
  return clip == nullptr ? Atom::makeInt(0)
                         : Atom::makeInt(static_cast<std::int32_t>(clip->currentFrame()));
}

Atom movieclip_get_total_frames(MethodEnv* env, int, Atom*) {
  MovieClipObject* clip = thisClip(env);
  return clip == nullptr ? Atom::makeInt(0)
                         : Atom::makeInt(static_cast<std::int32_t>(clip->totalFrames()));
}

Atom movieclip_get_frames_loaded(MethodEnv* env, int argc, Atom* argv) {
  return movieclip_get_total_frames(env, argc, argv);
}

Atom movieclip_play(MethodEnv* env, int, Atom*) {
  if (MovieClipObject* clip = thisClip(env)) {
    clip->play();
  }
  return Atom::undefined();
}

Atom movieclip_stop(MethodEnv* env, int, Atom*) {
  if (MovieClipObject* clip = thisClip(env)) {
    clip->stop();
  }
  return Atom::undefined();
}

Atom movieclip_next_frame(MethodEnv* env, int, Atom*) {
  if (MovieClipObject* clip = thisClip(env)) {
    clip->nextFrame();
  }
  return Atom::undefined();
}

Atom movieclip_prev_frame(MethodEnv* env, int, Atom*) {
  if (MovieClipObject* clip = thisClip(env)) {
    clip->prevFrame();
  }
  return Atom::undefined();
}

Atom gotoFrame(MethodEnv* env, int argc, Atom* argv, bool play) {
  MovieClipObject* clip = thisClip(env);
  if (clip == nullptr || argc == 0) {
    return Atom::undefined();
  }
  bool ok = false;
  if (argv[0].isNumber()) {
    const auto frame = static_cast<std::uint16_t>(std::max<std::int32_t>(0, argv[0].toInt32()));
    ok = play ? clip->gotoAndPlay(frame) : clip->gotoAndStop(frame);
  } else {
    const std::string label = atomToString(argv[0]);
    ok = play ? clip->gotoAndPlay(label) : clip->gotoAndStop(label);
  }
  return Atom::boolean(ok);
}

Atom movieclip_goto_and_play(MethodEnv* env, int argc, Atom* argv) {
  return gotoFrame(env, argc, argv, true);
}

Atom movieclip_goto_and_stop(MethodEnv* env, int argc, Atom* argv) {
  return gotoFrame(env, argc, argv, false);
}

}  // namespace

DisplayBridge::DisplayBridge(Vm& vm, Stage& stage) : vm_(vm), stage_(stage) {}

DisplayBridge::~DisplayBridge() {
  if (g_bridge == this) {
    g_bridge = nullptr;
  }
  stage_.setPlaceHook(PlaceHook{});
}

DisplayObject* DisplayBridge::unwrap(Atom value) {
  if (g_bridge == nullptr || !value.isObject() ||
      !isScriptObjectKind(value.asObject()->kind)) {
    return nullptr;
  }
  const auto* object = static_cast<const ScriptObject*>(value.asObject());
  const auto found = g_bridge->by_instance_.find(object);
  return found != g_bridge->by_instance_.end() ? found->second : nullptr;
}

MovieClipObject* DisplayBridge::unwrapClip(Atom value) {
  DisplayObject* object = unwrap(value);
  if (object == nullptr) {
    return nullptr;
  }
  // A symbol class instance is not itself a display node; its target is.
  return object->isMovieClip() ? static_cast<MovieClipObject*>(object) : nullptr;
}

DisplayObjectContainer* DisplayBridge::unwrapContainer(Atom value) {
  DisplayObject* object = unwrap(value);
  if (object == nullptr) {
    return nullptr;
  }
  return object->isContainer() ? static_cast<DisplayObjectContainer*>(object) : nullptr;
}

Atom DisplayBridge::createWrapper(DisplayObject* object, ClassObject* klass) {
  auto* instance = vm_.allocateObject(klass);
  const Atom atom = Atom::makeObject(instance);
  by_instance_.emplace(instance, object);
  roots_.push_back(atom);
  wrappers_.emplace(object, atom);
  return atom;
}

Atom DisplayBridge::wrap(DisplayObject* object) {
  if (object == nullptr) {
    return Atom::null();
  }
  const auto existing = wrappers_.find(object);
  if (existing != wrappers_.end()) {
    return existing->second;
  }
  ClassObject* klass = display_object_class_;
  if (object->isMovieClip()) {
    klass = movieclip_class_;
  } else if (object->isContainer()) {
    klass = sprite_class_;
  }
  return createWrapper(object, klass != nullptr ? klass : vm_.findClass("Object"));
}

void DisplayBridge::bindInstance(Atom instance, DisplayObject* object) {
  if (!instance.isObject() || !isScriptObjectKind(instance.asObject()->kind)) {
    return;
  }
  auto* script_object = static_cast<ScriptObject*>(instance.asObject());
  by_instance_[script_object] = object;
  wrappers_[object] = instance;
  roots_.push_back(instance);
}

Atom DisplayBridge::attachClass(std::string_view class_name, DisplayObject* object) {
  ClassObject* klass = vm_.findClass(class_name);
  if (klass == nullptr || object == nullptr) {
    return Atom::null();
  }
  const Atom instance = vm_.constructValue(Atom::makeObject(klass), 0, nullptr);
  bindInstance(instance, object);
  return instance;
}

void DisplayBridge::setSymbolClasses(
    const std::unordered_map<CharacterId, std::string>& bindings) {
  symbol_classes_ = bindings;
}

void DisplayBridge::bindDocumentClass() {
  const auto found = symbol_classes_.find(0);
  if (found != symbol_classes_.end()) {
    (void)attachClass(found->second, &stage_.root());
  }
}

void DisplayBridge::onPlaced(DisplayObject& object) {
  if (symbol_classes_.empty()) {
    return;
  }
  const auto found = symbol_classes_.find(object.characterId());
  if (found != symbol_classes_.end()) {
    (void)attachClass(found->second, &object);
  }
}

void DisplayBridge::install() {
  g_bridge = this;
  vm_.addRootProvider([this](std::vector<std::uintptr_t>& roots) {
    for (const Atom atom : roots_) {
      roots.push_back(atom.bits());
    }
  });

  ClassObject* object_class = vm_.findClass("Object");
  display_object_class_ = vm_.defineClass("DisplayObject", object_class);
  container_class_ = vm_.defineClass("DisplayObjectContainer", display_object_class_);
  sprite_class_ = vm_.defineClass("Sprite", container_class_);
  movieclip_class_ = vm_.defineClass("MovieClip", sprite_class_);

  Traits* display = display_object_class_->instanceTraits();
  vm_.addNativeAccessor(display, "x", displayobject_get_x, displayobject_set_x);
  vm_.addNativeAccessor(display, "y", displayobject_get_y, displayobject_set_y);
  vm_.addNativeAccessor(display, "scaleX", displayobject_get_scale_x, displayobject_set_scale_x);
  vm_.addNativeAccessor(display, "scaleY", displayobject_get_scale_y, displayobject_set_scale_y);
  vm_.addNativeAccessor(display, "rotation", displayobject_get_rotation,
                        displayobject_set_rotation);
  vm_.addNativeAccessor(display, "alpha", displayobject_get_alpha, displayobject_set_alpha);
  vm_.addNativeAccessor(display, "visible", displayobject_get_visible,
                        displayobject_set_visible);
  vm_.addNativeAccessor(display, "name", displayobject_get_name, displayobject_set_name);
  vm_.addNativeAccessor(display, "width", displayobject_get_width, nullptr);

  Traits* container = container_class_->instanceTraits();
  vm_.addNativeMethod(container, "addChild", container_add_child);
  vm_.addNativeMethod(container, "removeChild", container_remove_child);
  vm_.addNativeAccessor(container, "numChildren", container_get_num_children, nullptr);
  vm_.addNativeMethod(container, "getChildAt", container_get_child_at);
  vm_.addNativeMethod(container, "getChildByName", container_get_child_by_name);

  Traits* clip = movieclip_class_->instanceTraits();
  vm_.addNativeAccessor(clip, "currentFrame", movieclip_get_current_frame, nullptr);
  vm_.addNativeAccessor(clip, "totalFrames", movieclip_get_total_frames, nullptr);
  vm_.addNativeAccessor(clip, "framesLoaded", movieclip_get_frames_loaded, nullptr);
  vm_.addNativeMethod(clip, "play", movieclip_play);
  vm_.addNativeMethod(clip, "stop", movieclip_stop);
  vm_.addNativeMethod(clip, "nextFrame", movieclip_next_frame);
  vm_.addNativeMethod(clip, "prevFrame", movieclip_prev_frame);
  vm_.addNativeMethod(clip, "gotoAndPlay", movieclip_goto_and_play);
  vm_.addNativeMethod(clip, "gotoAndStop", movieclip_goto_and_stop);

  stage_.setPlaceHook(
      [this](DisplayObject& object, const swf::PlaceObjectTag&) { onPlaced(object); });

  // `root` lets scripts reach the main timeline before document classes exist.
  vm_.defineGlobal("root", wrap(&stage_.root()));

  // Objects placed before the hook existed (frame 1 of the Stage constructor)
  // still need their SymbolClass instances.
  stage_.root().rebuild();
}

}  // namespace reflash::avm2
