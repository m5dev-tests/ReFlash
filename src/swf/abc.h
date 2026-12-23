#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "swf/stream.h"
#include "swf/tags.h"
#include "swf/types.h"

namespace swf {

/// Namespace kinds from the abcFile constant pool (AVM2 Overview 4.4.1).
enum class NamespaceKind : std::uint8_t {
  Namespace = 0x08,
  PackageNamespace = 0x16,
  PackageInternal = 0x17,
  ProtectedNamespace = 0x18,
  ExplicitNamespace = 0x19,
  StaticProtectedNs = 0x1A,
  PrivateNamespace = 0x05,
};

/// Multiname kinds (AVM2 Overview 4.4.3, plus TypeName).
enum class MultinameKind : std::uint8_t {
  QName = 0x07,
  QNameA = 0x0D,
  RTQName = 0x0F,
  RTQNameA = 0x10,
  RTQNameL = 0x11,
  RTQNameLA = 0x12,
  Multiname = 0x09,
  MultinameA = 0x0E,
  MultinameL = 0x1B,
  MultinameLA = 0x1C,
  TypeName = 0x1D,
};

/// Kind tag of an optional-parameter or trait default value.
enum class ConstantKind : std::uint8_t {
  Undefined = 0x00,
  Utf8 = 0x01,
  Int = 0x03,
  UInt = 0x04,
  Double = 0x06,
  Namespace = 0x08,
  Multiname = 0x09,
  False = 0x0A,
  True = 0x0B,
  Null = 0x0C,
};

enum class TraitKind : std::uint8_t {
  Slot = 0,
  Method = 1,
  Getter = 2,
  Setter = 3,
  Class = 4,
  Function = 5,
  Const = 6,
};

struct Namespace {
  NamespaceKind kind{NamespaceKind::Namespace};
  std::uint32_t name{0};  // string index
};

struct NamespaceSet {
  std::vector<std::uint32_t> namespaces;
};

struct Multiname {
  MultinameKind kind{MultinameKind::QName};
  std::uint32_t ns{0};        // namespace index (QName kinds)
  std::uint32_t name{0};      // string index
  std::uint32_t ns_set{0};    // namespace-set index (Multiname kinds)
  std::uint32_t type_name{0}; // QName multiname index (TypeName)
  std::vector<std::uint32_t> type_params;
};

struct MethodOption {
  std::uint32_t value{0};
  ConstantKind kind{ConstantKind::Int};
};

/// method_info flags.
enum MethodFlags : std::uint8_t {
  MethodNeedsArguments = 0x01,
  MethodNeedsActivation = 0x02,
  MethodNeedsRest = 0x04,
  MethodHasOptional = 0x08,
  MethodSetsDxns = 0x40,
  MethodHasParamNames = 0x80,
};

struct MethodInfo {
  std::uint32_t return_type{0};
  std::vector<std::uint32_t> param_types;
  std::uint32_t name{0};
  std::uint8_t flags{0};
  std::vector<MethodOption> options;
  std::vector<std::uint32_t> param_names;
};

struct MetadataInfo {
  std::uint32_t name{0};
  std::vector<std::pair<std::uint32_t, std::uint32_t>> items;
};

struct TraitInfo {
  std::uint32_t name{0};  // multiname index
  TraitKind kind{TraitKind::Slot};
  std::uint8_t attributes{0};
  // Slot / Const
  std::uint32_t slot_id{0};
  std::uint32_t type_name{0};
  std::uint32_t vindex{0};
  ConstantKind vkind{ConstantKind::Int};
  // Method / Getter / Setter
  std::uint32_t disp_id{0};
  std::uint32_t method{0};
  // Class / Function
  std::uint32_t class_index{0};
  std::uint32_t function{0};
  std::vector<std::uint32_t> metadata;
};

struct InstanceInfo {
  std::uint32_t name{0};
  std::uint32_t super_name{0};
  std::uint8_t flags{0};
  std::uint32_t protected_ns{0};
  std::vector<std::uint32_t> interfaces;
  std::uint32_t iinit{0};
  std::vector<TraitInfo> traits;
};

struct ClassInfo {
  std::uint32_t cinit{0};
  std::vector<TraitInfo> traits;
};

struct ScriptInfo {
  std::uint32_t init{0};
  std::vector<TraitInfo> traits;
};

struct ExceptionInfo {
  std::uint32_t from{0};
  std::uint32_t to{0};
  std::uint32_t target{0};
  std::uint32_t exc_type{0};
  std::uint32_t var_name{0};
};

struct MethodBody {
  std::uint32_t method{0};
  std::uint32_t max_stack{0};
  std::uint32_t local_count{0};
  std::uint32_t init_scope_depth{0};
  std::uint32_t max_scope_depth{0};
  std::vector<std::uint8_t> code;
  std::vector<ExceptionInfo> exceptions;
  std::vector<TraitInfo> traits;
};

/// A parsed abcFile (AVM2 Overview chapter 4). Every `..._count` in the file is
/// read as "number of entries including the implicit index 0", so the vectors
/// below are indexed exactly like the format's pool indices.
struct AbcFile {
  std::uint16_t minor_version{0};
  std::uint16_t major_version{0};

  std::vector<std::int32_t> integers{0};
  std::vector<std::uint32_t> uintegers{0};
  std::vector<double> doubles{};
  std::vector<std::string> strings{std::string{}};
  std::vector<Namespace> namespaces{{}};
  std::vector<NamespaceSet> ns_sets{{}};
  std::vector<Multiname> multinames{{}};

  std::vector<MethodInfo> methods;
  std::vector<MetadataInfo> metadata;
  std::vector<InstanceInfo> instances;
  std::vector<ClassInfo> classes;
  std::vector<ScriptInfo> scripts;
  std::vector<MethodBody> bodies;

  static std::optional<AbcFile> parse(std::span<const std::uint8_t> data,
                                      Diagnostic* diagnostic = nullptr);

  /// First body whose `method` field matches, or nullptr.
  const MethodBody* bodyForMethod(std::uint32_t method_index) const;

  /// Text of a string pool entry; empty when out of range.
  std::string_view stringAt(std::uint32_t index) const;

  /// Name part of a multiname ("*" for the any name); empty when unresolvable.
  std::string_view multinameName(std::uint32_t multiname_index) const;

  /// Namespace name of a namespace pool entry; empty when out of range.
  std::string_view namespaceName(std::uint32_t namespace_index) const;

  /// Lowercase primitive type names for `<int>`, `<uint>`, ... QNames.
  static bool isPrimitiveMultinameKind(MultinameKind kind) {
    return kind == MultinameKind::QName || kind == MultinameKind::QNameA;
  }
};

/// DoABC2 (tag 82) carries a flags word, a null-terminated debug name and then
/// the abcFile bytes; DoABC (tag 72) is the abcFile alone.
struct DoAbcTag {
  std::uint32_t flags{0};
  std::string name;
  std::span<const std::uint8_t> abc;
};

std::optional<DoAbcTag> parseDoAbcTagPayload(TagCode code, std::span<const std::uint8_t> payload,
                                            Diagnostic* diagnostic = nullptr);

/// Convenience: validates the tag kind and parses the embedded abcFile.
std::optional<AbcFile> parseAbcFromTag(TagCode code, std::span<const std::uint8_t> payload,
                                       Diagnostic* diagnostic = nullptr);

// --- primitive readers (AVM2 Overview 4.1) --------------------------------

/// Variable-length 30-bit unsigned integer (1..5 bytes, 7 bits each).
bool readU30(ByteReader& reader, std::uint32_t& value);
/// Variable-length 32-bit unsigned integer.
bool readU32(ByteReader& reader, std::uint32_t& value);
/// Variable-length 32-bit signed integer; bit 6 of the last byte is propagated.
bool readS32(ByteReader& reader, std::int32_t& value);
/// Three-byte little-endian signed integer.
bool readS24(ByteReader& reader, std::int32_t& value);
/// Eight-byte little-endian IEEE-754 double.
bool readD64(ByteReader& reader, double& value);
/// Length-prefixed UTF-8; a trailing NUL is dropped (compilers include it).
bool readAbcString(ByteReader& reader, std::string& value);

}  // namespace swf
