#include "core/gc.h"

#include <cmath>
#include <cstdlib>
#include <limits>
#include <string>

#include "core/atom.h"
#include "core/name.h"

namespace reflash {
namespace {

bool isHeapPointer(std::uintptr_t bits) {
  const auto tag = bits & Atom::kTagMask;
  if (tag != Atom::kObjectTag && tag != Atom::kDoubleTag) {
    return false;
  }
  // The four special atoms are odd words that would otherwise look like tags.
  return bits != Atom::kNullBits && bits != Atom::kFalseBits && bits != Atom::kTrueBits;
}

}  // namespace

std::size_t Heap::collect(std::span<const std::uintptr_t> roots) {
  std::vector<GCObject*> pending;
  pending.reserve(object_count_);

  for (const auto root : roots) {
    if (!isHeapPointer(root)) {
      continue;
    }
    auto* object = reinterpret_cast<GCObject*>(root & ~Atom::kTagMask);
    if (object != nullptr && !object->marked) {
      pending.push_back(object);
    }
  }

  // Mark.
  while (!pending.empty()) {
    GCObject* object = pending.back();
    pending.pop_back();
    if (object->marked) {
      continue;
    }
    object->marked = true;
    object->traceChildren(pending);
  }

  // Sweep.
  std::size_t released = 0;
  GCObject** link = &head_;
  while (*link != nullptr) {
    GCObject* object = *link;
    if (object->marked) {
      object->marked = false;
      link = &object->next;
    } else {
      *link = object->next;
      delete object;
      --object_count_;
      ++released;
    }
  }
  return released;
}

void Heap::clear() {
  while (head_ != nullptr) {
    GCObject* object = head_;
    head_ = object->next;
    delete object;
  }
  object_count_ = 0;
}

Heap& defaultHeap() {
  static Heap heap;
  return heap;
}

Atom Atom::makeDouble(double value) {
  auto* box = defaultHeap().allocate<DoubleBox>(value);
  return Atom(reinterpret_cast<std::uintptr_t>(box) | kDoubleTag);
}

double Atom::asDouble() const {
  if (isInt()) {
    return static_cast<double>(asInt());
  }
  if (!isDouble()) {
    return toNumber();
  }
  const auto* box = static_cast<const DoubleBox*>(asObject());
  return box != nullptr ? box->value : 0.0;
}

double Atom::toNumber() const {
  constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
  if (isInt()) {
    return static_cast<double>(asInt());
  }
  if (isDouble()) {
    return asDouble();
  }
  if (isBool()) {
    return asBool() ? 1.0 : 0.0;
  }
  if (isNull()) {
    return 0.0;
  }
  if (isObject() && asObject()->kind == GcKind::String) {
    const auto& text = globalStrings().view(static_cast<const StringObject*>(asObject())->id);
    if (text.empty()) {
      return 0.0;
    }
    std::string buffer{text};
    char* end = nullptr;
    const double parsed = std::strtod(buffer.c_str(), &end);
    if (end == buffer.c_str()) {
      return kNaN;
    }
    return parsed;
  }
  return kNaN;  // undefined, null-proto objects, functions
}

std::int32_t Atom::toInt32() const {
  const double value = toNumber();
  if (!std::isfinite(value) || value == 0.0) {
    return 0;
  }
  const double truncated = std::trunc(value);
  constexpr double kTwoPow32 = 4294967296.0;
  double wrapped = std::fmod(truncated, kTwoPow32);
  if (wrapped < 0.0) {
    wrapped += kTwoPow32;
  }
  if (wrapped >= 2147483648.0) {
    wrapped -= kTwoPow32;
  }
  return static_cast<std::int32_t>(wrapped);
}

bool Atom::toBoolean() const {
  if (isBool()) {
    return asBool();
  }
  if (isInt()) {
    return asInt() != 0;
  }
  if (isDouble()) {
    const double value = asDouble();
    return value != 0.0 && !std::isnan(value);
  }
  if (isObject() && asObject()->kind == GcKind::String) {
    return !globalStrings().view(static_cast<const StringObject*>(asObject())->id).empty();
  }
  // null, undefined and non-string objects: false, false and true respectively.
  return isObject();
}

std::vector<std::uintptr_t> atomRoots(std::span<const Atom> atoms) {
  std::vector<std::uintptr_t> roots;
  roots.reserve(atoms.size());
  for (const auto& atom : atoms) {
    roots.push_back(atom.bits());
  }
  return roots;
}

}  // namespace reflash
