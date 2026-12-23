#include "avm/native/bitmap_natives.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "avm/native/natives.h"
#include "core/name.h"
#include "render/sw/backend_sw.h"

namespace reflash::avm2 {
namespace {

using native::argAt;
using native::argInt;
using native::thisScriptObject;

/// Active bridge. Natives are plain function pointers, so one at a time.
BitmapBridge* g_bitmaps = nullptr;

BitmapBridge& bridge() {
  return *g_bitmaps;
}

/// Script object behind an atom, or nullptr for primitives and other objects.
ScriptObject* asScript(Atom value) {
  if (!value.isObject() || !isScriptObjectKind(value.asObject()->kind)) {
    return nullptr;
  }
  return static_cast<ScriptObject*>(value.asObject());
}

BitmapData* thisData(MethodEnv* env) {
  return env == nullptr ? nullptr : bridge().stateOf(env->this_value);
}

std::uint32_t argColour(int argc, Atom* argv, int index, std::uint32_t fallback) {
  return index < argc && !argv[index].isUndefined()
             ? static_cast<std::uint32_t>(argv[index].toInt32())
             : fallback;
}

bool argBool(int argc, Atom* argv, int index, bool fallback) {
  return index < argc && !argv[index].isUndefined() ? argv[index].toInt32() != 0 : fallback;
}

/// AS3 speaks straight ARGB; surfaces hold premultiplied pixels.
std::uint32_t argbAt(const Surface& surface, int x, int y) {
  const Rgba8 colour = surface.getPixel(x, y);
  return (static_cast<std::uint32_t>(colour.a) << 24) |
         (static_cast<std::uint32_t>(colour.r) << 16) |
         (static_cast<std::uint32_t>(colour.g) << 8) | static_cast<std::uint32_t>(colour.b);
}

void setArgb(Surface& surface, int x, int y, std::uint32_t argb) {
  surface.setPixel(x, y,
                   Rgba8{static_cast<std::uint8_t>((argb >> 16) & 0xFFu),
                         static_cast<std::uint8_t>((argb >> 8) & 0xFFu),
                         static_cast<std::uint8_t>(argb & 0xFFu),
                         static_cast<std::uint8_t>((argb >> 24) & 0xFFu)});
}

struct IntRect {
  int x{0};
  int y{0};
  int width{0};
  int height{0};
};

int propertyInt(Vm& vm, Atom object, std::string_view name) {
  const Atom value = vm.getProperty(object, globalStrings().intern(name));
  return value.isUndefined() ? 0 : static_cast<int>(std::lround(value.toNumber()));
}

IntRect readRect(Vm& vm, Atom object) {
  return IntRect{propertyInt(vm, object, "x"), propertyInt(vm, object, "y"),
                 propertyInt(vm, object, "width"), propertyInt(vm, object, "height")};
}

Mat2D readMatrix(Vm& vm, Atom object) {
  Mat2D matrix;
  const auto read = [&](std::string_view name, float fallback) {
    const Atom value = vm.getProperty(object, globalStrings().intern(name));
    return value.isUndefined() ? fallback : static_cast<float>(value.toNumber());
  };
  matrix.a = read("a", 1.0f);
  matrix.b = read("b", 0.0f);
  matrix.c = read("c", 0.0f);
  matrix.d = read("d", 1.0f);
  matrix.tx = read("tx", 0.0f);
  matrix.ty = read("ty", 0.0f);
  return matrix;
}

/// Nearest-neighbour composite of `source` through `matrix` (draw() on pixels).
void blit(Surface& target, const Surface& source, const Mat2D& matrix) {
  const auto inverse = matrix.inverse();
  if (!inverse || target.empty() || source.empty()) {
    return;
  }
  for (int y = 0; y < target.height(); ++y) {
    for (int x = 0; x < target.width(); ++x) {
      const Vec2 local =
          inverse->apply(Vec2{static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f});
      const int sx = static_cast<int>(std::floor(local.x));
      const int sy = static_cast<int>(std::floor(local.y));
      if (sx < 0 || sy < 0 || sx >= source.width() || sy >= source.height()) {
        continue;
      }
      const std::uint32_t src = source.getPremultiplied(sx, sy);
      const std::uint32_t dst = target.getPremultiplied(x, y);
      const auto src_alpha = static_cast<float>((src >> 24) & 0xFFu) / 255.0f;
      const auto dst_alpha = static_cast<float>((dst >> 24) & 0xFFu) / 255.0f;
      const float out_alpha = src_alpha + dst_alpha * (1.0f - src_alpha);
      if (out_alpha <= 0.0f) {
        continue;
      }
      const auto mix = [&](int shift) {
        const auto s = static_cast<float>((src >> shift) & 0xFFu);
        const auto d = static_cast<float>((dst >> shift) & 0xFFu) * (1.0f - src_alpha);
        return static_cast<std::uint32_t>(std::clamp(s + d, 0.0f, 255.0f));
      };
      target.setPremultiplied(x, y,
                              (static_cast<std::uint32_t>(out_alpha * 255.0f + 0.5f) << 24) |
                                  (mix(16) << 16) | (mix(8) << 8) | mix(0));
    }
  }
}

// --- BitmapData ------------------------------------------------------------

Atom bitmapdata_constructor(MethodEnv* env, int argc, Atom* argv) {
  auto* self = thisScriptObject(env);
  bridge().allocate(self, argInt(argc, argv, 0, 0), argInt(argc, argv, 1, 0),
                    argBool(argc, argv, 2, true), argColour(argc, argv, 3, 0xFFFFFFFFu));
  return env->this_value;
}

Atom bitmapdata_get_width(MethodEnv* env, int, Atom*) {
  const BitmapData* state = thisData(env);
  return Atom::makeInt(state != nullptr ? state->surface.width() : 0);
}

Atom bitmapdata_get_height(MethodEnv* env, int, Atom*) {
  const BitmapData* state = thisData(env);
  return Atom::makeInt(state != nullptr ? state->surface.height() : 0);
}

Atom bitmapdata_get_transparent(MethodEnv* env, int, Atom*) {
  const BitmapData* state = thisData(env);
  return Atom::boolean(state != nullptr && state->transparent);
}

Atom bitmapdata_get_rect(MethodEnv* env, int, Atom*) {
  const BitmapData* state = thisData(env);
  Vm& vm = *env->vm;
  const Atom rect = Atom::makeObject(vm.allocateObject(vm.findClass("Object")));
  vm.setProperty(rect, globalStrings().intern("x"), Atom::makeInt(0));
  vm.setProperty(rect, globalStrings().intern("y"), Atom::makeInt(0));
  vm.setProperty(rect, globalStrings().intern("width"),
                 Atom::makeInt(state != nullptr ? state->surface.width() : 0));
  vm.setProperty(rect, globalStrings().intern("height"),
                 Atom::makeInt(state != nullptr ? state->surface.height() : 0));
  return rect;
}

bool inside(const Surface& surface, int x, int y) {
  return x >= 0 && y >= 0 && x < surface.width() && y < surface.height();
}

Atom bitmapdata_get_pixel(MethodEnv* env, int argc, Atom* argv) {
  BitmapData* state = thisData(env);
  const int x = argInt(argc, argv, 0, 0);
  const int y = argInt(argc, argv, 1, 0);
  if (state == nullptr || !inside(state->surface, x, y)) {
    return Atom::makeInt(0);
  }
  return Atom::makeInt(static_cast<std::int32_t>(argbAt(state->surface, x, y) & 0xFFFFFFu));
}

Atom bitmapdata_get_pixel32(MethodEnv* env, int argc, Atom* argv) {
  BitmapData* state = thisData(env);
  const int x = argInt(argc, argv, 0, 0);
  const int y = argInt(argc, argv, 1, 0);
  if (state == nullptr || !inside(state->surface, x, y)) {
    return Atom::makeInt(0);
  }
  return Atom::makeInt(static_cast<std::int32_t>(argbAt(state->surface, x, y)));
}

Atom bitmapdata_set_pixel(MethodEnv* env, int argc, Atom* argv) {
  BitmapData* state = thisData(env);
  const int x = argInt(argc, argv, 0, 0);
  const int y = argInt(argc, argv, 1, 0);
  if (state == nullptr || !inside(state->surface, x, y)) {
    return Atom::undefined();
  }
  // setPixel keeps the destination alpha, like Flash.
  const Rgba8 existing = state->surface.getPixel(x, y);
  const auto rgb = argColour(argc, argv, 2, 0);
  state->surface.setPixel(x, y,
                          Rgba8{static_cast<std::uint8_t>((rgb >> 16) & 0xFFu),
                                static_cast<std::uint8_t>((rgb >> 8) & 0xFFu),
                                static_cast<std::uint8_t>(rgb & 0xFFu), existing.a});
  ++state->version;
  return Atom::undefined();
}

Atom bitmapdata_set_pixel32(MethodEnv* env, int argc, Atom* argv) {
  BitmapData* state = thisData(env);
  const int x = argInt(argc, argv, 0, 0);
  const int y = argInt(argc, argv, 1, 0);
  if (state == nullptr || !inside(state->surface, x, y)) {
    return Atom::undefined();
  }
  setArgb(state->surface, x, y, argColour(argc, argv, 2, 0));
  ++state->version;
  return Atom::undefined();
}

Atom bitmapdata_fill_rect(MethodEnv* env, int argc, Atom* argv) {
  BitmapData* state = thisData(env);
  if (state == nullptr || argc < 1) {
    return Atom::undefined();
  }
  const IntRect rect = readRect(*env->vm, argv[0]);
  const auto argb = argColour(argc, argv, 1, 0);
  const int left = std::max(0, rect.x);
  const int top = std::max(0, rect.y);
  const int right = std::min(state->surface.width(), rect.x + rect.width);
  const int bottom = std::min(state->surface.height(), rect.y + rect.height);
  for (int y = top; y < bottom; ++y) {
    for (int x = left; x < right; ++x) {
      setArgb(state->surface, x, y, argb);
    }
  }
  ++state->version;
  return Atom::undefined();
}

Atom bitmapdata_copy_pixels(MethodEnv* env, int argc, Atom* argv) {
  BitmapData* state = thisData(env);
  BitmapData* source = argc > 0 ? bridge().stateOf(argv[0]) : nullptr;
  if (state == nullptr || source == nullptr || argc < 3) {
    return Atom::undefined();
  }
  const IntRect rect = readRect(*env->vm, argv[1]);
  const int dest_x = propertyInt(*env->vm, argv[2], "x");
  const int dest_y = propertyInt(*env->vm, argv[2], "y");
  const bool merge_alpha = argBool(argc, argv, 5, false);

  for (int y = 0; y < rect.height; ++y) {
    for (int x = 0; x < rect.width; ++x) {
      const int sx = rect.x + x;
      const int sy = rect.y + y;
      const int dx = dest_x + x;
      const int dy = dest_y + y;
      if (!inside(source->surface, sx, sy) || !inside(state->surface, dx, dy)) {
        continue;
      }
      std::uint32_t argb = argbAt(source->surface, sx, sy);
      if (merge_alpha) {
        const auto src_alpha = static_cast<std::uint32_t>((argb >> 24) & 0xFFu);
        const auto dst_alpha = static_cast<std::uint32_t>(argbAt(state->surface, dx, dy) >> 24);
        argb = ((src_alpha * dst_alpha / 255u) << 24) | (argb & 0xFFFFFFu);
      }
      setArgb(state->surface, dx, dy, argb);
    }
  }
  ++state->version;
  return Atom::undefined();
}

Atom bitmapdata_draw(MethodEnv* env, int argc, Atom* argv) {
  BitmapData* state = thisData(env);
  if (state == nullptr || argc < 1) {
    return Atom::undefined();
  }
  const Atom source = argv[0];
  if (source.isNull() || source.isUndefined()) {
    return Atom::undefined();
  }
  const Mat2D matrix = argc > 1 && argv[1].isObject() ? readMatrix(*env->vm, argv[1]) : Mat2D{};

  if (const BitmapData* pixels = bridge().stateOf(source)) {
    blit(state->surface, pixels->surface, matrix);
    ++state->version;
    return Atom::undefined();
  }

  DisplayObject* object = DisplayBridge::unwrap(source);
  if (object == nullptr) {
    return Atom::undefined();
  }

  // Render the subtree into the bitmap through the software backend. The
  // texture cache is local: it is dropped once the frame is composited.
  BackendSW backend;
  backend.beginFrame(state->surface);
  TextureCache textures;
  std::vector<DrawItem> items;
  collectDrawItems(*object, bridge().stage().movie().characters, matrix, ColorTransform{}, 1.0f,
                   textures, backend, items);
  if (!items.empty()) {
    backend.drawBatch(items);
  }
  backend.endFrame();
  textures.release(backend);
  ++state->version;
  return Atom::undefined();
}

Atom bitmapdata_dispose(MethodEnv* env, int, Atom*) {
  BitmapData* state = thisData(env);
  if (state == nullptr) {
    return Atom::undefined();
  }
  state->surface = Surface{};
  state->disposed = true;
  ++state->version;
  return Atom::undefined();
}

// --- Bitmap ----------------------------------------------------------------

Atom bitmap_constructor(MethodEnv* env, int argc, Atom* argv) {
  bridge().attachBitmap(env->this_value, argAt(argc, argv, 0));
  return env->this_value;
}

Atom bitmap_get_bitmap_data(MethodEnv* env, int, Atom*) {
  return bridge().bitmapDataAtom(env->this_value);
}

Atom bitmap_set_bitmap_data(MethodEnv* env, int argc, Atom* argv) {
  auto* object = dynamic_cast<BitmapObject*>(DisplayBridge::unwrap(env->this_value));
  if (object != nullptr) {
    bridge().setBitmapData(object, argAt(argc, argv, 0));
  }
  return Atom::undefined();
}

Atom bitmap_get_smoothing(MethodEnv*, int, Atom*) {
  return Atom::makeInt(1);
}

Atom bitmap_set_smoothing(MethodEnv*, int, Atom*) {
  return Atom::undefined();
}

}  // namespace

BitmapBridge::BitmapBridge(Vm& vm, DisplayBridge& display, Stage& stage)
    : vm_(vm), display_(display), stage_(stage) {}

BitmapBridge::~BitmapBridge() {
  if (g_bitmaps == this) {
    g_bitmaps = nullptr;
  }
}

void BitmapBridge::install() {
  g_bitmaps = this;
  ClassObject* object_class = vm_.findClass("Object");
  bitmap_data_class_ = vm_.defineClass("BitmapData", object_class);
  bitmap_class_ = vm_.defineClass("Bitmap", display_.displayObjectClass());

  bitmap_data_class_->setConstructor(vm_.makeNativeMethod("BitmapData", bitmapdata_constructor));
  bitmap_class_->setConstructor(vm_.makeNativeMethod("Bitmap", bitmap_constructor));

  Traits* data = bitmap_data_class_->instanceTraits();
  vm_.addNativeAccessor(data, "width", bitmapdata_get_width, nullptr);
  vm_.addNativeAccessor(data, "height", bitmapdata_get_height, nullptr);
  vm_.addNativeAccessor(data, "transparent", bitmapdata_get_transparent, nullptr);
  vm_.addNativeAccessor(data, "rect", bitmapdata_get_rect, nullptr);
  vm_.addNativeMethod(data, "getPixel", bitmapdata_get_pixel);
  vm_.addNativeMethod(data, "getPixel32", bitmapdata_get_pixel32);
  vm_.addNativeMethod(data, "setPixel", bitmapdata_set_pixel);
  vm_.addNativeMethod(data, "setPixel32", bitmapdata_set_pixel32);
  vm_.addNativeMethod(data, "fillRect", bitmapdata_fill_rect);
  vm_.addNativeMethod(data, "copyPixels", bitmapdata_copy_pixels);
  vm_.addNativeMethod(data, "draw", bitmapdata_draw);
  vm_.addNativeMethod(data, "dispose", bitmapdata_dispose);

  Traits* bitmap = bitmap_class_->instanceTraits();
  vm_.addNativeAccessor(bitmap, "bitmapData", bitmap_get_bitmap_data, bitmap_set_bitmap_data);
  vm_.addNativeAccessor(bitmap, "smoothing", bitmap_get_smoothing, bitmap_set_smoothing);
}

BitmapData* BitmapBridge::allocate(const ScriptObject* instance, int width, int height,
                                   bool transparent, std::uint32_t fill) {
  auto state = std::make_unique<BitmapData>();
  state->transparent = transparent;
  if (width > 0 && height > 0) {
    state->surface = Surface(width, height);
    const auto alpha = transparent ? static_cast<std::uint8_t>((fill >> 24) & 0xFFu)
                                   : static_cast<std::uint8_t>(255);
    state->surface.clear(Rgba8{static_cast<std::uint8_t>((fill >> 16) & 0xFFu),
                               static_cast<std::uint8_t>((fill >> 8) & 0xFFu),
                               static_cast<std::uint8_t>(fill & 0xFFu), alpha});
  }
  BitmapData* raw = state.get();
  states_[instance] = std::move(state);
  return raw;
}

BitmapData* BitmapBridge::stateOf(Atom value) const {
  const auto* key = asScript(value);
  if (key == nullptr) {
    return nullptr;
  }
  const auto found = states_.find(key);
  return found != states_.end() ? found->second.get() : nullptr;
}

const Surface* BitmapBridge::surfaceOf(Atom value) const {
  const BitmapData* state = stateOf(value);
  return state != nullptr ? &state->surface : nullptr;
}

void BitmapBridge::attachBitmap(Atom instance, Atom data) {
  BitmapData* state = stateOf(data);
  auto object = std::make_unique<BitmapObject>(0, state != nullptr ? &state->surface : nullptr,
                                               next_cache_key_++);
  if (state != nullptr) {
    object->setBitmap(&state->surface, &state->version);
  }
  auto* raw = static_cast<BitmapObject*>(staging_.addChild(std::move(object)));
  ++created_bitmaps_;
  display_.bindInstance(instance, raw);
  if (state != nullptr && asScript(instance) != nullptr) {
    bitmap_data_atoms_[asScript(instance)] = data;
  }
}

void BitmapBridge::setBitmapData(BitmapObject* object, Atom data) {
  BitmapData* state = stateOf(data);
  object->setBitmap(state != nullptr ? &state->surface : nullptr,
                    state != nullptr ? &state->version : nullptr);
  const auto* key = asScript(display_.wrap(object));
  if (key == nullptr) {
    return;
  }
  if (state != nullptr) {
    bitmap_data_atoms_[key] = data;
  } else {
    bitmap_data_atoms_.erase(key);
  }
}

Atom BitmapBridge::bitmapDataAtom(Atom instance) const {
  const auto* key = asScript(instance);
  if (key == nullptr) {
    return Atom::null();
  }
  const auto found = bitmap_data_atoms_.find(key);
  return found != bitmap_data_atoms_.end() ? found->second : Atom::null();
}

}  // namespace reflash::avm2
