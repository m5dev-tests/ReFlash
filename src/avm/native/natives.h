#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>

#include "avm/avm2/interp.h"

namespace reflash::avm2::native {

/// One built-in: name plus the unified native entry point. Tables are kept
/// sorted by name so installation order (and therefore interned ids) is stable.
struct NativeEntry {
  std::string_view name;
  NativeFn fn;
};

template <std::size_t N>
constexpr bool isSorted(const NativeEntry (&table)[N]) {
  for (std::size_t i = 1; i < N; ++i) {
    if (!(table[i - 1].name < table[i].name)) {
      return false;
    }
  }
  return true;
}

// --- argument helpers ------------------------------------------------------

inline Atom argAt(int argc, Atom* argv, int index) {
  return index < argc ? argv[index] : Atom::undefined();
}

inline double argNumber(int argc, Atom* argv, int index, double fallback) {
  return index < argc && !argv[index].isUndefined() ? argv[index].toNumber() : fallback;
}

inline std::int32_t argInt(int argc, Atom* argv, int index, std::int32_t fallback) {
  return index < argc && !argv[index].isUndefined() ? argv[index].toInt32() : fallback;
}

inline std::string argString(int argc, Atom* argv, int index) {
  return index < argc ? atomToString(argv[index]) : std::string{};
}

// --- receiver helpers ------------------------------------------------------

inline ArrayObject* thisArray(MethodEnv* env) {
  if (env == nullptr || !env->this_value.isObject() ||
      env->this_value.asObject()->kind != GcKind::Array) {
    throw ThrownValue{env != nullptr && env->vm != nullptr
                          ? env->vm->makeString("TypeError: receiver is not an Array")
                          : Atom::undefined()};
  }
  return static_cast<ArrayObject*>(env->this_value.asObject());
}

inline ScriptObject* thisScriptObject(MethodEnv* env) {
  if (env == nullptr || !env->this_value.isObject() ||
      !isScriptObjectKind(env->this_value.asObject()->kind)) {
    throw ThrownValue{env != nullptr && env->vm != nullptr
                          ? env->vm->makeString("TypeError: receiver is not an object")
                          : Atom::undefined()};
  }
  return static_cast<ScriptObject*>(env->this_value.asObject());
}

/// Text of a primitive string receiver ("abc"), or "" for other values.
inline std::string_view thisString(MethodEnv* env) {
  const Atom value = env->this_value;
  if (!value.isObject() || value.asObject()->kind != GcKind::String) {
    return {};
  }
  return globalStrings().view(static_cast<const StringObject*>(value.asObject())->id);
}

inline double thisNumber(MethodEnv* env) {
  return env->this_value.toNumber();
}

inline Atom stringAtom(MethodEnv* env, std::string_view text) {
  return env->vm->makeString(text);
}

inline Atom numberAtom(MethodEnv* env, double value) {
  return env->vm->makeNumber(value);
}

/// Encodes one UTF-16 code unit as UTF-8 (BMP only; surrogate pairs are left
/// to the later Unicode milestone).
std::string utf8FromCodeUnit(std::uint32_t code);

// --- installation ----------------------------------------------------------

void installObjectNatives(Vm& vm);
void installArrayNatives(Vm& vm);
void installStringNatives(Vm& vm);
void installMathNatives(Vm& vm);
void installDateNatives(Vm& vm);

}  // namespace reflash::avm2::native
