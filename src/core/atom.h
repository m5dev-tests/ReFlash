#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "core/gc.h"

namespace reflash {

/// Tagged 8-byte value, the unit the AVM2 stack and registers hold.
///
/// Layout (pointers are >= 8-byte aligned, so the low three bits are free):
///
///   bits             meaning
///   ---------------- ---------------------------------------------
///   1                null
///   4                undefined
///   5                false
///   13               true
///   ptr | 1          object (DoubleBox-free heap object)
///   (v << 3) | 6     32-bit signed int
///   ptr | 7          DoubleBox holding a double
///
/// The four "special" words are odd and would otherwise look like pointer tags,
/// so they are tested first. On 64-bit hosts the whole int32 range fits in the
/// tagged word; on 32-bit hosts only 29 bits do.
class Atom {
 public:
  static constexpr std::uintptr_t kNullBits = 1;
  static constexpr std::uintptr_t kUndefinedBits = 4;
  static constexpr std::uintptr_t kFalseBits = 5;
  static constexpr std::uintptr_t kTrueBits = 13;

  static constexpr std::uintptr_t kObjectTag = 1;
  static constexpr std::uintptr_t kIntTag = 6;
  static constexpr std::uintptr_t kDoubleTag = 7;
  static constexpr std::uintptr_t kTagMask = 7;

  /// Default-constructs to undefined, which is what an untouched register holds.
  constexpr Atom() : bits_(kUndefinedBits) {}
  explicit constexpr Atom(std::uintptr_t bits) : bits_(bits) {}

  static constexpr Atom fromBits(std::uintptr_t bits) { return Atom(bits); }
  static constexpr Atom null() { return Atom(kNullBits); }
  static constexpr Atom undefined() { return Atom(kUndefinedBits); }
  static constexpr Atom boolean(bool value) { return Atom(value ? kTrueBits : kFalseBits); }

  static constexpr Atom makeInt(std::int32_t value) {
    const auto bits = static_cast<std::uintptr_t>(static_cast<std::intptr_t>(value));
    return Atom((bits << 3) | kIntTag);
  }

  /// Allocates the box on the default heap.
  static Atom makeDouble(double value);

  /// Not constexpr: tagging a pointer needs a reinterpret_cast, which no
  /// constant expression allows (clang rejects the declaration outright).
  static Atom makeObject(GCObject* object) {
    return Atom(reinterpret_cast<std::uintptr_t>(object) | kObjectTag);
  }

  constexpr std::uintptr_t bits() const { return bits_; }

  constexpr bool isNull() const { return bits_ == kNullBits; }
  constexpr bool isUndefined() const { return bits_ == kUndefinedBits; }
  constexpr bool isBool() const { return bits_ == kFalseBits || bits_ == kTrueBits; }
  constexpr bool asBool() const { return bits_ == kTrueBits; }
  constexpr bool isInt() const { return (bits_ & kTagMask) == kIntTag; }
  constexpr bool isDouble() const { return (bits_ & kTagMask) == kDoubleTag; }
  constexpr bool isObject() const { return (bits_ & kTagMask) == kObjectTag && bits_ != kNullBits; }
  constexpr bool isNumber() const { return isInt() || isDouble(); }

  /// Sign-preserving decode; C++20 defines the arithmetic right shift.
  constexpr std::int32_t asInt() const {
    return static_cast<std::int32_t>(static_cast<std::intptr_t>(bits_) >> 3);
  }

  double asDouble() const;

  GCObject* asObject() const {
    return reinterpret_cast<GCObject*>(bits_ & ~kTagMask);
  }

  /// Numeric value, NaN for non-numbers (matching ActionScript's ToNumber).
  double toNumber() const;
  /// ECMA-262 ToInt32.
  std::int32_t toInt32() const;
  bool toBoolean() const;

  friend constexpr bool operator==(const Atom&, const Atom&) = default;

 private:
  std::uintptr_t bits_;
};

static_assert(sizeof(Atom) == sizeof(std::uintptr_t), "Atom must fit one machine word");

/// Copies atom bits out for the collector's root spans.
std::vector<std::uintptr_t> atomRoots(std::span<const Atom> atoms);

}  // namespace reflash
