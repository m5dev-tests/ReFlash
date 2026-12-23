#include "core/traits.h"

namespace reflash::avm2 {

Traits::Traits(StringId name, Traits* base) : name_(name), base_(base) {
  // `slots_` holds own slots; inherited ones are reached through base().
}

Slot& Traits::addSlot(StringId name, Atom value, bool is_const) {
  for (auto& slot : slots_) {
    if (slot.name == name) {
      slot.value = value;
      slot.is_const = is_const;
      return slot;
    }
  }
  Slot slot;
  slot.name = name;
  slot.value = value;
  slot.is_const = is_const;
  slots_.push_back(slot);
  return slots_.back();
}

void Traits::addMethod(StringId name, Method* method) {
  for (auto& entry : methods_) {
    if (entry.first == name) {
      entry.second = method;
      return;
    }
  }
  methods_.emplace_back(name, method);
}

void Traits::attachGetter(StringId name, Method* getter) {
  addSlot(name).getter = getter;
}

void Traits::attachSetter(StringId name, Method* setter) {
  addSlot(name).setter = setter;
}

const Slot* Traits::findSlot(StringId name) const noexcept {
  for (const auto& slot : slots_) {
    if (slot.name == name) {
      return &slot;
    }
  }
  return base_ != nullptr ? base_->findSlot(name) : nullptr;
}

Slot* Traits::findOwnSlot(StringId name) noexcept {
  for (auto& slot : slots_) {
    if (slot.name == name) {
      return &slot;
    }
  }
  return nullptr;
}

const Slot* Traits::slotAt(std::uint32_t absolute_index) const noexcept {
  const auto inherited = baseSlotCount();
  if (absolute_index < inherited) {
    return base_->slotAt(absolute_index);
  }
  const auto local = absolute_index - inherited;
  return local < slots_.size() ? &slots_[local] : nullptr;
}

Method* Traits::findMethod(StringId name) const noexcept {
  for (const auto& entry : methods_) {
    if (entry.first == name) {
      return entry.second;
    }
  }
  return base_ != nullptr ? base_->findMethod(name) : nullptr;
}

Method* Traits::findMethodByDispId(std::uint32_t disp_id) const noexcept {
  if (disp_id != 0) {
    for (const auto& entry : methods_) {
      if (entry.second != nullptr && entry.second->disp_id == disp_id) {
        return entry.second;
      }
    }
  }
  return base_ != nullptr ? base_->findMethodByDispId(disp_id) : nullptr;
}

Traits* TraitsArena::make(StringId name, Traits* base) {
  owned_.push_back(std::make_unique<Traits>(name, base));
  return owned_.back().get();
}

Method* MethodArena::makeAbc(StringId name, std::uint32_t abc_method, std::uint32_t param_count,
                             std::uint32_t disp_id) {
  owned_.push_back(std::make_unique<Method>());
  auto* method = owned_.back().get();
  method->kind = Method::Kind::Abc;
  method->name = name;
  method->abc_method = abc_method;
  method->param_count = param_count;
  method->disp_id = disp_id;
  return method;
}

Method* MethodArena::makeNative(StringId name, NativeFn native, std::uint32_t param_count,
                                std::uint32_t disp_id) {
  owned_.push_back(std::make_unique<Method>());
  auto* method = owned_.back().get();
  method->kind = Method::Kind::Native;
  method->name = name;
  method->native = native;
  method->param_count = param_count;
  method->disp_id = disp_id;
  return method;
}

}  // namespace reflash::avm2
