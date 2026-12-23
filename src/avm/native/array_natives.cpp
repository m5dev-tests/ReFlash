#include <algorithm>
#include <iterator>
#include <string>

#include "avm/native/natives.h"

namespace reflash::avm2::native {
namespace {

std::int64_t clampIndex(double raw, std::int64_t length) {
  const auto value = static_cast<std::int64_t>(raw);
  if (value < 0) {
    return std::max<std::int64_t>(0, length + value);
  }
  return std::min(value, length);
}

// --- Array ---------------------------------------------------------------

Atom array_length_getter(MethodEnv* env, int, Atom*) {
  return Atom::makeInt(static_cast<std::int32_t>(thisArray(env)->length()));
}

Atom array_length_setter(MethodEnv* env, int argc, Atom* argv) {
  auto* array = thisArray(env);
  const auto length = argInt(argc, argv, 0, 0);
  if (length >= 0) {
    array->elements().resize(static_cast<std::size_t>(length));
  }
  return Atom::undefined();
}

Atom array_push(MethodEnv* env, int argc, Atom* argv) {
  auto* array = thisArray(env);
  for (int i = 0; i < argc; ++i) {
    array->elements().push_back(argv[i]);
  }
  return Atom::makeInt(static_cast<std::int32_t>(array->length()));
}

Atom array_pop(MethodEnv* env, int, Atom*) {
  auto* array = thisArray(env);
  if (array->elements().empty()) {
    return Atom::undefined();
  }
  const Atom value = array->elements().back();
  array->elements().pop_back();
  return value;
}

Atom array_shift(MethodEnv* env, int, Atom*) {
  auto* array = thisArray(env);
  if (array->elements().empty()) {
    return Atom::undefined();
  }
  const Atom value = array->elements().front();
  array->elements().erase(array->elements().begin());
  return value;
}

Atom array_unshift(MethodEnv* env, int argc, Atom* argv) {
  auto* array = thisArray(env);
  auto& elements = array->elements();
  elements.insert(elements.begin(), argv, argv + argc);
  return Atom::makeInt(static_cast<std::int32_t>(elements.size()));
}

Atom array_slice(MethodEnv* env, int argc, Atom* argv) {
  auto* array = thisArray(env);
  const auto& elements = array->elements();
  const auto length = static_cast<std::int64_t>(elements.size());
  const auto from = clampIndex(argNumber(argc, argv, 0, 0.0), length);
  const auto to = argc > 1 && !argv[1].isUndefined()
                      ? clampIndex(argv[1].toNumber(), length)
                      : length;
  auto* result = env->vm->allocateArray();
  for (auto i = from; i < to; ++i) {
    result->elements().push_back(elements[static_cast<std::size_t>(i)]);
  }
  return Atom::makeObject(result);
}

Atom array_join(MethodEnv* env, int argc, Atom* argv) {
  auto* array = thisArray(env);
  const std::string separator =
      argc > 0 && !argv[0].isUndefined() ? atomToString(argv[0]) : std::string{","};
  std::string out;
  bool first = true;
  for (const auto& element : array->elements()) {
    if (!first) {
      out += separator;
    }
    first = false;
    if (!element.isNull() && !element.isUndefined()) {
      out += atomToString(element);
    }
  }
  return stringAtom(env, out);
}

Atom array_toString(MethodEnv* env, int argc, Atom* argv) {
  return array_join(env, argc, argv);
}

Atom array_indexOf(MethodEnv* env, int argc, Atom* argv) {
  auto* array = thisArray(env);
  const Atom needle = argAt(argc, argv, 0);
  const auto& elements = array->elements();
  const auto start = clampIndex(argNumber(argc, argv, 1, 0.0), static_cast<std::int64_t>(elements.size()));
  for (auto i = start; i < static_cast<std::int64_t>(elements.size()); ++i) {
    if (atomStrictEquals(elements[static_cast<std::size_t>(i)], needle)) {
      return Atom::makeInt(static_cast<std::int32_t>(i));
    }
  }
  return Atom::makeInt(-1);
}

Atom array_reverse(MethodEnv* env, int, Atom*) {
  auto* array = thisArray(env);
  std::reverse(array->elements().begin(), array->elements().end());
  return env->this_value;
}

Atom array_concat(MethodEnv* env, int argc, Atom* argv) {
  auto* array = thisArray(env);
  auto* result = env->vm->allocateArray(array->length() + static_cast<std::size_t>(argc));
  for (const auto& element : array->elements()) {
    result->elements().push_back(element);
  }
  for (int i = 0; i < argc; ++i) {
    if (argv[i].isObject() && argv[i].asObject()->kind == GcKind::Array) {
      for (const auto& element : static_cast<ArrayObject*>(argv[i].asObject())->elements()) {
        result->elements().push_back(element);
      }
    } else {
      result->elements().push_back(argv[i]);
    }
  }
  return Atom::makeObject(result);
}

Atom array_constructor(MethodEnv* env, int argc, Atom* argv) {
  if (env->this_value.isObject() && env->this_value.asObject()->kind == GcKind::Array) {
    auto* array = static_cast<ArrayObject*>(env->this_value.asObject());
    if (argc == 1 && argv[0].isNumber()) {
      const auto length = argv[0].toInt32();
      if (length > 0) {
        array->elements().resize(static_cast<std::size_t>(length));
      }
      return env->this_value;
    }
    for (int i = 0; i < argc; ++i) {
      array->elements().push_back(argv[i]);
    }
    return env->this_value;
  }
  auto* array = env->vm->allocateArray(static_cast<std::size_t>(argc));
  for (int i = 0; i < argc; ++i) {
    array->elements().push_back(argv[i]);
  }
  return Atom::makeObject(array);
}

constexpr NativeEntry kArrayNatives[] = {
    {"concat", array_concat},
    {"indexOf", array_indexOf},
    {"join", array_join},
    {"pop", array_pop},
    {"push", array_push},
    {"reverse", array_reverse},
    {"shift", array_shift},
    {"slice", array_slice},
    {"toString", array_toString},
    {"unshift", array_unshift},
};
static_assert(isSorted(kArrayNatives), "Array native table must be sorted by name");

}  // namespace

void installArrayNatives(Vm& vm) {
  ClassObject* klass = vm.defineClass("Array", vm.findClass("Object"));
  if (klass == nullptr) {
    return;
  }
  Traits* traits = klass->instanceTraits();
  for (const auto& entry : kArrayNatives) {
    vm.addNativeMethod(traits, entry.name, entry.fn);
  }
  vm.addNativeAccessor(traits, "length", array_length_getter, array_length_setter);
  klass->setConstructor(vm.makeNativeMethod("Array", array_constructor));
}

}  // namespace reflash::avm2::native
