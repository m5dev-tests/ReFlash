#include "core/scriptobject.h"

#include <string>

#include "avm/avm2/interp.h"

namespace reflash::avm2 {
namespace {

/// Parses a decimal, non-negative integer name ("0", "12"); no sign, no spaces.
bool parseIndex(std::string_view text, std::uint32_t& out) {
  if (text.empty() || text.size() > 10) {
    return false;
  }
  std::uint64_t value = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') {
      return false;
    }
    value = value * 10 + static_cast<std::uint64_t>(c - '0');
  }
  if (value > 0xFFFFFFFFull) {
    return false;
  }
  out = static_cast<std::uint32_t>(value);
  return true;
}

}  // namespace

ScriptObject::ScriptObject(Traits* traits, GcKind kind) : GCObject(kind), traits_(traits) {
  if (traits_ != nullptr) {
    const auto count = traits_->totalSlots();
    slots.assign(count, Atom::undefined());
    for (std::uint32_t i = 0; i < count; ++i) {
      const auto* slot = traits_->slotAt(i);
      if (slot != nullptr) {
        slots[i] = slot->value;
      }
    }
  }
}

Atom ScriptObject::slotValue(std::uint32_t index) const {
  return index < slots.size() ? slots[index] : Atom::undefined();
}

void ScriptObject::setSlotValue(std::uint32_t index, Atom value) {
  if (index < slots.size()) {
    slots[index] = value;
  }
}

bool ScriptObject::tryGetOwnProperty(MethodEnv* env, StringId name, Atom& out) {
  if (traits_ != nullptr) {
    if (const auto* slot = traits_->findSlot(name)) {
      if (slot->getter != nullptr) {
        if (env == nullptr || env->vm == nullptr) {
          return false;
        }
        out = env->vm->callMethod(slot->getter, env->this_value, 0, nullptr);
        return true;
      }
      for (std::uint32_t i = 0; i < traits_->totalSlots(); ++i) {
        const auto* candidate = traits_->slotAt(i);
        if (candidate != nullptr && candidate->name == name) {
          out = slotValue(i);
          return true;
        }
      }
      out = Atom::undefined();
      return true;
    }
    if (Method* method = traits_->findMethod(name)) {
      if (env == nullptr || env->vm == nullptr) {
        return false;
      }
      out = Atom::makeObject(env->vm->makeClosure(method, env->this_value, env->scope));
      return true;
    }
  }
  const auto found = dynamic.find(name);
  if (found != dynamic.end()) {
    out = found->second;
    return true;
  }
  return false;
}

bool ScriptObject::tryGetProperty(MethodEnv* env, StringId name, Atom& out) {
  if (tryGetOwnProperty(env, name, out)) {
    return true;
  }
  return prototype_ != nullptr && prototype_->tryGetProperty(env, name, out);
}

bool ScriptObject::trySetProperty(MethodEnv* env, StringId name, Atom value) {
  if (traits_ != nullptr) {
    // Derived slots shadow inherited ones, and they sit at higher absolute
    // indices, so walk backwards to find the most specific match first.
    for (std::uint32_t i = traits_->totalSlots(); i-- > 0;) {
      const auto* slot = traits_->slotAt(i);
      if (slot == nullptr || slot->name != name) {
        continue;
      }
      if (slot->setter != nullptr) {
        if (env == nullptr || env->vm == nullptr) {
          return false;
        }
        Atom argv[1] = {value};
        (void)env->vm->callMethod(slot->setter, env->this_value, 1, argv);
        return true;
      }
      if (slot->is_const) {
        return false;
      }
      setSlotValue(i, value);
      return true;
    }
  }

  const bool dynamic_allowed = traits_ == nullptr || traits_->isDynamic();
  if (dynamic_allowed) {
    dynamic[name] = value;
    return true;
  }
  return prototype_ != nullptr && prototype_->trySetProperty(env, name, value);
}

bool ScriptObject::initProperty(StringId name, Atom value) {
  if (traits_ != nullptr) {
    for (std::uint32_t i = traits_->totalSlots(); i-- > 0;) {
      const auto* slot = traits_->slotAt(i);
      if (slot != nullptr && slot->name == name) {
        setSlotValue(i, value);
        return true;
      }
    }
  }
  const bool dynamic_allowed = traits_ == nullptr || traits_->isDynamic();
  if (!dynamic_allowed) {
    return false;
  }
  dynamic[name] = value;
  return true;
}

bool ScriptObject::deleteProperty(StringId name) {
  if (traits_ != nullptr && traits_->isSealed() && traits_->findSlot(name) != nullptr) {
    return false;
  }
  dynamic.erase(name);
  return true;
}

bool ScriptObject::hasOwnProperty(StringId name) const {
  if (traits_ != nullptr &&
      (traits_->findSlot(name) != nullptr || traits_->findMethod(name) != nullptr)) {
    return true;
  }
  return dynamic.find(name) != dynamic.end();
}

bool ScriptObject::hasProperty(StringId name) const {
  if (hasOwnProperty(name)) {
    return true;
  }
  return prototype_ != nullptr && prototype_->hasProperty(name);
}

std::vector<StringId> ScriptObject::ownKeys() const {
  std::vector<StringId> keys;
  if (traits_ != nullptr) {
    for (std::uint32_t i = 0; i < traits_->totalSlots(); ++i) {
      const auto* slot = traits_->slotAt(i);
      // Accessors (length, ...) are not enumerable own keys.
      if (slot != nullptr && slot->name != kInvalidStringId && slot->getter == nullptr) {
        keys.push_back(slot->name);
      }
    }
  }
  keys.reserve(keys.size() + dynamic.size());
  for (const auto& entry : dynamic) {
    keys.push_back(entry.first);
  }
  return keys;
}

bool ScriptObject::valueAt(MethodEnv* env, std::uint32_t index, Atom& out) {
  const auto keys = ownKeys();
  if (index == 0 || index > keys.size()) {
    return false;
  }
  return tryGetOwnProperty(env, keys[index - 1], out);
}

Atom ScriptObject::getProperty(MethodEnv* env, StringId name) {
  Atom value = Atom::undefined();
  (void)tryGetProperty(env, name, value);
  return value;
}

void ScriptObject::setProperty(MethodEnv* env, StringId name, Atom value) {
  (void)trySetProperty(env, name, value);
}

void ScriptObject::traceChildren(std::vector<GCObject*>& out) const {
  for (const auto& value : slots) {
    if (value.isObject()) {
      out.push_back(value.asObject());
    }
  }
  for (const auto& value : scope) {
    if (value.isObject()) {
      out.push_back(value.asObject());
    }
  }
  for (const auto& entry : dynamic) {
    if (entry.second.isObject()) {
      out.push_back(entry.second.asObject());
    }
  }
  if (prototype_ != nullptr) {
    out.push_back(prototype_);
  }
}

ArrayObject::ArrayObject(Traits* traits) : ScriptObject(traits, GcKind::Array) {}

bool ArrayObject::indexOfName(StringId name, std::uint32_t& index) {
  return parseIndex(globalStrings().view(name), index);
}

bool ArrayObject::tryGetProperty(MethodEnv* env, StringId name, Atom& out) {
  std::uint32_t index = 0;
  if (indexOfName(name, index)) {
    out = index < elements_.size() ? elements_[index] : Atom::undefined();
    return true;
  }
  if (globalStrings().view(name) == "length") {
    out = Atom::makeInt(static_cast<std::int32_t>(elements_.size()));
    return true;
  }
  return ScriptObject::tryGetProperty(env, name, out);
}

bool ArrayObject::trySetProperty(MethodEnv* env, StringId name, Atom value) {
  std::uint32_t index = 0;
  if (indexOfName(name, index)) {
    if (index >= elements_.size()) {
      if (index > (1u << 24)) {
        return false;  // refuse absurd sparse widening
      }
      elements_.resize(index + 1, Atom::undefined());
    }
    elements_[index] = value;
    return true;
  }
  if (globalStrings().view(name) == "length") {
    const auto new_length = static_cast<std::uint32_t>(value.toInt32());
    if (new_length > (1u << 24)) {
      return false;
    }
    elements_.resize(new_length, Atom::undefined());
    return true;
  }
  return ScriptObject::trySetProperty(env, name, value);
}

bool ArrayObject::deleteProperty(StringId name) {
  std::uint32_t index = 0;
  if (indexOfName(name, index)) {
    if (index < elements_.size()) {
      elements_[index] = Atom::undefined();
    }
    return true;
  }
  return ScriptObject::deleteProperty(name);
}

bool ArrayObject::hasOwnProperty(StringId name) const {
  std::uint32_t index = 0;
  if (indexOfName(name, index)) {
    return index < elements_.size();
  }
  return ScriptObject::hasOwnProperty(name);
}

std::vector<StringId> ArrayObject::ownKeys() const {
  std::vector<StringId> keys;
  keys.reserve(elements_.size());
  for (std::size_t i = 0; i < elements_.size(); ++i) {
    keys.push_back(globalStrings().intern(std::to_string(i)));
  }
  return keys;
}

void ArrayObject::traceChildren(std::vector<GCObject*>& out) const {
  for (const auto& value : elements_) {
    if (value.isObject()) {
      out.push_back(value.asObject());
    }
  }
  ScriptObject::traceChildren(out);
}

MethodClosure::MethodClosure(Traits* traits, Method* method, Atom bound_this)
    : ScriptObject(traits, GcKind::Closure), method_(method), bound_this_(bound_this) {}

ClassObject::ClassObject(Traits* traits, StringId name, Traits* instance_traits)
    : ScriptObject(traits, GcKind::Class), name_(name), instance_traits_(instance_traits) {}

void ClassObject::traceChildren(std::vector<GCObject*>& out) const {
  if (instance_prototype_ != nullptr) {
    out.push_back(instance_prototype_);
  }
  for (const auto& value : class_scope) {
    if (value.isObject()) {
      out.push_back(value.asObject());
    }
  }
  ScriptObject::traceChildren(out);
}

}  // namespace reflash::avm2
