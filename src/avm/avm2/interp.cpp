#include "avm/avm2/interp.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <optional>
#include <string>

namespace reflash::avm2 {
namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

bool isString(Atom value) {
  return value.isObject() && value.asObject()->kind == GcKind::String;
}

bool isScriptObject(Atom value) {
  return value.isObject() && isScriptObjectKind(value.asObject()->kind);
}

ScriptObject* asScriptObject(Atom value) {
  return isScriptObject(value) ? static_cast<ScriptObject*>(value.asObject()) : nullptr;
}

std::string_view stringOf(Atom value) {
  if (!isString(value)) {
    return {};
  }
  return globalStrings().view(static_cast<const StringObject*>(value.asObject())->id);
}

std::string formatDouble(double value) {
  if (std::isnan(value)) {
    return "NaN";
  }
  if (std::isinf(value)) {
    return value < 0 ? "-Infinity" : "Infinity";
  }
  if (value == 0.0) {
    return "0";
  }
  char buffer[40];
  std::snprintf(buffer, sizeof(buffer), "%.15g", value);
  return buffer;
}

/// Keeps integral results as int atoms so `1 + 1` stays an int, like AVM2.
Atom numberAtom(double value) {
  if (std::isfinite(value) && std::trunc(value) == value && value >= -2147483648.0 &&
      value <= 2147483647.0) {
    return Atom::makeInt(static_cast<std::int32_t>(value));
  }
  return Atom::makeDouble(value);
}

Atom makeUnsigned(std::uint32_t value) {
  if (value <= 0x7FFFFFFFu) {
    return Atom::makeInt(static_cast<std::int32_t>(value));
  }
  return Atom::makeDouble(static_cast<double>(value));
}

std::int32_t wrapInt(std::int64_t value) {
  return static_cast<std::int32_t>(static_cast<std::uint32_t>(value));
}

bool strictEquals(Atom a, Atom b) {
  if (a.isNumber() && b.isNumber()) {
    return a.toNumber() == b.toNumber();
  }
  if (a.isBool() && b.isBool()) {
    return a.asBool() == b.asBool();
  }
  if (isString(a) && isString(b)) {
    return stringOf(a) == stringOf(b);
  }
  if (a.isNull() || b.isNull()) {
    return a.isNull() && b.isNull();
  }
  if (a.isUndefined() || b.isUndefined()) {
    return a.isUndefined() && b.isUndefined();
  }
  return a.bits() == b.bits();
}

bool looseEquals(Atom a, Atom b) {
  if (a.isNull() || a.isUndefined()) {
    return b.isNull() || b.isUndefined();
  }
  if (b.isNull() || b.isUndefined()) {
    return false;
  }
  if (a.isNumber() && b.isNumber()) {
    return a.toNumber() == b.toNumber();
  }
  if (isString(a) && isString(b)) {
    return stringOf(a) == stringOf(b);
  }
  if (isString(a) || isString(b)) {
    return a.toNumber() == b.toNumber();  // NaN compares false, as in AS3
  }
  return strictEquals(a, b);
}

std::optional<int> compareValues(Atom a, Atom b) {
  if (isString(a) && isString(b)) {
    const int result = stringOf(a).compare(stringOf(b));
    return result < 0 ? -1 : (result > 0 ? 1 : 0);
  }
  const double left = a.toNumber();
  const double right = b.toNumber();
  if (std::isnan(left) || std::isnan(right)) {
    return std::nullopt;
  }
  if (left < right) {
    return -1;
  }
  return left > right ? 1 : 0;
}

Atom typeofAtom(Atom value) {
  const char* name = "object";
  if (value.isUndefined()) {
    name = "undefined";
  } else if (value.isNull()) {
    name = "object";
  } else if (value.isBool()) {
    name = "boolean";
  } else if (value.isNumber()) {
    name = "number";
  } else if (isString(value)) {
    name = "string";
  } else if (value.isObject() &&
             (value.asObject()->kind == GcKind::Closure || value.asObject()->kind == GcKind::Class)) {
    name = "function";
  }
  return Atom::makeObject(defaultHeap().allocate<StringObject>(globalStrings().intern(name)));
}

Atom boolAtom(bool value) {
  return Atom::boolean(value);
}

}  // namespace

std::string atomToString(Atom value) {
  if (value.isInt()) {
    return std::to_string(value.asInt());
  }
  if (value.isDouble()) {
    return formatDouble(value.asDouble());
  }
  if (value.isBool()) {
    return value.asBool() ? "true" : "false";
  }
  if (value.isNull()) {
    return "null";
  }
  if (value.isUndefined()) {
    return "undefined";
  }
  if (isString(value)) {
    return std::string{stringOf(value)};
  }
  if (isScriptObject(value)) {
    const auto kind = value.asObject()->kind;
    if (kind == GcKind::Array) {
      const auto* array = static_cast<const ArrayObject*>(value.asObject());
      std::string joined;
      for (std::size_t i = 0; i < array->elements().size(); ++i) {
        if (i != 0) {
          joined.push_back(',');
        }
        if (!array->elements()[i].isNull() && !array->elements()[i].isUndefined()) {
          joined += atomToString(array->elements()[i]);
        }
      }
      return joined;
    }
    if (kind == GcKind::Closure) {
      return "[function]";
    }
    if (kind == GcKind::Class) {
      const auto name = static_cast<ClassObject*>(value.asObject())->className();
      return "[class " + std::string{globalStrings().view(name)} + "]";
    }
  }
  return "[object Object]";
}

bool atomStrictEquals(Atom a, Atom b) {
  return strictEquals(a, b);
}

// --- construction ----------------------------------------------------------

Vm::Vm(const swf::AbcFile& abc) : abc_(abc) {
  installGlobals();
  buildAbcClasses();
}

void Vm::installGlobals() {
  object_traits_ = traits_.make(globalStrings().intern("Object"), nullptr);
  object_traits_->setDynamic(true);

  object_prototype_ = defaultHeap().allocate<ScriptObject>(object_traits_);
  global_ = defaultHeap().allocate<ScriptObject>(object_traits_);
  global_->setPrototype(object_prototype_);

  function_traits_ = traits_.make(globalStrings().intern("Function"), object_traits_);

  // Object itself reuses object_traits_ so `new Object()` has no extra indirection.
  const auto object_name = globalStrings().intern("Object");
  Traits* class_traits = traits_.make(object_name, function_traits_);
  object_class_ = defaultHeap().allocate<ClassObject>(class_traits, object_name, object_traits_);
  object_class_->setInstancePrototype(object_prototype_);
  object_class_->setPrototype(object_prototype_);
  classes_[object_name] = object_class_;
  class_by_traits_[object_traits_] = object_class_;
  defineGlobal(object_name, Atom::makeObject(object_class_));

  installCoreNatives(*this);

  defineNative("trace", [](MethodEnv* env, int argc, Atom* argv) {
    std::string line;
    for (int i = 0; i < argc; ++i) {
      if (i != 0) {
        line.push_back(' ');
      }
      line += atomToString(argv[i]);
    }
    env->vm->emitTrace(line);
    return Atom::undefined();
  });
}

// --- globals / classes -----------------------------------------------------

void Vm::setTraceSink(std::function<void(std::string_view)> sink) {
  trace_sink_ = std::move(sink);
}

void Vm::emitTrace(std::string_view line) {
  trace_lines_.emplace_back(line);
  if (trace_sink_) {
    trace_sink_(trace_lines_.back());
  }
}

StringId Vm::nameOfMultiname(std::uint32_t multiname_index) const {
  return globalStrings().intern(abc_.multinameName(multiname_index));
}

Method* Vm::abcMethod(std::uint32_t method_index, std::uint32_t param_count,
                      std::uint32_t disp_id) {
  const auto found = abc_methods_.find(method_index);
  if (found != abc_methods_.end()) {
    return found->second;
  }
  const auto name = method_index < abc_.methods.size()
                        ? globalStrings().intern(abc_.stringAt(abc_.methods[method_index].name))
                        : StringId{kInvalidStringId};
  auto* method = methods_.makeAbc(name, method_index, param_count, disp_id);
  abc_methods_.emplace(method_index, method);
  return method;
}

Method* Vm::makeNativeMethod(std::string_view name, NativeFn fn, std::uint32_t param_count) {
  return methods_.makeNative(globalStrings().intern(name), fn, param_count);
}

Method* Vm::addNativeMethod(Traits* traits, std::string_view name, NativeFn fn,
                            std::uint32_t param_count) {
  if (traits == nullptr) {
    return nullptr;
  }
  const auto id = globalStrings().intern(name);
  auto* method = methods_.makeNative(id, fn, param_count);
  traits->addMethod(id, method);
  return method;
}

void Vm::addNativeAccessor(Traits* traits, std::string_view name, NativeFn getter,
                           NativeFn setter) {
  if (traits == nullptr) {
    return;
  }
  const auto id = globalStrings().intern(name);
  if (getter != nullptr) {
    traits->attachGetter(id, methods_.makeNative(id, getter));
  }
  if (setter != nullptr) {
    traits->attachSetter(id, methods_.makeNative(id, setter));
  }
}

void Vm::setCoreClass(StringId name, ClassObject* klass) {
  const auto text = globalStrings().view(name);
  if (text == "Array") {
    array_class_ = klass;
  } else if (text == "String") {
    string_class_ = klass;
  } else if (text == "Number") {
    number_class_ = klass;
  } else if (text == "int") {
    int_class_ = klass;
  } else if (text == "uint") {
    uint_class_ = klass;
  } else if (text == "Math") {
    math_class_ = klass;
  } else if (text == "Date") {
    date_class_ = klass;
  } else if (text == "Boolean") {
    boolean_class_ = klass;
  } else if (text == "Function") {
    function_class_ = klass;
    // Closures are Function instances, so they inherit call/apply.
    function_traits_ = klass->instanceTraits();
  } else if (text == "Object") {
    object_class_ = klass;
  }
}

ClassObject* Vm::findClass(StringId name) const {
  const auto found = classes_.find(name);
  return found != classes_.end() ? found->second : nullptr;
}

ClassObject* Vm::findClass(std::string_view name) const {
  return findClass(globalStrings().intern(name));
}

ClassObject* Vm::defineClass(std::string_view name, ClassObject* base) {
  const auto id = globalStrings().intern(name);
  if (const auto existing = classes_.find(id); existing != classes_.end()) {
    return existing->second;
  }

  Traits* base_instance = base != nullptr ? base->instanceTraits() : object_traits_;
  Traits* instance_traits = traits_.make(id, base_instance);
  instance_traits->setDynamic(true);

  Traits* class_traits = traits_.make(id, function_traits_);
  class_traits->setDynamic(true);  // static properties live in the dynamic map
  auto* klass = defaultHeap().allocate<ClassObject>(class_traits, id, instance_traits);
  auto* prototype = defaultHeap().allocate<ScriptObject>(instance_traits);
  prototype->setPrototype(base != nullptr ? base->instancePrototype() : object_prototype_);
  klass->setInstancePrototype(prototype);
  klass->setBaseClass(base);
  klass->setPrototype(function_class_ != nullptr && function_class_->instancePrototype() != nullptr
                          ? function_class_->instancePrototype()
                          : object_prototype_);

  classes_[id] = klass;
  class_by_traits_[instance_traits] = klass;
  defineGlobal(id, Atom::makeObject(klass));
  setCoreClass(id, klass);
  return klass;
}

void Vm::defineNative(std::string_view name, NativeFn fn) {
  defineGlobal(name, Atom::makeObject(makeClosure(makeNativeMethod(name, fn), Atom::undefined(), {})));
}

void Vm::defineGlobal(std::string_view name, Atom value) {
  defineGlobal(globalStrings().intern(name), value);
}

void Vm::defineGlobal(StringId name, Atom value) {
  if (global_ != nullptr) {
    global_->initProperty(name, value);
  }
}

// --- ABC classes -----------------------------------------------------------

Atom Vm::defaultSlotValue(const swf::TraitInfo& trait) {
  switch (trait.vkind) {
    case swf::ConstantKind::Int:
      return trait.vindex < abc_.integers.size() ? Atom::makeInt(abc_.integers[trait.vindex])
                                                 : Atom::undefined();
    case swf::ConstantKind::UInt:
      return trait.vindex < abc_.uintegers.size() ? makeUnsigned(abc_.uintegers[trait.vindex])
                                                  : Atom::undefined();
    case swf::ConstantKind::Double:
      return trait.vindex < abc_.doubles.size() ? makeNumber(abc_.doubles[trait.vindex])
                                                : Atom::undefined();
    case swf::ConstantKind::Utf8:
      return makeString(abc_.stringAt(trait.vindex));
    case swf::ConstantKind::True:
      return Atom::boolean(true);
    case swf::ConstantKind::False:
      return Atom::boolean(false);
    case swf::ConstantKind::Null:
      return Atom::null();
    case swf::ConstantKind::Undefined:
      return Atom::undefined();
    default:
      return Atom::undefined();
  }
}

void Vm::buildAbcClasses() {
  abc_classes_.assign(abc_.instances.size(), nullptr);

  for (std::size_t i = 0; i < abc_.instances.size(); ++i) {
    const auto& instance = abc_.instances[i];
    const auto name_text = abc_.multinameName(instance.name);
    const auto name =
        name_text.empty() ? globalStrings().intern("Class$" + std::to_string(i))
                          : globalStrings().intern(name_text);

    ClassObject* base = nullptr;
    const auto super_text = abc_.multinameName(instance.super_name);
    if (!super_text.empty()) {
      base = findClass(super_text);
    }
    abc_classes_[i] = defineClass(globalStrings().view(name), base);
  }

  for (std::size_t i = 0; i < abc_.instances.size(); ++i) {
    buildClassMembers(i);
  }
}

void Vm::buildClassMembers(std::size_t class_index) {
  const auto& instance = abc_.instances[class_index];
  ClassObject* klass = abc_classes_[class_index];
  if (klass == nullptr) {
    return;
  }
  Traits* itraits = klass->instanceTraits();
  // CONSTANT_ClassSealed: sealed classes reject new dynamic properties.
  const bool sealed = (instance.flags & 0x01) != 0;
  itraits->setSealed(sealed);
  itraits->setDynamic(!sealed);

  for (const auto& trait : instance.traits) {
    if (trait.kind == swf::TraitKind::Slot || trait.kind == swf::TraitKind::Const) {
      itraits->addSlot(nameOfMultiname(trait.name), defaultSlotValue(trait),
                       trait.kind == swf::TraitKind::Const);
    }
  }
  for (const auto& trait : instance.traits) {
    const auto name = nameOfMultiname(trait.name);
    switch (trait.kind) {
      case swf::TraitKind::Method: {
        const auto params = trait.method < abc_.methods.size()
                                ? static_cast<std::uint32_t>(abc_.methods[trait.method].param_types.size())
                                : 0u;
        itraits->addMethod(name, abcMethod(trait.method, params, trait.disp_id));
        break;
      }
      case swf::TraitKind::Getter:
        itraits->attachGetter(name, abcMethod(trait.method));
        break;
      case swf::TraitKind::Setter:
        itraits->attachSetter(name, abcMethod(trait.method));
        break;
      default:
        break;
    }
  }

  if (instance.iinit != 0) {
    const auto params =
        static_cast<std::uint32_t>(abc_.methods[instance.iinit].param_types.size());
    klass->setConstructor(abcMethod(instance.iinit, params));
  }

  if (class_index < abc_.classes.size()) {
    const auto& class_info = abc_.classes[class_index];
    if (class_info.cinit != 0) {
      klass->setClassInitializer(abcMethod(class_info.cinit));
    }
    Traits* ctraits = klass->traits();
    for (const auto& trait : class_info.traits) {
      const auto name = nameOfMultiname(trait.name);
      if (trait.kind == swf::TraitKind::Slot || trait.kind == swf::TraitKind::Const) {
        ctraits->addSlot(name, defaultSlotValue(trait), trait.kind == swf::TraitKind::Const);
      } else if (trait.kind == swf::TraitKind::Method) {
        ctraits->addMethod(name, abcMethod(trait.method));
      }
    }
  }
}

void Vm::runClassInitializer(ClassObject* klass) {
  if (klass == nullptr || klass->initialized) {
    return;
  }
  klass->initialized = true;
  runClassInitializer(klass->baseClass());
  if (Method* cinit = klass->classInitializer()) {
    (void)callMethod(cinit, Atom::undefined(), 0, nullptr);
  }
}

// --- allocation ------------------------------------------------------------

Atom Vm::makeString(std::string_view text) {
  return makeStringId(globalStrings().intern(text));
}

Atom Vm::makeStringId(StringId id) {
  return Atom::makeObject(defaultHeap().allocate<StringObject>(id));
}

Atom Vm::makeNumber(double value) {
  return numberAtom(value);
}

ScriptObject* Vm::allocateObject(ClassObject* klass) {
  Traits* traits = klass != nullptr ? klass->instanceTraits() : object_traits_;
  auto* object = defaultHeap().allocate<ScriptObject>(traits);
  object->setPrototype(klass != nullptr ? klass->instancePrototype() : object_prototype_);
  return object;
}

ArrayObject* Vm::allocateArray(std::size_t reserve) {
  auto* array = defaultHeap().allocate<ArrayObject>(
      array_class_ != nullptr ? array_class_->instanceTraits() : object_traits_);
  array->setPrototype(array_class_ != nullptr ? array_class_->instancePrototype()
                                              : object_prototype_);
  array->elements().reserve(reserve);
  return array;
}

MethodClosure* Vm::makeClosure(Method* method, Atom bound_this, const std::vector<Atom>& scope) {
  auto* closure = defaultHeap().allocate<MethodClosure>(function_traits_, method, bound_this);
  closure->scope = scope;
  closure->setPrototype(function_class_ != nullptr && function_class_->instancePrototype() != nullptr
                            ? function_class_->instancePrototype()
                            : object_prototype_);
  return closure;
}

MethodEnv Vm::makeEnv(Atom this_value) const {
  MethodEnv env;
  env.vm = const_cast<Vm*>(this);
  env.this_value = this_value;
  if (frame_ != nullptr) {
    env.scope = frame_->scopes;
  }
  return env;
}

// --- property access -------------------------------------------------------

ClassObject* Vm::primitiveClass(Atom value) const {
  if (isString(value)) {
    return string_class_;
  }
  if (value.isInt()) {
    return int_class_ != nullptr ? int_class_ : number_class_;
  }
  if (value.isDouble()) {
    return number_class_;
  }
  if (value.isBool()) {
    return boolean_class_;
  }
  return nullptr;
}

bool Vm::tryGetProperty(Atom receiver, StringId name, Atom& out) {
  if (isScriptObject(receiver)) {
    MethodEnv env = makeEnv(receiver);
    return asScriptObject(receiver)->tryGetProperty(&env, name, out);
  }
  if (receiver.isNull() || receiver.isUndefined()) {
    return false;
  }
  if (isString(receiver)) {
    if (globalStrings().view(name) == "length") {
      out = Atom::makeInt(static_cast<std::int32_t>(stringOf(receiver).size()));
      return true;
    }
    std::uint32_t index = 0;
    if (ArrayObject::indexOfName(name, index)) {
      const auto text = stringOf(receiver);
      out = index < text.size() ? makeString(text.substr(index, 1)) : Atom::undefined();
      return true;
    }
  }
  ClassObject* klass = primitiveClass(receiver);
  if (klass != nullptr && klass->instanceTraits() != nullptr) {
    if (Method* method = klass->instanceTraits()->findMethod(name)) {
      out = Atom::makeObject(makeClosure(method, receiver, {}));
      return true;
    }
  }
  return false;
}

Atom Vm::getProperty(Atom receiver, StringId name) {
  Atom value = Atom::undefined();
  (void)tryGetProperty(receiver, name, value);
  return value;
}

bool Vm::setProperty(Atom receiver, StringId name, Atom value) {
  if (isScriptObject(receiver)) {
    MethodEnv env = makeEnv(receiver);
    return asScriptObject(receiver)->trySetProperty(&env, name, value);
  }
  return false;
}

bool Vm::deleteProperty(Atom receiver, StringId name) {
  if (isScriptObject(receiver)) {
    return asScriptObject(receiver)->deleteProperty(name);
  }
  return false;
}

bool Vm::hasProperty(Atom receiver, StringId name) {
  if (isScriptObject(receiver)) {
    return asScriptObject(receiver)->hasProperty(name);
  }
  Atom ignored;
  return tryGetProperty(receiver, name, ignored);
}

Traits* Vm::traitsOf(Atom value) const {
  if (isScriptObject(value)) {
    return asScriptObject(value)->traits();
  }
  ClassObject* klass = primitiveClass(value);
  return klass != nullptr ? klass->instanceTraits() : nullptr;
}

// --- calls -----------------------------------------------------------------

Atom Vm::callMethod(Method* method, Atom this_value, int argc, Atom* argv) {
  if (method == nullptr) {
    throw VmError{"attempt to call a null method"};
  }
  if (method->kind == Method::Kind::Native) {
    if (method->native == nullptr) {
      throw VmError{"native method has no function"};
    }
    MethodEnv env = makeEnv(this_value);
    env.method = method;
    return method->native(&env, argc, argv);
  }

  const auto* body = abc_.bodyForMethod(method->abc_method);
  if (body == nullptr) {
    throw VmError{"method " + std::to_string(method->abc_method) + " has no body"};
  }
  const VerifiedMethod* verified = verifiedFor(*body);
  const auto scope = frame_ != nullptr ? frame_->scopes : std::vector<Atom>{};
  const auto result = executeFrame(*verified, this_value, argc, argv, scope);
  return result.value;
}

Atom Vm::callValue(Atom callee, Atom this_value, int argc, Atom* argv) {
  if (callee.isObject() && callee.asObject()->kind == GcKind::Closure) {
    auto* closure = static_cast<MethodClosure*>(callee.asObject());
    const Atom bound = closure->boundThis();
    return callMethod(closure->method(), bound.isUndefined() ? this_value : bound, argc, argv);
  }
  if (callee.isObject() && callee.asObject()->kind == GcKind::Class) {
    return constructValue(callee, argc, argv);
  }
  throw ThrownValue{makeString("TypeError: " + atomToString(callee) + " is not a function")};
}

Atom Vm::callProperty(Atom receiver, StringId name, std::span<const Atom> args) {
  Atom callee;
  if (!tryGetProperty(receiver, name, callee)) {
    throw ThrownValue{makeString("TypeError: property " + std::string{globalStrings().view(name)} +
                                 " is not a function")};
  }
  return callValue(callee, receiver, static_cast<int>(args.size()),
                   const_cast<Atom*>(args.data()));
}

Atom Vm::constructValue(Atom callee, int argc, Atom* argv) {
  if (!callee.isObject() || callee.asObject()->kind != GcKind::Class) {
    throw ThrownValue{makeString("TypeError: " + atomToString(callee) + " is not a class")};
  }
  auto* klass = static_cast<ClassObject*>(callee.asObject());
  runClassInitializer(klass);
  auto* instance = allocateObject(klass);
  if (Method* constructor = klass->constructor()) {
    (void)callMethod(constructor, Atom::makeObject(instance), argc, argv);
  }
  return Atom::makeObject(instance);
}

Atom Vm::findMethodForReceiver(Atom receiver, std::uint32_t disp_id) {
  if (isScriptObject(receiver)) {
    if (Traits* traits = asScriptObject(receiver)->traits()) {
      if (Method* method = traits->findMethodByDispId(disp_id)) {
        return Atom::makeObject(makeClosure(method, receiver, {}));
      }
    }
  }
  if (abc_.bodyForMethod(disp_id) != nullptr) {
    return Atom::makeObject(makeClosure(abcMethod(disp_id), receiver, {}));
  }
  return Atom::null();
}

bool Vm::isInstanceOf(Atom value, ClassObject* klass) const {
  if (klass == nullptr) {
    return false;
  }
  if (!isScriptObject(value)) {
    const auto* traits = traitsOf(value);
    for (const Traits* cursor = traits; cursor != nullptr; cursor = cursor->base()) {
      if (cursor == klass->instanceTraits()) {
        return true;
      }
    }
    return false;
  }
  for (const Traits* cursor = asScriptObject(value)->traits(); cursor != nullptr;
       cursor = cursor->base()) {
    if (cursor == klass->instanceTraits()) {
      return true;
    }
  }
  return false;
}

// --- execution -------------------------------------------------------------

const VerifiedMethod* Vm::verifiedFor(const swf::MethodBody& body) {
  const auto found = verified_cache_.find(&body);
  if (found != verified_cache_.end()) {
    return found->second.get();
  }
  swf::Diagnostic diagnostic;
  auto verified = verifyAndDecode(abc_, body, &diagnostic);
  if (!verified) {
    throw VmError{diagnostic.message + " (byte " + std::to_string(diagnostic.offset) + ")"};
  }
  auto owned = std::make_unique<VerifiedMethod>(std::move(*verified));
  const auto* raw = owned.get();
  verified_cache_.emplace(&body, std::move(owned));
  return raw;
}

Vm::FrameResult Vm::executeFrame(const VerifiedMethod& method, Atom this_value, int argc,
                                 Atom* argv, const std::vector<Atom>& scope) {
  if (method.body == nullptr || method.insns.empty()) {
    throw VmError{"empty instruction stream"};
  }

  Frame frame;
  frame.method = &method;
  frame.stack.reserve(static_cast<std::size_t>(method.body->max_stack) + 4);
  frame.locals.assign(method.local_count, Atom::undefined());
  frame.scopes = scope;

  Frame* const previous = frame_;
  frame_ = &frame;
  struct FrameGuard {
    Frame** slot;
    Frame* restore;
    ~FrameGuard() { *slot = restore; }
  } guard{&frame_, previous};

  if (method.local_count > 0) {
    frame.locals[0] = this_value;
  }
  for (int i = 0; i < argc; ++i) {
    const auto slot = static_cast<std::uint32_t>(i) + 1u;
    if (slot >= method.local_count) {
      break;
    }
    frame.locals[slot] = argv[i];
  }

  const auto& insns = method.insns;
  bool corrupted = false;

  const auto push = [&frame](Atom value) { frame.stack.push_back(value); };
  const auto pop = [&frame, &corrupted]() {
    if (frame.stack.empty()) {
      corrupted = true;
      return Atom::undefined();
    }
    const Atom value = frame.stack.back();
    frame.stack.pop_back();
    return value;
  };
  const auto unary = [&pop, &push](auto&& transform) { push(transform(pop())); };
  const auto binary = [&pop, &push](auto&& transform) {
    const Atom right = pop();
    const Atom left = pop();
    push(transform(left, right));
  };
  const auto loadLocal = [&frame, &corrupted](std::uint32_t index) {
    if (index >= frame.locals.size()) {
      corrupted = true;
      return Atom::undefined();
    }
    return frame.locals[index];
  };
  const auto storeLocal = [&frame, &corrupted](std::uint32_t index, Atom value) {
    if (index >= frame.locals.size()) {
      corrupted = true;
      return;
    }
    frame.locals[index] = value;
  };
  const auto staticName = [this](std::uint32_t multiname_index) {
    return globalStrings().intern(abc_.multinameName(multiname_index));
  };
  const auto internName = [](Atom key) {
    return globalStrings().intern(atomToString(key));
  };
  /// MultinameL/RTQNameL forms take the property name from the stack.
  const auto nameFromStack = [this](std::uint32_t multiname_index) {
    if (multiname_index >= abc_.multinames.size()) {
      return false;
    }
    switch (abc_.multinames[multiname_index].kind) {
      case swf::MultinameKind::MultinameL:
      case swf::MultinameKind::MultinameLA:
      case swf::MultinameKind::RTQNameL:
      case swf::MultinameKind::RTQNameLA:
        return true;
      default:
        return false;
    }
  };
  const auto popName = [&pop, &nameFromStack, &staticName, &internName](
                           std::uint32_t multiname_index) {
    if (!nameFromStack(multiname_index)) {
      return staticName(multiname_index);
    }
    return internName(pop());
  };

  const auto popArguments = [&pop](std::uint32_t count) {
    std::vector<Atom> args(count);
    for (std::uint32_t i = count; i > 0; --i) {
      args[i - 1] = pop();
    }
    return args;
  };

  std::uint32_t pc = 0;
  while (pc < insns.size()) {
    const std::uint32_t current = pc;
    const Insn& insn = insns[current];
    ++pc;

    try {
      switch (static_cast<Op>(insn.op)) {
        case Op::Nop:
          break;

        case Op::Kill:
          storeLocal(insn.operand, Atom::undefined());
          break;

        case Op::PushNull:
          push(Atom::null());
          break;
        case Op::PushUndefined:
          push(Atom::undefined());
          break;
        case Op::PushTrue:
          push(Atom::boolean(true));
          break;
        case Op::PushFalse:
          push(Atom::boolean(false));
          break;
        case Op::PushNaN:
          push(Atom::makeDouble(kNaN));
          break;
        case Op::PushImm:
          push(insn.aux == 1 ? makeUnsigned(insn.operand)
                             : Atom::makeInt(static_cast<std::int32_t>(insn.operand)));
          break;
        case Op::PushString:
          push(makeString(abc_.stringAt(insn.operand)));
          break;
        case Op::PushDouble:
          if (insn.operand >= abc_.doubles.size()) {
            throw VmError{"pushdouble index out of range"};
          }
          push(makeNumber(abc_.doubles[insn.operand]));
          break;

        case Op::Pop:
          (void)pop();
          break;
        case Op::Dup: {
          const Atom value = pop();
          push(value);
          push(value);
          break;
        }
        case Op::Swap: {
          const Atom top = pop();
          const Atom below = pop();
          push(top);
          push(below);
          break;
        }

        case Op::GetLocal:
          push(loadLocal(insn.operand));
          break;
        case Op::SetLocal:
          storeLocal(insn.operand, pop());
          break;
        case Op::GetLocal0:
        case Op::GetLocal1:
        case Op::GetLocal2:
        case Op::GetLocal3:
          push(loadLocal(static_cast<std::uint32_t>(implicitLocalIndex(insn.op))));
          break;
        case Op::SetLocal0:
        case Op::SetLocal1:
        case Op::SetLocal2:
        case Op::SetLocal3:
          storeLocal(static_cast<std::uint32_t>(implicitLocalIndex(insn.op)), pop());
          break;

        case Op::InclocalI:
        case Op::DeclocalI: {
          const auto index = insn.operand;
          const auto value = loadLocal(index);
          const int delta = insn.op == toRaw(Op::InclocalI) ? 1 : -1;
          storeLocal(index, Atom::makeInt(wrapInt(static_cast<std::int64_t>(value.toInt32()) + delta)));
          break;
        }
        case Op::Inclocal:
        case Op::Declocal: {
          const auto index = insn.operand;
          const auto value = loadLocal(index);
          const double delta = insn.op == toRaw(Op::Inclocal) ? 1.0 : -1.0;
          storeLocal(index, numberAtom(value.toNumber() + delta));
          break;
        }

        case Op::Increment:
        case Op::Decrement:
          unary([&insn](Atom value) {
            return numberAtom(value.toNumber() + (insn.op == toRaw(Op::Increment) ? 1.0 : -1.0));
          });
          break;
        case Op::IncrementI:
        case Op::DecrementI:
          unary([&insn](Atom value) {
            return Atom::makeInt(wrapInt(static_cast<std::int64_t>(value.toInt32()) +
                                         (insn.op == toRaw(Op::IncrementI) ? 1 : -1)));
          });
          break;

        case Op::Negate:
          unary([](Atom value) { return numberAtom(-value.toNumber()); });
          break;
        case Op::NegateI:
          unary([](Atom value) {
            return Atom::makeInt(wrapInt(-static_cast<std::int64_t>(value.toInt32())));
          });
          break;
        case Op::Not:
          unary([](Atom value) { return boolAtom(!value.toBoolean()); });
          break;
        case Op::BitNot:
          unary([](Atom value) { return Atom::makeInt(~value.toInt32()); });
          break;
        case Op::Typeof:
          unary([](Atom value) { return typeofAtom(value); });
          break;

        case Op::Add:
          binary([this](Atom left, Atom right) -> Atom {
            if (isString(left) || isString(right)) {
              const auto text = atomToString(left) + atomToString(right);
              return makeString(text);
            }
            if (left.isInt() && right.isInt()) {
              const auto sum = static_cast<std::int64_t>(left.asInt()) + right.asInt();
              if (sum >= -2147483648LL && sum <= 2147483647LL) {
                return Atom::makeInt(static_cast<std::int32_t>(sum));
              }
              return Atom::makeDouble(static_cast<double>(sum));
            }
            return numberAtom(left.toNumber() + right.toNumber());
          });
          break;
        case Op::Subtract:
          binary([](Atom l, Atom r) { return numberAtom(l.toNumber() - r.toNumber()); });
          break;
        case Op::Multiply:
          binary([](Atom l, Atom r) { return numberAtom(l.toNumber() * r.toNumber()); });
          break;
        case Op::Divide:
          binary([](Atom l, Atom r) { return Atom::makeDouble(l.toNumber() / r.toNumber()); });
          break;
        case Op::Modulo:
          binary([](Atom l, Atom r) { return numberAtom(std::fmod(l.toNumber(), r.toNumber())); });
          break;
        case Op::AddI:
          binary([](Atom l, Atom r) {
            return Atom::makeInt(wrapInt(static_cast<std::int64_t>(l.toInt32()) + r.toInt32()));
          });
          break;
        case Op::SubtractI:
          binary([](Atom l, Atom r) {
            return Atom::makeInt(wrapInt(static_cast<std::int64_t>(l.toInt32()) - r.toInt32()));
          });
          break;
        case Op::MultiplyI:
          binary([](Atom l, Atom r) {
            return Atom::makeInt(wrapInt(static_cast<std::int64_t>(l.toInt32()) * r.toInt32()));
          });
          break;
        case Op::LShift:
          binary([](Atom l, Atom r) {
            return Atom::makeInt(static_cast<std::int32_t>(
                static_cast<std::uint32_t>(l.toInt32()) << (static_cast<std::uint32_t>(r.toInt32()) & 31u)));
          });
          break;
        case Op::RShift:
          binary([](Atom l, Atom r) {
            return Atom::makeInt(l.toInt32() >> (static_cast<std::uint32_t>(r.toInt32()) & 31u));
          });
          break;
        case Op::URShift:
          binary([](Atom l, Atom r) {
            const auto shifted = static_cast<std::uint32_t>(l.toInt32()) >>
                                 (static_cast<std::uint32_t>(r.toInt32()) & 31u);
            return makeUnsigned(shifted);
          });
          break;
        case Op::BitAnd:
          binary([](Atom l, Atom r) { return Atom::makeInt(l.toInt32() & r.toInt32()); });
          break;
        case Op::BitOr:
          binary([](Atom l, Atom r) { return Atom::makeInt(l.toInt32() | r.toInt32()); });
          break;
        case Op::BitXor:
          binary([](Atom l, Atom r) { return Atom::makeInt(l.toInt32() ^ r.toInt32()); });
          break;

        case Op::Equals:
          binary([](Atom l, Atom r) { return boolAtom(looseEquals(l, r)); });
          break;
        case Op::StrictEquals:
          binary([](Atom l, Atom r) { return boolAtom(strictEquals(l, r)); });
          break;
        case Op::LessThan:
          binary([](Atom l, Atom r) {
            const auto order = compareValues(l, r);
            return boolAtom(order && *order < 0);
          });
          break;
        case Op::LessEquals:
          binary([](Atom l, Atom r) {
            const auto order = compareValues(l, r);
            return boolAtom(order && *order <= 0);
          });
          break;
        case Op::GreaterThan:
          binary([](Atom l, Atom r) {
            const auto order = compareValues(l, r);
            return boolAtom(order && *order > 0);
          });
          break;
        case Op::GreaterEquals:
          binary([](Atom l, Atom r) {
            const auto order = compareValues(l, r);
            return boolAtom(order && *order >= 0);
          });
          break;

        case Op::ConvertS:
        case Op::CoerceS:
          unary([this](Atom value) { return makeString(atomToString(value)); });
          break;
        case Op::ConvertI:
        case Op::ConvertU:
          unary([](Atom value) { return Atom::makeInt(value.toInt32()); });
          break;
        case Op::ConvertD:
          unary([](Atom value) { return Atom::makeDouble(value.toNumber()); });
          break;
        case Op::ConvertB:
          unary([](Atom value) { return boolAtom(value.toBoolean()); });
          break;
        case Op::ConvertO:
        case Op::Coerce:
        case Op::CoerceO:
          break;

        case Op::Jump:
          pc = insn.operand;
          break;
        case Op::IfTrue:
          if (pop().toBoolean()) {
            pc = insn.operand;
          }
          break;
        case Op::IfFalse:
          if (!pop().toBoolean()) {
            pc = insn.operand;
          }
          break;
        case Op::IfEq:
        case Op::IfNe:
        case Op::IfStrictEq:
        case Op::IfStrictNe:
        case Op::IfLt:
        case Op::IfLe:
        case Op::IfGt:
        case Op::IfGe: {
          const Atom right = pop();
          const Atom left = pop();
          bool taken = false;
          switch (static_cast<Op>(insn.op)) {
            case Op::IfEq:
              taken = looseEquals(left, right);
              break;
            case Op::IfNe:
              taken = !looseEquals(left, right);
              break;
            case Op::IfStrictEq:
              taken = strictEquals(left, right);
              break;
            case Op::IfStrictNe:
              taken = !strictEquals(left, right);
              break;
            default: {
              const int relation = compareValues(left, right).value_or(2);
              switch (static_cast<Op>(insn.op)) {
                case Op::IfLt:
                  taken = relation == -1;
                  break;
                case Op::IfLe:
                  taken = relation == -1 || relation == 0;
                  break;
                case Op::IfGt:
                  taken = relation == 1;
                  break;
                default:
                  taken = relation == 1 || relation == 0;
                  break;
              }
              break;
            }
          }
          if (taken) {
            pc = insn.operand;
          }
          break;
        }
        case Op::IfNlt:
        case Op::IfNle:
        case Op::IfNgt:
        case Op::IfNge: {
          const Atom right = pop();
          const Atom left = pop();
          const int relation = compareValues(left, right).value_or(2);
          bool taken = false;
          switch (static_cast<Op>(insn.op)) {
            case Op::IfNlt:
              taken = relation != -1;
              break;
            case Op::IfNle:
              taken = relation != -1 && relation != 0;
              break;
            case Op::IfNgt:
              taken = relation != 1;
              break;
            default:
              taken = relation != 1 && relation != 0;
              break;
          }
          if (taken) {
            pc = insn.operand;
          }
          break;
        }

        case Op::LookupSwitch: {
          const std::int32_t selector = pop().toInt32();
          const auto base = insn.operand;
          std::uint32_t which = 0;  // entry 0 is the default case
          if (selector >= 0 && static_cast<std::uint32_t>(selector) < insn.aux) {
            which = static_cast<std::uint32_t>(selector) + 1;
          }
          if (base + which >= method.switch_targets.size()) {
            throw VmError{"lookupswitch: case table out of range"};
          }
          pc = method.switch_targets[base + which];
          break;
        }

        case Op::ReturnVoid:
          return FrameResult{false, Atom::undefined()};
        case Op::ReturnValue:
          return FrameResult{true, pop()};
        case Op::Throw:
          throw ThrownValue{pop()};

        case Op::PushScope:
          frame.scopes.push_back(pop());
          break;
        case Op::PopScope:
          if (!frame.scopes.empty()) {
            frame.scopes.pop_back();
          }
          break;
        case Op::PushWith:
          (void)pop();
          break;
        case Op::GetScopeObject:
          push(insn.operand < frame.scopes.size() ? frame.scopes[insn.operand] : Atom::undefined());
          break;
        case Op::GetOuterScope:
          push(insn.operand < frame.scopes.size() ? frame.scopes[insn.operand] : Atom::undefined());
          break;
        case Op::GetGlobalScope:
          push(Atom::makeObject(global_));
          break;
        case Op::PushNamespace:
          push(Atom::makeObject(global_));
          break;

        case Op::FindPropStrict:
        case Op::FindProperty:
          push(findPropertyObject(nameOfMultiname(insn.operand),
                                  insn.op == toRaw(Op::FindPropStrict)));
          break;
        case Op::GetLex: {
          const auto name = nameOfMultiname(insn.operand);
          const Atom target = findPropertyObject(name, true);
          push(getProperty(target, name));
          break;
        }

        case Op::GetProperty: {
          // Stack is [object] or, for MultinameL, [object, name].
          const auto name = popName(insn.operand);
          const Atom object = pop();
          push(getProperty(object, name));
          break;
        }
        case Op::SetProperty: {
          const Atom value = pop();
          const auto name = popName(insn.operand);
          const Atom object = pop();
          if (!setProperty(object, name, value)) {
            throw ThrownValue{makeString("TypeError: cannot set property")};
          }
          break;
        }
        case Op::InitProperty: {
          const Atom value = pop();
          const auto name = popName(insn.operand);
          const Atom object = pop();
          ScriptObject* target = asScriptObject(object);
          if (target == nullptr) {
            throw ThrownValue{makeString("TypeError: initproperty on a non-object")};
          }
          (void)target->initProperty(name, value);
          break;
        }
        case Op::DeleteProperty: {
          const auto name = popName(insn.operand);
          const Atom object = pop();
          push(boolAtom(deleteProperty(object, name)));
          break;
        }

        case Op::GetSlot: {
          const Atom object = pop();
          ScriptObject* target = asScriptObject(object);
          if (target == nullptr) {
            throw ThrownValue{makeString("TypeError: getslot on a non-object")};
          }
          push(target->slotValue(insn.operand));
          break;
        }
        case Op::SetSlot: {
          const Atom value = pop();
          const Atom object = pop();
          ScriptObject* target = asScriptObject(object);
          if (target == nullptr) {
            throw ThrownValue{makeString("TypeError: setslot on a non-object")};
          }
          target->setSlotValue(insn.operand, value);
          break;
        }

        case Op::NewObject: {
          auto* object = allocateObject(nullptr);
          for (std::uint32_t i = 0; i < insn.aux; ++i) {
            const Atom value = pop();
            const Atom key = pop();
            object->initProperty(globalStrings().intern(atomToString(key)), value);
          }
          push(Atom::makeObject(object));
          break;
        }
        case Op::NewArray: {
          auto* array = allocateArray(insn.aux);
          auto& elements = array->elements();
          elements.resize(insn.aux);
          for (std::uint32_t i = insn.aux; i > 0; --i) {
            elements[i - 1] = pop();
          }
          push(Atom::makeObject(array));
          break;
        }
        case Op::NewFunction: {
          const auto params = insn.operand < abc_.methods.size()
                                  ? static_cast<std::uint32_t>(abc_.methods[insn.operand].param_types.size())
                                  : 0u;
          push(Atom::makeObject(
              makeClosure(abcMethod(insn.operand, params), Atom::undefined(), frame.scopes)));
          break;
        }
        case Op::NewClass: {
          (void)pop();  // basetype: abcFile class hierarchy already fixed it
          if (insn.operand >= abc_classes_.size()) {
            throw VmError{"newclass index out of range"};
          }
          ClassObject* klass = abc_classes_[insn.operand];
          runClassInitializer(klass);
          push(Atom::makeObject(klass));
          break;
        }

        case Op::Construct: {
          auto args = popArguments(insn.aux);
          const Atom callee = pop();
          push(constructValue(callee, static_cast<int>(args.size()), args.data()));
          break;
        }
        case Op::ConstructProp: {
          auto args = popArguments(insn.aux);
          const Atom receiver = pop();
          const Atom klass = getProperty(receiver, nameOfMultiname(insn.operand));
          push(constructValue(klass, static_cast<int>(args.size()), args.data()));
          break;
        }
        case Op::ConstructSuper: {
          auto args = popArguments(insn.aux);
          const Atom object = pop();
          ScriptObject* self = asScriptObject(object);
          ClassObject* klass = self != nullptr && self->traits() != nullptr
                                   ? class_by_traits_[self->traits()]
                                   : nullptr;
          ClassObject* base = klass != nullptr ? klass->baseClass() : nullptr;
          if (base != nullptr && base->constructor() != nullptr) {
            (void)callMethod(base->constructor(), object, static_cast<int>(args.size()),
                             args.data());
          }
          break;
        }

        case Op::Call: {
          auto args = popArguments(insn.aux);
          const Atom callee = pop();
          push(callValue(callee, Atom::undefined(), static_cast<int>(args.size()), args.data()));
          break;
        }
        case Op::CallProperty:
        case Op::CallPropVoid: {
          auto args = popArguments(insn.aux);
          const auto name = popName(insn.operand);
          const Atom receiver = pop();
          const auto result = callProperty(receiver, name, args);
          if (insn.op == toRaw(Op::CallProperty)) {
            push(result);
          }
          break;
        }
        case Op::CallMethod: {
          auto args = popArguments(insn.aux);
          const Atom receiver = pop();
          const Atom callee = findMethodForReceiver(receiver, insn.operand);
          push(callValue(callee, receiver, static_cast<int>(args.size()), args.data()));
          break;
        }
        case Op::CallSuper:
        case Op::CallSuperVoid: {
          auto args = popArguments(insn.aux);
          const Atom receiver = pop();
          const auto name = nameOfMultiname(insn.operand);
          ScriptObject* self = asScriptObject(receiver);
          ClassObject* klass = self != nullptr && self->traits() != nullptr
                                   ? class_by_traits_[self->traits()]
                                   : nullptr;
          ClassObject* base = klass != nullptr ? klass->baseClass() : nullptr;
          Method* method =
              base != nullptr && base->instanceTraits() != nullptr
                  ? base->instanceTraits()->findMethod(name)
                  : nullptr;
          if (method == nullptr) {
            throw ThrownValue{makeString("TypeError: super method " +
                                         std::string{globalStrings().view(name)} + " not found")};
          }
          const Atom result = callMethod(method, receiver, static_cast<int>(args.size()),
                                         args.data());
          if (insn.op == toRaw(Op::CallSuper)) {
            push(result);
          }
          break;
        }

        case Op::AsType:
        case Op::IsType: {
          const Atom value = pop();
          ClassObject* klass = findClass(nameOfMultiname(insn.operand));
          const bool matches = klass != nullptr && isInstanceOf(value, klass);
          if (insn.op == toRaw(Op::IsType)) {
            push(boolAtom(matches));
          } else {
            push(matches ? value : Atom::null());
          }
          break;
        }
        case Op::InstanceOf: {
          const Atom type = pop();
          const Atom value = pop();
          ClassObject* klass = type.isObject() && type.asObject()->kind == GcKind::Class
                                   ? static_cast<ClassObject*>(type.asObject())
                                   : nullptr;
          push(boolAtom(klass != nullptr && isInstanceOf(value, klass)));
          break;
        }

        case Op::HasNext2: {
          const auto object_reg = insn.operand;
          const auto index_reg = static_cast<std::uint32_t>(insn.aux);
          const Atom object = loadLocal(object_reg);
          std::uint32_t index = static_cast<std::uint32_t>(std::max<std::int32_t>(
              0, loadLocal(index_reg).toInt32()));
          ScriptObject* cursor = asScriptObject(object);
          bool found = false;
          while (cursor != nullptr) {
            const auto keys = cursor->ownKeys();
            if (index < keys.size()) {
              ++index;
              found = true;
              break;
            }
            cursor = cursor->prototype();
            index = 0;
          }
          if (found) {
            storeLocal(object_reg, Atom::makeObject(cursor));
            storeLocal(index_reg, Atom::makeInt(static_cast<std::int32_t>(index)));
            push(Atom::boolean(true));
          } else {
            storeLocal(object_reg, Atom::null());
            storeLocal(index_reg, Atom::makeInt(0));
            push(Atom::boolean(false));
          }
          break;
        }
        case Op::NextName:
        case Op::NextValue: {
          const Atom index_atom = pop();
          const Atom object_atom = pop();
          ScriptObject* object = asScriptObject(object_atom);
          const auto index = static_cast<std::uint32_t>(std::max<std::int32_t>(0, index_atom.toInt32()));
          if (object == nullptr || index == 0) {
            push(Atom::null());
            break;
          }
          const auto keys = object->ownKeys();
          if (index > keys.size()) {
            push(Atom::null());
            break;
          }
          if (insn.op == toRaw(Op::NextName)) {
            push(makeStringId(keys[index - 1]));
          } else {
            push(getProperty(object_atom, keys[index - 1]));
          }
          break;
        }

        default:
          throw VmError{"unsupported opcode " + std::string{opName(insn.op)}};
      }
    } catch (const ThrownValue& thrown) {
      bool handled = false;
      for (const auto& handler : method.exceptions) {
        if (current < handler.from || current >= handler.to) {
          continue;
        }
        const auto depth = handler.target < method.entry_depth.size()
                               ? method.entry_depth[handler.target]
                               : 1u;
        if (depth == kInvalidInsn) {
          continue;
        }
        frame.stack.resize(depth > 0 ? depth - 1 : 0);
        frame.stack.push_back(thrown.value);
        pc = handler.target;
        handled = true;
        break;
      }
      if (!handled) {
        throw;
      }
    }

    if (corrupted) {
      throw VmError{"internal error: operand stack underflow at instruction " +
                    std::to_string(current)};
    }
  }

  return FrameResult{false, Atom::undefined()};
}

Atom Vm::findPropertyObject(StringId name, bool strict) {
  if (frame_ != nullptr) {
    for (auto it = frame_->scopes.rbegin(); it != frame_->scopes.rend(); ++it) {
      if (hasProperty(*it, name)) {
        return *it;
      }
    }
  }
  const Atom global = Atom::makeObject(global_);
  if (hasProperty(global, name)) {
    return global;
  }
  if (strict) {
    throw ThrownValue{makeString("ReferenceError: " + std::string{globalStrings().view(name)} +
                                 " is not defined")};
  }
  return Atom::null();
}

// --- entry points ----------------------------------------------------------

RunResult Vm::runVerified(const VerifiedMethod& method) {
  try {
    const auto result = executeFrame(method, Atom::undefined(), 0, nullptr, {});
    RunResult out;
    out.status = result.returned ? RunStatus::Returned : RunStatus::Void;
    out.value = result.value;
    return out;
  } catch (const ThrownValue& thrown) {
    RunResult out;
    out.status = RunStatus::Threw;
    out.value = thrown.value;
    out.message = atomToString(thrown.value);
    return out;
  } catch (const VmError& error) {
    RunResult out;
    out.status = RunStatus::Failed;
    out.message = error.message;
    return out;
  } catch (const std::exception& error) {
    RunResult out;
    out.status = RunStatus::Failed;
    out.message = std::string{"internal error: "} + error.what();
    return out;
  }
}

RunResult Vm::runBody(const swf::MethodBody& body) {
  try {
    return runVerified(*verifiedFor(body));
  } catch (const VmError& error) {
    RunResult out;
    out.status = RunStatus::Failed;
    out.message = error.message;
    return out;
  }
}

RunResult Vm::runScript(std::size_t script_index) {
  if (script_index >= abc_.scripts.size()) {
    return RunResult{RunStatus::Failed, Atom::undefined(), "script index out of range"};
  }
  const auto init = abc_.scripts[script_index].init;
  if (const auto* body = abc_.bodyForMethod(init)) {
    return runBody(*body);
  }
  return RunResult{RunStatus::Failed, Atom::undefined(),
                   "script " + std::to_string(script_index) + " has no method body"};
}

RunResult Vm::runMethod(std::uint32_t method_index) {
  if (const auto* body = abc_.bodyForMethod(method_index)) {
    return runBody(*body);
  }
  return RunResult{RunStatus::Failed, Atom::undefined(),
                   "method " + std::to_string(method_index) + " has no body"};
}

void Vm::addRootProvider(std::function<void(std::vector<std::uintptr_t>&)> provider) {
  if (provider) {
    root_providers_.push_back(std::move(provider));
  }
}

std::size_t Vm::collectGarbage() {
  std::vector<std::uintptr_t> roots;
  const auto add = [&roots](const std::vector<Atom>& atoms) {
    for (const auto& atom : atoms) {
      roots.push_back(atom.bits());
    }
  };
  if (frame_ != nullptr) {
    add(frame_->stack);
    add(frame_->locals);
    add(frame_->scopes);
  }
  if (global_ != nullptr) {
    roots.push_back(Atom::makeObject(global_).bits());
  }
  if (object_prototype_ != nullptr) {
    roots.push_back(Atom::makeObject(object_prototype_).bits());
  }
  for (const auto& entry : classes_) {
    roots.push_back(Atom::makeObject(entry.second).bits());
  }
  for (auto& provider : root_providers_) {
    provider(roots);
  }
  return defaultHeap().collect(roots);
}

}  // namespace reflash::avm2
