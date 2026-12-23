#pragma once

#include <cstdint>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "core/atom.h"
#include "core/gc.h"
#include "core/name.h"
#include "core/traits.h"

namespace reflash::avm2 {

/// An ActionScript object: traits (type), inline slots, dynamic properties and
/// a prototype (`__proto__`) delegate.
///
/// Property resolution mirrors AVM2: declared slot (with accessors) -> dynamic
/// properties -> prototype chain. Subclasses narrow this for arrays (numeric
/// indices) and classes (static properties).
class ScriptObject : public GCObject {
 public:
  explicit ScriptObject(Traits* traits, GcKind kind = GcKind::Object);

  Traits* traits() const noexcept { return traits_; }
  ScriptObject* prototype() const noexcept { return prototype_; }
  void setPrototype(ScriptObject* prototype) noexcept { prototype_ = prototype; }

  /// Inline slots, sized from the traits at construction.
  std::vector<Atom> slots;
  /// Lexical scope captured by closures created on this object.
  std::vector<Atom> scope;
  /// Dynamic properties keyed by interned name.
  std::unordered_map<StringId, Atom> dynamic;

  Atom slotValue(std::uint32_t index) const;
  void setSlotValue(std::uint32_t index, Atom value);

  /// Looks a property up without following the prototype chain.
  bool tryGetOwnProperty(MethodEnv* env, StringId name, Atom& out);
  /// Looks a property up, following the prototype chain.
  virtual bool tryGetProperty(MethodEnv* env, StringId name, Atom& out);
  /// Assigns a property; returns false when it cannot be set.
  virtual bool trySetProperty(MethodEnv* env, StringId name, Atom value);
  /// `initproperty`: same as set but skips setters (initialisation semantics).
  bool initProperty(StringId name, Atom value);
  virtual bool deleteProperty(StringId name);
  virtual bool hasOwnProperty(StringId name) const;
  bool hasProperty(StringId name) const;
  /// Own enumerable keys, in insertion order for dynamic properties.
  virtual std::vector<StringId> ownKeys() const;
  /// Value of a property at 1-based enumeration position `index`.
  bool valueAt(MethodEnv* env, std::uint32_t index, Atom& out);

  /// Convenience wrappers that return undefined instead of failing.
  Atom getProperty(MethodEnv* env, StringId name);
  void setProperty(MethodEnv* env, StringId name, Atom value);

  void traceChildren(std::vector<GCObject*>& out) const override;

 protected:
  Traits* traits_{nullptr};
  ScriptObject* prototype_{nullptr};
};

/// AS3 Array: dense element vector plus the usual `length` semantics.
class ArrayObject final : public ScriptObject {
 public:
  explicit ArrayObject(Traits* traits);

  std::vector<Atom>& elements() noexcept { return elements_; }
  const std::vector<Atom>& elements() const noexcept { return elements_; }
  std::size_t length() const noexcept { return elements_.size(); }

  bool tryGetProperty(MethodEnv* env, StringId name, Atom& out) override;
  bool trySetProperty(MethodEnv* env, StringId name, Atom value) override;
  bool deleteProperty(StringId name) override;
  bool hasOwnProperty(StringId name) const override;
  std::vector<StringId> ownKeys() const override;

  void traceChildren(std::vector<GCObject*>& out) const override;

  /// Parses an interned name as a non-negative array index.
  static bool indexOfName(StringId name, std::uint32_t& index);

 private:
  std::vector<Atom> elements_;
};

/// A bound function value: an abc method or a native, plus its `this` and scope.
class MethodClosure final : public ScriptObject {
 public:
  MethodClosure(Traits* traits, Method* method, Atom bound_this);

  Method* method() const noexcept { return method_; }
  Atom boundThis() const noexcept { return bound_this_; }

 private:
  Method* method_{nullptr};
  Atom bound_this_{Atom::undefined()};
};

/// A class value: constructs instances and owns static (class) properties.
class ClassObject final : public ScriptObject {
 public:
  ClassObject(Traits* traits, StringId name, Traits* instance_traits);

  StringId className() const noexcept { return name_; }
  Traits* instanceTraits() const noexcept { return instance_traits_; }
  ScriptObject* instancePrototype() const noexcept { return instance_prototype_; }
  void setInstancePrototype(ScriptObject* prototype) noexcept { instance_prototype_ = prototype; }

  Method* constructor() const noexcept { return constructor_; }
  void setConstructor(Method* constructor) noexcept { constructor_ = constructor; }

  /// Static initialiser (`$cinit`), run once before the first construction.
  Method* classInitializer() const noexcept { return class_initializer_; }
  void setClassInitializer(Method* initializer) noexcept { class_initializer_ = initializer; }

  /// Base class resolved from the abcFile, null for Object.
  ClassObject* baseClass() const noexcept { return base_class_; }
  void setBaseClass(ClassObject* base) noexcept { base_class_ = base; }

  /// Scope captured for the static initialiser.
  std::vector<Atom> class_scope;
  /// Set once the static initialiser has run.
  bool initialized{false};

  void traceChildren(std::vector<GCObject*>& out) const override;

 private:
  StringId name_{kInvalidStringId};
  Traits* instance_traits_{nullptr};
  ScriptObject* instance_prototype_{nullptr};
  ClassObject* base_class_{nullptr};
  Method* constructor_{nullptr};
  Method* class_initializer_{nullptr};
};

}  // namespace reflash::avm2
