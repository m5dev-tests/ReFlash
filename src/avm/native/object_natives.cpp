#include <cmath>
#include <cstdio>
#include <iterator>
#include <limits>
#include <string>

#include "avm/native/natives.h"

namespace reflash::avm2::native {
namespace {

// --- Object ----------------------------------------------------------------

Atom object_toString(MethodEnv* env, int, Atom*) {
  if (env->this_value.isObject() && env->this_value.asObject()->kind == GcKind::Class) {
    const auto* klass = static_cast<ClassObject*>(env->this_value.asObject());
    const auto name = std::string{globalStrings().view(klass->className())};
    return stringAtom(env, "function " + name + "() {}");
  }
  return stringAtom(env, "[object Object]");
}

Atom object_hasOwnProperty(MethodEnv* env, int argc, Atom* argv) {
  if (!env->this_value.isObject() || !isScriptObjectKind(env->this_value.asObject()->kind)) {
    return Atom::boolean(false);
  }
  const auto name = globalStrings().intern(argString(argc, argv, 0));
  auto* object = static_cast<ScriptObject*>(env->this_value.asObject());
  if (object->hasOwnProperty(name)) {
    return Atom::boolean(true);
  }
  // Array/String indices live outside the dynamic map.
  ArrayObject* array = env->this_value.asObject()->kind == GcKind::Array
                           ? static_cast<ArrayObject*>(env->this_value.asObject())
                           : nullptr;
  return Atom::boolean(array != nullptr && array->hasOwnProperty(name));
}

constexpr NativeEntry kObjectNatives[] = {
    {"hasOwnProperty", object_hasOwnProperty},
    {"toString", object_toString},
};
static_assert(isSorted(kObjectNatives), "Object native table must be sorted by name");

// --- Function --------------------------------------------------------------

Atom function_call(MethodEnv* env, int argc, Atom* argv) {
  if (argc == 0) {
    return env->vm->callValue(env->this_value, Atom::undefined(), 0, nullptr);
  }
  return env->vm->callValue(env->this_value, argv[0], argc - 1, argv + 1);
}

Atom function_apply(MethodEnv* env, int argc, Atom* argv) {
  const Atom this_arg = argAt(argc, argv, 0);
  const Atom args_array = argAt(argc, argv, 1);
  if (args_array.isObject() && args_array.asObject()->kind == GcKind::Array) {
    auto* array = static_cast<ArrayObject*>(args_array.asObject());
    auto& elements = array->elements();
    return env->vm->callValue(env->this_value, this_arg, static_cast<int>(elements.size()),
                              elements.data());
  }
  if (args_array.isNull() || args_array.isUndefined()) {
    return env->vm->callValue(env->this_value, this_arg, 0, nullptr);
  }
  throw ThrownValue{env->vm->makeString("TypeError: apply expects an Array")};
}

constexpr NativeEntry kFunctionNatives[] = {
    {"apply", function_apply},
    {"call", function_call},
};
static_assert(isSorted(kFunctionNatives), "Function native table must be sorted by name");

// --- Number / int / uint ---------------------------------------------------

Atom number_toFixed(MethodEnv* env, int argc, Atom* argv) {
  const double value = thisNumber(env);
  std::int32_t digits = argInt(argc, argv, 0, 0);
  digits = std::clamp<std::int32_t>(digits, 0, 20);
  if (!std::isfinite(value)) {
    return stringAtom(env, atomToString(env->vm->makeNumber(value)));
  }
  char buffer[512];
  std::snprintf(buffer, sizeof(buffer), "%.*f", static_cast<int>(digits), value);
  return stringAtom(env, buffer);
}

Atom number_toString(MethodEnv* env, int argc, Atom* argv) {
  const double value = thisNumber(env);
  const std::int32_t radix = argInt(argc, argv, 0, 10);
  if (radix < 2 || radix > 36 || radix == 10) {
    return stringAtom(env, atomToString(env->vm->makeNumber(value)));
  }
  if (!std::isfinite(value) || std::trunc(value) != value) {
    return stringAtom(env, atomToString(env->vm->makeNumber(value)));
  }
  const bool negative = value < 0;
  auto magnitude = static_cast<std::uint64_t>(std::fabs(value));
  std::string digits;
  if (magnitude == 0) {
    digits = "0";
  }
  while (magnitude != 0) {
    const auto digit = static_cast<unsigned>(magnitude % static_cast<std::uint64_t>(radix));
    digits.insert(digits.begin(), static_cast<char>(digit < 10 ? '0' + digit : 'a' + digit - 10));
    magnitude /= static_cast<std::uint64_t>(radix);
  }
  return stringAtom(env, negative ? "-" + digits : digits);
}

Atom number_toPrecision(MethodEnv* env, int argc, Atom* argv) {
  const double value = thisNumber(env);
  const std::int32_t digits = argInt(argc, argv, 0, 0);
  if (digits <= 0) {
    return stringAtom(env, atomToString(env->vm->makeNumber(value)));
  }
  char buffer[512];
  std::snprintf(buffer, sizeof(buffer), "%.*g", static_cast<int>(std::clamp<std::int32_t>(digits, 1, 21)),
                value);
  return stringAtom(env, buffer);
}

constexpr NativeEntry kNumberNatives[] = {
    {"toFixed", number_toFixed},
    {"toPrecision", number_toPrecision},
    {"toString", number_toString},
};
static_assert(isSorted(kNumberNatives), "Number native table must be sorted by name");

Atom number_constructor(MethodEnv* env, int argc, Atom* argv) {
  const Atom value = argAt(argc, argv, 0);
  // `new Number(x)` fills the [[value]] slot; `Number(x)` returns a primitive.
  if (env->this_value.isObject() && isScriptObjectKind(env->this_value.asObject()->kind)) {
    static_cast<ScriptObject*>(env->this_value.asObject())
        ->setSlotValue(0, numberAtom(env, value.toNumber()));
    return env->this_value;
  }
  return numberAtom(env, value.toNumber());
}

// --- Boolean ---------------------------------------------------------------

Atom boolean_toString(MethodEnv* env, int, Atom*) {
  return stringAtom(env, env->this_value.toBoolean() ? "true" : "false");
}

constexpr NativeEntry kBooleanNatives[] = {
    {"toString", boolean_toString},
};
static_assert(isSorted(kBooleanNatives), "Boolean native table must be sorted by name");

void installTable(Vm& vm, Traits* traits, const NativeEntry* entries, std::size_t count) {
  for (std::size_t i = 0; i < count; ++i) {
    vm.addNativeMethod(traits, entries[i].name, entries[i].fn);
  }
}

}  // namespace

void installObjectNatives(Vm& vm) {
  // Object.prototype
  if (ClassObject* object_class = vm.findClass("Object")) {
    Traits* traits = object_class->instanceTraits();
    installTable(vm, traits, kObjectNatives, std::size(kObjectNatives));
    object_class->setConstructor(vm.makeNativeMethod("Object", [](MethodEnv* env, int, Atom*) {
      return env->this_value.isObject() ? env->this_value : Atom::makeObject(env->vm->allocateObject(nullptr));
    }));
  }

  // Function.prototype
  if (ClassObject* function_class = vm.defineClass("Function", vm.findClass("Object"))) {
    Traits* traits = function_class->instanceTraits();
    installTable(vm, traits, kFunctionNatives, std::size(kFunctionNatives));
  }

  // Number.prototype
  if (ClassObject* number_class = vm.defineClass("Number", vm.findClass("Object"))) {
    Traits* traits = number_class->instanceTraits();
    traits->addSlot(globalStrings().intern("[[value]]"), Atom::makeInt(0));
    installTable(vm, traits, kNumberNatives, std::size(kNumberNatives));
    number_class->setConstructor(vm.makeNativeMethod("Number", number_constructor));
    vm.defineGlobal("NaN", Atom::makeDouble(std::numeric_limits<double>::quiet_NaN()));
    vm.defineGlobal("Infinity", Atom::makeDouble(std::numeric_limits<double>::infinity()));
  }

  // int / uint reuse the Number methods.
  if (ClassObject* int_class = vm.defineClass("int", vm.findClass("Object"))) {
    Traits* traits = int_class->instanceTraits();
    traits->addSlot(globalStrings().intern("[[value]]"), Atom::makeInt(0));
    installTable(vm, traits, kNumberNatives, std::size(kNumberNatives));
    traits->addSlot(globalStrings().intern("MAX_VALUE"), Atom::makeInt(2147483647));
    traits->addSlot(globalStrings().intern("MIN_VALUE"), Atom::makeInt(-2147483648));
  }
  if (ClassObject* uint_class = vm.defineClass("uint", vm.findClass("Object"))) {
    Traits* traits = uint_class->instanceTraits();
    traits->addSlot(globalStrings().intern("[[value]]"), Atom::makeInt(0));
    installTable(vm, traits, kNumberNatives, std::size(kNumberNatives));
    traits->addSlot(globalStrings().intern("MAX_VALUE"), Atom::makeDouble(4294967295.0));
    traits->addSlot(globalStrings().intern("MIN_VALUE"), Atom::makeInt(0));
  }

  // Boolean
  if (ClassObject* boolean_class = vm.defineClass("Boolean", vm.findClass("Object"))) {
    Traits* traits = boolean_class->instanceTraits();
    traits->addSlot(globalStrings().intern("[[value]]"), Atom::boolean(false));
    installTable(vm, traits, kBooleanNatives, std::size(kBooleanNatives));
  }

  // Number statics are class (static) properties: register on the class object.
  if (ClassObject* number_class = vm.findClass("Number")) {
    number_class->initProperty(globalStrings().intern("MAX_VALUE"),
                               Atom::makeDouble(std::numeric_limits<double>::max()));
    number_class->initProperty(globalStrings().intern("MIN_VALUE"),
                               Atom::makeDouble(std::numeric_limits<double>::min()));
    number_class->initProperty(globalStrings().intern("NaN"),
                               Atom::makeDouble(std::numeric_limits<double>::quiet_NaN()));
    number_class->initProperty(globalStrings().intern("POSITIVE_INFINITY"),
                               Atom::makeDouble(std::numeric_limits<double>::infinity()));
    number_class->initProperty(globalStrings().intern("NEGATIVE_INFINITY"),
                               Atom::makeDouble(-std::numeric_limits<double>::infinity()));
  }
}

}  // namespace reflash::avm2::native
