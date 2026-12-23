#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "core/atom.h"
#include "core/name.h"

namespace reflash::avm2 {

class Vm;
struct Method;

/// Per-call environment handed to natives: who is being called, on what, and
/// with which captured scope. Also the handle natives use to re-enter the VM.
struct MethodEnv {
  Vm* vm{nullptr};
  Method* method{nullptr};
  Atom this_value{Atom::undefined()};
  std::vector<Atom> scope;
};

/// The one calling convention for natives:
///   Atom fn(MethodEnv* env, int argc, Atom* argv)
using NativeFn = Atom (*)(MethodEnv* env, int argc, Atom* argv);

/// A callable: either an abcFile method (interpreted) or a native function.
struct Method {
  enum class Kind : std::uint8_t { Abc, Native };

  Kind kind{Kind::Abc};
  StringId name{kInvalidStringId};
  std::uint32_t abc_method{0};  // index into AbcFile::methods when kind == Abc
  NativeFn native{nullptr};
  std::uint32_t param_count{0};
  std::uint32_t disp_id{0};  // compiler-assigned virtual slot (callmethod)
};

/// A declared instance slot (an AS3 `var`/`const` field).
struct Slot {
  StringId name{kInvalidStringId};
  Atom value{Atom::undefined()};
  Method* getter{nullptr};
  Method* setter{nullptr};
  bool is_const{false};
};

/// Runtime type description: name, base traits, declared slots and methods.
///
/// Slots are looked up by name or by absolute index; inherited slots keep their
/// indices so `getslot`/`setslot` agree across a class hierarchy.
class Traits {
 public:
  Traits(StringId name, Traits* base);

  StringId name() const noexcept { return name_; }
  Traits* base() const noexcept { return base_; }

  bool isDynamic() const noexcept { return dynamic_; }
  void setDynamic(bool value) noexcept { dynamic_ = value; }
  bool isSealed() const noexcept { return sealed_; }
  void setSealed(bool value) noexcept { sealed_ = value; }

  /// Appends an own slot and returns it (its index is base slots + position).
  Slot& addSlot(StringId name, Atom value = Atom::undefined(), bool is_const = false);
  void addMethod(StringId name, Method* method);
  /// Attaches an accessor to the slot of that name, creating the slot if needed.
  void attachGetter(StringId name, Method* getter);
  void attachSetter(StringId name, Method* setter);

  /// Own slots plus every inherited slot.
  std::uint32_t totalSlots() const noexcept { return baseSlotCount() + static_cast<std::uint32_t>(slots_.size()); }
  /// Slots contributed by the base chain (computed live: bases are filled after
  /// derived traits exist).
  std::uint32_t baseSlotCount() const noexcept {
    return base_ != nullptr ? base_->totalSlots() : 0;
  }
  const std::vector<Slot>& slots() const noexcept { return slots_; }
  const std::vector<std::pair<StringId, Method*>>& methods() const noexcept { return methods_; }

  const Slot* findSlot(StringId name) const noexcept;
  Slot* findOwnSlot(StringId name) noexcept;
  const Slot* slotAt(std::uint32_t absolute_index) const noexcept;
  Method* findMethod(StringId name) const noexcept;
  Method* findMethodByDispId(std::uint32_t disp_id) const noexcept;

 private:
  StringId name_{kInvalidStringId};
  Traits* base_{nullptr};
  bool dynamic_{false};
  bool sealed_{false};
  std::vector<Slot> slots_;
  std::vector<std::pair<StringId, Method*>> methods_;
};

/// Owns Traits instances for the lifetime of the VM.
class TraitsArena {
 public:
  Traits* make(StringId name, Traits* base);
  std::size_t size() const noexcept { return owned_.size(); }

 private:
  std::vector<std::unique_ptr<Traits>> owned_;
};

/// Owns Method records; pointers stay valid because they are heap allocated.
class MethodArena {
 public:
  Method* makeAbc(StringId name, std::uint32_t abc_method, std::uint32_t param_count,
                  std::uint32_t disp_id = 0);
  Method* makeNative(StringId name, NativeFn native, std::uint32_t param_count = 0,
                     std::uint32_t disp_id = 0);
  std::size_t size() const noexcept { return owned_.size(); }

 private:
  std::vector<std::unique_ptr<Method>> owned_;
};

}  // namespace reflash::avm2
