#include "swf/abc.h"

#include <cstring>
#include <limits>
#include <string>

namespace swf {
namespace {

bool failWith(Diagnostic* diagnostic, std::string message, std::size_t offset) {
  if (diagnostic != nullptr) {
    diagnostic->message = std::move(message);
    diagnostic->offset = offset;
  }
  return false;
}

std::string_view viewOf(const std::vector<std::string>& pool, std::uint32_t index) {
  if (index >= pool.size()) {
    return {};
  }
  return pool[index];
}

}  // namespace

bool readU30(ByteReader& reader, std::uint32_t& value) {
  std::uint32_t result = 0;
  unsigned shift = 0;
  for (;;) {
    const auto byte = reader.u8();
    if (!byte) {
      return false;
    }
    result |= static_cast<std::uint32_t>(*byte & 0x7F) << shift;
    if ((*byte & 0x80) == 0) {
      break;
    }
    shift += 7;
    if (shift > 28) {
      return false;  // more than five bytes
    }
  }
  value = result;
  return true;
}

bool readU32(ByteReader& reader, std::uint32_t& value) {
  std::uint32_t result = 0;
  unsigned shift = 0;
  for (;;) {
    const auto byte = reader.u8();
    if (!byte) {
      return false;
    }
    if (shift < 32) {
      result |= static_cast<std::uint32_t>(*byte & 0x7F) << shift;
    }
    if ((*byte & 0x80) == 0) {
      break;
    }
    shift += 7;
    if (shift > 35) {
      return false;
    }
  }
  value = result;
  return true;
}

bool readS32(ByteReader& reader, std::int32_t& value) {
  std::uint32_t result = 0;
  unsigned shift = 0;
  std::uint8_t byte = 0;
  for (;;) {
    const auto next = reader.u8();
    if (!next) {
      return false;
    }
    byte = *next;
    if (shift < 32) {
      result |= static_cast<std::uint32_t>(byte & 0x7F) << shift;
    }
    shift += 7;
    if ((byte & 0x80) == 0) {
      break;
    }
    if (shift > 35) {
      return false;
    }
  }
  if (shift < 32 && (byte & 0x40) != 0) {
    result |= ~std::uint32_t{0} << shift;  // sign-extend from bit 6 of the last byte
  }
  value = static_cast<std::int32_t>(result);
  return true;
}

bool readS24(ByteReader& reader, std::int32_t& value) {
  const auto raw = reader.subspan(3);
  if (!raw) {
    return false;
  }
  const std::uint32_t bits = static_cast<std::uint32_t>((*raw)[0]) |
                             (static_cast<std::uint32_t>((*raw)[1]) << 8) |
                             (static_cast<std::uint32_t>((*raw)[2]) << 16);
  value = (bits & 0x800000u) != 0 ? static_cast<std::int32_t>(bits | 0xFF000000u)
                                  : static_cast<std::int32_t>(bits);
  return true;
}

bool readD64(ByteReader& reader, double& value) {
  const auto raw = reader.subspan(8);
  if (!raw) {
    return false;
  }
  std::uint64_t bits = 0;
  for (unsigned i = 0; i < 8; ++i) {
    bits |= static_cast<std::uint64_t>((*raw)[i]) << (8 * i);
  }
  std::memcpy(&value, &bits, sizeof(value));
  return true;
}

bool readAbcString(ByteReader& reader, std::string& value) {
  std::uint32_t size = 0;
  if (!readU30(reader, size)) {
    return false;
  }
  const auto bytes = reader.subspan(size);
  if (!bytes) {
    return false;
  }
  // Real compilers count the terminating NUL in `size`; drop it when present.
  std::size_t length = bytes->size();
  if (length > 0 && (*bytes)[length - 1] == 0) {
    --length;
  }
  value.assign(reinterpret_cast<const char*>(bytes->data()), length);
  return true;
}

namespace {

/// Recursive-descent reader for the abcFile structure.
class AbcParser {
 public:
  AbcParser(std::span<const std::uint8_t> data, Diagnostic* diagnostic)
      : reader_(data), diagnostic_(diagnostic) {}

  std::optional<AbcFile> parse() {
    AbcFile abc;
    if (!readHeader(abc) || !readConstantPool(abc) || !readMethods(abc) || !readMetadata(abc) ||
        !readClasses(abc) || !readScripts(abc) || !readMethodBodies(abc)) {
      return std::nullopt;
    }
    return abc;
  }

 private:
  bool fail(std::string message) {
    return failWith(diagnostic_, stage_ + ": " + message, reader_.position());
  }

  bool readHeader(AbcFile& abc) {
    stage_ = "abc header";
    const auto minor = reader_.u16();
    const auto major = reader_.u16();
    if (!minor || !major) {
      return fail("truncated version");
    }
    abc.minor_version = *minor;
    abc.major_version = *major;
    return true;
  }

  bool readConstantPool(AbcFile& abc) {
    stage_ = "constant pool";

    std::uint32_t count = 0;
    if (!readU30(reader_, count)) {
      return fail("truncated integer count");
    }
    abc.integers.assign(count > 0 ? count : 1, 0);
    for (std::uint32_t i = 1; i < count; ++i) {
      if (!readS32(reader_, abc.integers[i])) {
        return fail("truncated integer pool");
      }
    }

    if (!readU30(reader_, count)) {
      return fail("truncated uint count");
    }
    abc.uintegers.assign(count > 0 ? count : 1, 0);
    for (std::uint32_t i = 1; i < count; ++i) {
      if (!readU32(reader_, abc.uintegers[i])) {
        return fail("truncated uint pool");
      }
    }

    if (!readU30(reader_, count)) {
      return fail("truncated double count");
    }
    // Index 0 is the "not present" entry: NaN for optional parameter defaults.
    abc.doubles.assign(count > 0 ? count : 1, std::numeric_limits<double>::quiet_NaN());
    for (std::uint32_t i = 1; i < count; ++i) {
      if (!readD64(reader_, abc.doubles[i])) {
        return fail("truncated double pool");
      }
    }

    if (!readU30(reader_, count)) {
      return fail("truncated string count");
    }
    abc.strings.assign(count > 0 ? count : 1, std::string{});
    for (std::uint32_t i = 1; i < count; ++i) {
      if (!readAbcString(reader_, abc.strings[i])) {
        return fail("truncated string pool");
      }
    }

    if (!readU30(reader_, count)) {
      return fail("truncated namespace count");
    }
    abc.namespaces.assign(count > 0 ? count : 1, Namespace{});
    for (std::uint32_t i = 1; i < count; ++i) {
      if (!readNamespace(abc.namespaces[i])) {
        return false;
      }
    }

    if (!readU30(reader_, count)) {
      return fail("truncated namespace set count");
    }
    abc.ns_sets.assign(count > 0 ? count : 1, NamespaceSet{});
    for (std::uint32_t i = 1; i < count; ++i) {
      std::uint32_t ns_count = 0;
      if (!readU30(reader_, ns_count)) {
        return fail("truncated namespace set");
      }
      if (ns_count > reader_.remaining()) {
        return fail("namespace set count out of range");
      }
      abc.ns_sets[i].namespaces.resize(ns_count);
      for (std::uint32_t n = 0; n < ns_count; ++n) {
        if (!readU30(reader_, abc.ns_sets[i].namespaces[n])) {
          return fail("truncated namespace set entry");
        }
      }
    }

    if (!readU30(reader_, count)) {
      return fail("truncated multiname count");
    }
    abc.multinames.assign(count > 0 ? count : 1, Multiname{});
    for (std::uint32_t i = 1; i < count; ++i) {
      if (!readMultiname(abc.multinames[i])) {
        return false;
      }
    }
    return true;
  }

  bool readNamespace(Namespace& out) {
    const auto kind = reader_.u8();
    if (!kind) {
      return fail("truncated namespace kind");
    }
    out.kind = static_cast<NamespaceKind>(*kind);
    std::uint32_t name = 0;
    if (!readU30(reader_, name)) {
      return fail("truncated namespace name");
    }
    out.name = name;
    return true;
  }

  bool readMultiname(Multiname& out) {
    const auto kind = reader_.u8();
    if (!kind) {
      return fail("truncated multiname kind");
    }
    out.kind = static_cast<MultinameKind>(*kind);
    const unsigned raw_kind = *kind;
    std::uint32_t first = 0;
    std::uint32_t second = 0;
    switch (out.kind) {
      case MultinameKind::QName:
      case MultinameKind::QNameA:
        if (!readU30(reader_, first) || !readU30(reader_, second)) {
          return fail("truncated qname");
        }
        out.ns = first;
        out.name = second;
        return true;
      case MultinameKind::RTQName:
      case MultinameKind::RTQNameA:
        if (!readU30(reader_, first)) {
          return fail("truncated rtqname");
        }
        out.name = first;
        return true;
      case MultinameKind::RTQNameL:
      case MultinameKind::RTQNameLA:
        return true;
      case MultinameKind::Multiname:
      case MultinameKind::MultinameA:
        if (!readU30(reader_, first) || !readU30(reader_, second)) {
          return fail("truncated multiname");
        }
        out.name = first;
        out.ns_set = second;
        return true;
      case MultinameKind::MultinameL:
      case MultinameKind::MultinameLA:
        if (!readU30(reader_, first)) {
          return fail("truncated multiname L");
        }
        out.ns_set = first;
        return true;
      case MultinameKind::TypeName: {
        if (!readU30(reader_, first)) {
          return fail("truncated type name");
        }
        out.type_name = first;
        std::uint32_t param_count = 0;
        if (!readU30(reader_, param_count)) {
          return fail("truncated type name parameters");
        }
        if (param_count > reader_.remaining()) {
          return fail("type name parameter count out of range");
        }
        out.type_params.resize(param_count);
        for (std::uint32_t i = 0; i < param_count; ++i) {
          if (!readU30(reader_, out.type_params[i])) {
            return fail("truncated type name parameter");
          }
        }
        return true;
      }
    }
    return fail("unknown multiname kind " + std::to_string(raw_kind));
  }

  bool readMethods(AbcFile& abc) {
    stage_ = "method table";
    std::uint32_t count = 0;
    if (!readU30(reader_, count)) {
      return fail("truncated method count");
    }
    if (count > reader_.remaining()) {
      return fail("method count out of range");
    }
    abc.methods.resize(count);
    for (auto& method : abc.methods) {
      if (!readMethod(method)) {
        return false;
      }
    }
    return true;
  }

  bool readMethod(MethodInfo& out) {
    std::uint32_t param_count = 0;
    if (!readU30(reader_, param_count)) {
      return fail("truncated method parameter count");
    }
    if (param_count > reader_.remaining()) {
      return fail("method parameter count out of range");
    }
    if (!readU30(reader_, out.return_type)) {
      return fail("truncated method return type");
    }
    out.param_types.resize(param_count);
    for (auto& type : out.param_types) {
      if (!readU30(reader_, type)) {
        return fail("truncated method parameter type");
      }
    }
    if (!readU30(reader_, out.name)) {
      return fail("truncated method name");
    }
    const auto flags = reader_.u8();
    if (!flags) {
      return fail("truncated method flags");
    }
    out.flags = *flags;

    if ((*flags & MethodHasOptional) != 0) {
      std::uint32_t option_count = 0;
      if (!readU30(reader_, option_count)) {
        return fail("truncated option count");
      }
      if (option_count > reader_.remaining()) {
        return fail("option count out of range");
      }
      out.options.resize(option_count);
      for (auto& option : out.options) {
        if (!readU30(reader_, option.value)) {
          return fail("truncated option value");
        }
        const auto kind = reader_.u8();
        if (!kind) {
          return fail("truncated option kind");
        }
        option.kind = static_cast<ConstantKind>(*kind);
      }
    }
    if ((*flags & MethodHasParamNames) != 0) {
      out.param_names.resize(param_count);
      for (auto& name : out.param_names) {
        if (!readU30(reader_, name)) {
          return fail("truncated parameter name");
        }
      }
    }
    return true;
  }

  bool readMetadata(AbcFile& abc) {
    stage_ = "metadata table";
    std::uint32_t count = 0;
    if (!readU30(reader_, count)) {
      return fail("truncated metadata count");
    }
    if (count > reader_.remaining()) {
      return fail("metadata count out of range");
    }
    abc.metadata.resize(count);
    for (auto& entry : abc.metadata) {
      if (!readU30(reader_, entry.name)) {
        return fail("truncated metadata name");
      }
      std::uint32_t item_count = 0;
      if (!readU30(reader_, item_count)) {
        return fail("truncated metadata item count");
      }
      if (item_count > reader_.remaining()) {
        return fail("metadata item count out of range");
      }
      entry.items.resize(item_count);
      for (auto& item : entry.items) {
        if (!readU30(reader_, item.first) || !readU30(reader_, item.second)) {
          return fail("truncated metadata item");
        }
      }
    }
    return true;
  }

  bool readClasses(AbcFile& abc) {
    stage_ = "class table";
    std::uint32_t count = 0;
    if (!readU30(reader_, count)) {
      return fail("truncated class count");
    }
    if (count > reader_.remaining()) {
      return fail("class count out of range");
    }
    abc.instances.resize(count);
    for (auto& instance : abc.instances) {
      if (!readInstance(instance)) {
        return false;
      }
    }
    abc.classes.resize(count);
    for (auto& klass : abc.classes) {
      if (!readU30(reader_, klass.cinit)) {
        return fail("truncated class initializer");
      }
      if (!readTraits(klass.traits)) {
        return false;
      }
    }
    return true;
  }

  bool readInstance(InstanceInfo& out) {
    if (!readU30(reader_, out.name) || !readU30(reader_, out.super_name)) {
      return fail("truncated instance header");
    }
    const auto flags = reader_.u8();
    if (!flags) {
      return fail("truncated instance flags");
    }
    out.flags = *flags;
    if ((*flags & 0x08) != 0) {  // CONSTANT_ClassProtectedNs
      if (!readU30(reader_, out.protected_ns)) {
        return fail("truncated protected namespace");
      }
    }
    std::uint32_t interface_count = 0;
    if (!readU30(reader_, interface_count)) {
      return fail("truncated interface count");
    }
    if (interface_count > reader_.remaining()) {
      return fail("interface count out of range");
    }
    out.interfaces.resize(interface_count);
    for (auto& interface : out.interfaces) {
      if (!readU30(reader_, interface)) {
        return fail("truncated interface entry");
      }
    }
    if (!readU30(reader_, out.iinit)) {
      return fail("truncated instance initializer");
    }
    return readTraits(out.traits);
  }

  bool readTraits(std::vector<TraitInfo>& out) {
    std::uint32_t count = 0;
    if (!readU30(reader_, count)) {
      return fail("truncated trait count");
    }
    if (count > reader_.remaining()) {
      return fail("trait count out of range");
    }
    out.resize(count);
    for (auto& trait : out) {
      if (!readTrait(trait)) {
        return false;
      }
    }
    return true;
  }

  bool readTrait(TraitInfo& out) {
    if (!readU30(reader_, out.name)) {
      return fail("truncated trait name");
    }
    const auto kind = reader_.u8();
    if (!kind) {
      return fail("truncated trait kind");
    }
    out.kind = static_cast<TraitKind>(*kind & 0x0F);
    out.attributes = static_cast<std::uint8_t>(*kind >> 4);

    switch (out.kind) {
      case TraitKind::Slot:
      case TraitKind::Const:
        if (!readU30(reader_, out.slot_id) || !readU30(reader_, out.type_name) ||
            !readU30(reader_, out.vindex)) {
          return fail("truncated slot trait");
        }
        if (out.vindex != 0) {
          const auto value_kind = reader_.u8();
          if (!value_kind) {
            return fail("truncated slot trait value kind");
          }
          out.vkind = static_cast<ConstantKind>(*value_kind);
        }
        break;
      case TraitKind::Method:
      case TraitKind::Getter:
      case TraitKind::Setter:
        if (!readU30(reader_, out.disp_id) || !readU30(reader_, out.method)) {
          return fail("truncated method trait");
        }
        break;
      case TraitKind::Class:
        if (!readU30(reader_, out.slot_id) || !readU30(reader_, out.class_index)) {
          return fail("truncated class trait");
        }
        break;
      case TraitKind::Function:
        if (!readU30(reader_, out.slot_id) || !readU30(reader_, out.function)) {
          return fail("truncated function trait");
        }
        break;
      default:
        return fail("unknown trait kind " + std::to_string(static_cast<unsigned>(out.kind)));
    }

    if ((out.attributes & 0x04) != 0) {  // ATTR_Metadata
      std::uint32_t metadata_count = 0;
      if (!readU30(reader_, metadata_count)) {
        return fail("truncated trait metadata count");
      }
      if (metadata_count > reader_.remaining()) {
        return fail("trait metadata count out of range");
      }
      out.metadata.resize(metadata_count);
      for (auto& index : out.metadata) {
        if (!readU30(reader_, index)) {
          return fail("truncated trait metadata index");
        }
      }
    }
    return true;
  }

  bool readScripts(AbcFile& abc) {
    stage_ = "script table";
    std::uint32_t count = 0;
    if (!readU30(reader_, count)) {
      return fail("truncated script count");
    }
    if (count > reader_.remaining()) {
      return fail("script count out of range");
    }
    abc.scripts.resize(count);
    for (auto& script : abc.scripts) {
      if (!readU30(reader_, script.init)) {
        return fail("truncated script initializer");
      }
      if (!readTraits(script.traits)) {
        return false;
      }
    }
    return true;
  }

  bool readMethodBodies(AbcFile& abc) {
    stage_ = "method body table";
    std::uint32_t count = 0;
    if (!readU30(reader_, count)) {
      return fail("truncated method body count");
    }
    if (count > reader_.remaining()) {
      return fail("method body count out of range");
    }
    abc.bodies.resize(count);
    for (auto& body : abc.bodies) {
      if (!readMethodBody(body)) {
        return false;
      }
    }
    return true;
  }

  bool readMethodBody(MethodBody& out) {
    if (!readU30(reader_, out.method) || !readU30(reader_, out.max_stack) ||
        !readU30(reader_, out.local_count) || !readU30(reader_, out.init_scope_depth) ||
        !readU30(reader_, out.max_scope_depth)) {
      return fail("truncated method body header");
    }

    std::uint32_t code_length = 0;
    if (!readU30(reader_, code_length)) {
      return fail("truncated code length");
    }
    const auto code = reader_.subspan(code_length);
    if (!code) {
      return fail("truncated code");
    }
    out.code.assign(code->begin(), code->end());

    std::uint32_t exception_count = 0;
    if (!readU30(reader_, exception_count)) {
      return fail("truncated exception count");
    }
    if (exception_count > reader_.remaining()) {
      return fail("exception count out of range");
    }
    out.exceptions.resize(exception_count);
    for (auto& exception : out.exceptions) {
      if (!readU30(reader_, exception.from) || !readU30(reader_, exception.to) ||
          !readU30(reader_, exception.target) || !readU30(reader_, exception.exc_type) ||
          !readU30(reader_, exception.var_name)) {
        return fail("truncated exception info");
      }
    }
    return readTraits(out.traits);
  }

  ByteReader reader_;
  Diagnostic* diagnostic_{nullptr};
  std::string stage_;
};

}  // namespace

std::optional<AbcFile> AbcFile::parse(std::span<const std::uint8_t> data, Diagnostic* diagnostic) {
  AbcParser parser{data, diagnostic};
  return parser.parse();
}

const MethodBody* AbcFile::bodyForMethod(std::uint32_t method_index) const {
  for (const auto& body : bodies) {
    if (body.method == method_index) {
      return &body;
    }
  }
  return nullptr;
}

std::string_view AbcFile::stringAt(std::uint32_t index) const {
  return viewOf(strings, index);
}

std::string_view AbcFile::multinameName(std::uint32_t multiname_index) const {
  if (multiname_index >= multinames.size()) {
    return {};
  }
  const auto& multiname = multinames[multiname_index];
  switch (multiname.kind) {
    case MultinameKind::QName:
    case MultinameKind::QNameA:
    case MultinameKind::RTQName:
    case MultinameKind::RTQNameA:
    case MultinameKind::Multiname:
    case MultinameKind::MultinameA:
      return multiname.name == 0 ? std::string_view{"*"} : viewOf(strings, multiname.name);
    case MultinameKind::MultinameL:
    case MultinameKind::MultinameLA:
    case MultinameKind::RTQNameL:
    case MultinameKind::RTQNameLA:
      return "*";
    case MultinameKind::TypeName:
      return multinameName(multiname.type_name);
  }
  return {};
}

std::string_view AbcFile::namespaceName(std::uint32_t namespace_index) const {
  if (namespace_index >= namespaces.size()) {
    return {};
  }
  return viewOf(strings, namespaces[namespace_index].name);
}

std::optional<DoAbcTag> parseDoAbcTagPayload(TagCode code, std::span<const std::uint8_t> payload,
                                            Diagnostic* diagnostic) {
  DoAbcTag tag;
  if (code == TagCode::DoABC) {
    tag.abc = payload;
    return tag;
  }
  if (code != TagCode::DoABC2) {
    failWith(diagnostic, "tag is not DoABC or DoABC2", 0);
    return std::nullopt;
  }
  ByteReader reader{payload};
  const auto flags = reader.u32();
  if (!flags) {
    failWith(diagnostic, "DoABC2: truncated flags", reader.position());
    return std::nullopt;
  }
  tag.flags = *flags;
  const auto name = reader.cstring();
  if (!name) {
    failWith(diagnostic, "DoABC2: unterminated name", reader.position());
    return std::nullopt;
  }
  tag.name = std::string{*name};
  tag.abc = reader.rest();
  return tag;
}

std::optional<AbcFile> parseAbcFromTag(TagCode code, std::span<const std::uint8_t> payload,
                                      Diagnostic* diagnostic) {
  const auto tag = parseDoAbcTagPayload(code, payload, diagnostic);
  if (!tag) {
    return std::nullopt;
  }
  return AbcFile::parse(tag->abc, diagnostic);
}

}  // namespace swf
