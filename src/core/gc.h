#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

namespace reflash {

enum class GcKind : std::uint8_t {
  Object = 0,   ///< plain/instance ScriptObject
  Double = 1,
  String = 2,
  Closure = 3,  ///< MethodClosure
  Array = 4,    ///< ArrayObject
  Class = 5,    ///< ClassObject
};

/// True for kinds that are ScriptObject subclasses (usable as objects).
constexpr bool isScriptObjectKind(GcKind kind) {
  return kind == GcKind::Object || kind == GcKind::Closure || kind == GcKind::Array ||
         kind == GcKind::Class;
}

/// Base for every heap-managed value. Atoms hold tagged pointers to these, and
/// the tag relies on the objects being at least 8-byte aligned, which the
/// global `operator new` guarantees.
struct GCObject {
  explicit GCObject(GcKind object_kind) : kind(object_kind) {}
  virtual ~GCObject() = default;

  GCObject(const GCObject&) = delete;
  GCObject& operator=(const GCObject&) = delete;

  /// Appends every heap object this one references, for the mark phase.
  virtual void traceChildren(std::vector<GCObject*>& out) const { (void)out; }

  GCObject* next{nullptr};  // heap-wide allocation list
  GcKind kind{GcKind::Object};
  bool marked{false};
};

/// Boxed double, so numeric atoms need no separate side table.
struct DoubleBox final : GCObject {
  explicit DoubleBox(double value) : GCObject(GcKind::Double), value(value) {}
  double value;
};

/// Allocation-tracked, non-moving mark-and-sweep heap.
///
/// There is no reference counting, so cycles are reclaimed correctly. Collection
/// is explicit (`collect`): the engine is single threaded and knows its roots
/// (operand stack, local registers, scope stack) at collection points.
class Heap {
 public:
  Heap() = default;
  Heap(const Heap&) = delete;
  Heap& operator=(const Heap&) = delete;
  ~Heap() { clear(); }

  template <typename T, typename... Args>
  T* allocate(Args&&... args) {
    static_assert(std::is_base_of_v<GCObject, T>, "Heap::allocate needs a GCObject");
    auto* object = new T(std::forward<Args>(args)...);
    object->next = head_;
    head_ = object;
    ++object_count_;
    return object;
  }

  /// Marks everything reachable from `roots` (raw atom bits) and frees the
  /// rest. Returns how many objects were released.
  std::size_t collect(std::span<const std::uintptr_t> roots);
  std::size_t collect(const std::vector<std::uintptr_t>& roots) {
    return collect(std::span<const std::uintptr_t>{roots});
  }

  /// Releases every object. Only safe when no Atom referencing them survives.
  void clear();

  std::size_t objectCount() const noexcept { return object_count_; }

 private:
  GCObject* head_{nullptr};
  std::size_t object_count_{0};
};

/// Process-wide heap backing `Atom::makeDouble` and the AVM2 interpreter.
Heap& defaultHeap();

}  // namespace reflash
