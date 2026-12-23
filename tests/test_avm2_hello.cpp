#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "avm/avm2/interp.h"
#include "avm/avm2/opcodes.h"
#include "avm/avm2/verify.h"
#include "core/atom.h"
#include "core/gc.h"
#include "core/name.h"
#include "swf/abc.h"

namespace {

int g_failures = 0;

void check(bool passed, const char* expression, int line) {
  if (!passed) {
    std::fprintf(stderr, "  FAIL (line %d): %s\n", line, expression);
    ++g_failures;
  }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

using reflash::Atom;
using reflash::avm2::Insn;
using reflash::avm2::Op;
using reflash::avm2::RunStatus;
using reflash::avm2::Vm;

std::uint16_t raw(Op op) {
  return reflash::avm2::toRaw(op);
}

// --- ABC serialisation -----------------------------------------------------

void appendU30(std::vector<std::uint8_t>& out, std::uint32_t value) {
  do {
    std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7F);
    value >>= 7;
    if (value != 0) {
      byte |= 0x80;
    }
    out.push_back(byte);
  } while (value != 0);
}

void appendS32(std::vector<std::uint8_t>& out, std::int32_t value) {
  std::int32_t remaining = value;
  for (;;) {
    auto byte = static_cast<std::uint8_t>(remaining & 0x7F);
    remaining >>= 7;
    const bool done = (remaining == 0 && (byte & 0x40) == 0) ||
                      (remaining == -1 && (byte & 0x40) != 0);
    if (!done) {
      byte |= 0x80;
    }
    out.push_back(byte);
    if (done) {
      break;
    }
  }
}

void appendD64(std::vector<std::uint8_t>& out, double value) {
  std::uint64_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  for (unsigned i = 0; i < 8; ++i) {
    out.push_back(static_cast<std::uint8_t>((bits >> (8 * i)) & 0xFF));
  }
}

/// Buffer assembler for both abcFile structures and method bytecode.
class Code {
 public:
  Code& op(Op opcode) {
    bytes.push_back(static_cast<std::uint8_t>(raw(opcode)));
    return *this;
  }
  Code& u8(std::uint8_t value) {
    bytes.push_back(value);
    return *this;
  }
  Code& u30(std::uint32_t value) {
    appendU30(bytes, value);
    return *this;
  }
  Code& s24(std::int32_t value) {
    const auto bits = static_cast<std::uint32_t>(value);
    bytes.push_back(static_cast<std::uint8_t>(bits & 0xFF));
    bytes.push_back(static_cast<std::uint8_t>((bits >> 8) & 0xFF));
    bytes.push_back(static_cast<std::uint8_t>((bits >> 16) & 0xFF));
    return *this;
  }
  /// pushbyte, for immediates in [-128, 127].
  Code& imm(std::int32_t value) {
    op(Op::PushByte);
    bytes.push_back(static_cast<std::uint8_t>(static_cast<std::int8_t>(value)));
    return *this;
  }

  std::size_t here() const { return bytes.size(); }

  /// Emits a branch with a placeholder displacement; returns the patch token.
  std::size_t branchTo(Op opcode) {
    op(opcode);
    const auto token = bytes.size();
    bytes.resize(token + 3, 0);
    return token;
  }
  /// Resolves a placeholder to an absolute byte offset in this code block.
  void patch(std::size_t token, std::size_t target) {
    const auto delta = static_cast<std::int32_t>(target) - static_cast<std::int32_t>(token + 3);
    bytes[token] = static_cast<std::uint8_t>(static_cast<std::uint32_t>(delta) & 0xFF);
    bytes[token + 1] = static_cast<std::uint8_t>((static_cast<std::uint32_t>(delta) >> 8) & 0xFF);
    bytes[token + 2] = static_cast<std::uint8_t>((static_cast<std::uint32_t>(delta) >> 16) & 0xFF);
  }

  std::vector<std::uint8_t> bytes;
};

/// Builds a minimal but well-formed abcFile: one method + body + script per call.
class AbcBuilder {
 public:
  AbcBuilder() {
    strings_.emplace_back();
    integers_.push_back(0);
    uintegers_.push_back(0);
    doubles_.push_back(0.0);
    namespaces_.push_back(NamespaceEntry{0x08, 0});
    multinames_.push_back(MultinameEntry{0x07, 0, 0});
  }

  std::uint32_t addString(std::string_view text) {
    strings_.emplace_back(text);
    return static_cast<std::uint32_t>(strings_.size() - 1);
  }

  std::uint32_t addInt(std::int32_t value) {
    integers_.push_back(value);
    return static_cast<std::uint32_t>(integers_.size() - 1);
  }

  std::uint32_t addNamespace(std::uint8_t kind, std::uint32_t name) {
    namespaces_.push_back(NamespaceEntry{kind, name});
    return static_cast<std::uint32_t>(namespaces_.size() - 1);
  }

  std::uint32_t addQName(std::uint32_t ns, std::uint32_t name) {
    multinames_.push_back(MultinameEntry{0x07, ns, name});
    return static_cast<std::uint32_t>(multinames_.size() - 1);
  }

  /// Adds a method signature, its body and a script entry; returns the script index.
  std::size_t addScript(const Code& code, std::uint32_t max_stack, std::uint32_t local_count,
                        std::vector<swf::ExceptionInfo> exceptions = {}) {
    bodies_.push_back(BodyEntry{max_stack, local_count, code.bytes, std::move(exceptions)});
    return bodies_.size() - 1;
  }

  std::vector<std::uint8_t> build() const {
    std::vector<std::uint8_t> out;
    // abcFile header: minor 16, major 46.
    out.push_back(16);
    out.push_back(0);
    out.push_back(46);
    out.push_back(0);

    appendU30(out, static_cast<std::uint32_t>(integers_.size()));
    for (std::size_t i = 1; i < integers_.size(); ++i) {
      appendS32(out, integers_[i]);
    }
    appendU30(out, static_cast<std::uint32_t>(uintegers_.size()));
    for (std::size_t i = 1; i < uintegers_.size(); ++i) {
      appendU30(out, uintegers_[i]);
    }
    appendU30(out, static_cast<std::uint32_t>(doubles_.size()));
    for (std::size_t i = 1; i < doubles_.size(); ++i) {
      appendD64(out, doubles_[i]);
    }
    appendU30(out, static_cast<std::uint32_t>(strings_.size()));
    for (std::size_t i = 1; i < strings_.size(); ++i) {
      appendU30(out, static_cast<std::uint32_t>(strings_[i].size() + 1));  // + NUL, as compilers do
      out.insert(out.end(), strings_[i].begin(), strings_[i].end());
      out.push_back(0);
    }
    appendU30(out, static_cast<std::uint32_t>(namespaces_.size()));
    for (std::size_t i = 1; i < namespaces_.size(); ++i) {
      out.push_back(namespaces_[i].kind);
      appendU30(out, namespaces_[i].name);
    }
    appendU30(out, 1);  // ns_set_count: none
    appendU30(out, static_cast<std::uint32_t>(multinames_.size()));
    for (std::size_t i = 1; i < multinames_.size(); ++i) {
      out.push_back(multinames_[i].kind);
      appendU30(out, multinames_[i].a);
      appendU30(out, multinames_[i].b);
    }

    // method_info: one per script, no parameters, no optional values.
    appendU30(out, static_cast<std::uint32_t>(bodies_.size()));
    for (std::size_t i = 0; i < bodies_.size(); ++i) {
      appendU30(out, 0);  // param_count
      appendU30(out, 0);  // return_type
      appendU30(out, 0);  // method name: none
      out.push_back(0);   // flags
    }

    appendU30(out, 0);  // metadata_count
    appendU30(out, 0);  // class_count (instance + class arrays stay empty)

    appendU30(out, static_cast<std::uint32_t>(bodies_.size()));
    for (std::size_t i = 0; i < bodies_.size(); ++i) {
      appendU30(out, static_cast<std::uint32_t>(i));  // script init method
      appendU30(out, 0);                              // trait_count
    }

    appendU30(out, static_cast<std::uint32_t>(bodies_.size()));
    for (std::size_t i = 0; i < bodies_.size(); ++i) {
      const auto& body = bodies_[i];
      appendU30(out, static_cast<std::uint32_t>(i));  // method index
      appendU30(out, body.max_stack);
      appendU30(out, body.local_count);
      appendU30(out, 0);  // init_scope_depth
      appendU30(out, 0);  // max_scope_depth
      appendU30(out, static_cast<std::uint32_t>(body.code.size()));
      out.insert(out.end(), body.code.begin(), body.code.end());
      appendU30(out, static_cast<std::uint32_t>(body.exceptions.size()));
      for (const auto& exception : body.exceptions) {
        appendU30(out, exception.from);
        appendU30(out, exception.to);
        appendU30(out, exception.target);
        appendU30(out, exception.exc_type);
        appendU30(out, exception.var_name);
      }
      appendU30(out, 0);  // trait_count
    }
    return out;
  }

 private:
  struct NamespaceEntry {
    std::uint8_t kind;
    std::uint32_t name;
  };
  struct MultinameEntry {
    std::uint8_t kind;
    std::uint32_t a;
    std::uint32_t b;
  };
  struct BodyEntry {
    std::uint32_t max_stack;
    std::uint32_t local_count;
    std::vector<std::uint8_t> code;
    std::vector<swf::ExceptionInfo> exceptions;
  };

  std::vector<std::string> strings_;
  std::vector<std::int32_t> integers_;
  std::vector<std::uint32_t> uintegers_;
  std::vector<double> doubles_;
  std::vector<NamespaceEntry> namespaces_;
  std::vector<MultinameEntry> multinames_;
  std::vector<BodyEntry> bodies_;
};

/// Everything a script needs to reach the global `trace`.
struct TraceHook {
  std::uint32_t qname{0};
};

TraceHook addTraceTo(AbcBuilder& builder) {
  const auto package = builder.addNamespace(0x16, builder.addString(""));
  const auto name = builder.addString("trace");
  return TraceHook{builder.addQName(package, name)};
}

std::optional<swf::AbcFile> parseAbc(const std::vector<std::uint8_t>& bytes,
                                     swf::Diagnostic* diagnostic = nullptr) {
  return swf::AbcFile::parse(bytes, diagnostic);
}

// --- tests -----------------------------------------------------------------

void testAtomEncoding() {
  const auto zero = Atom::makeInt(0);
  CHECK(zero.isInt());
  CHECK(zero.asInt() == 0);
  CHECK((zero.bits() & 7u) == 6u);

  const auto minus_one = Atom::makeInt(-1);
  CHECK(minus_one.isInt());
  CHECK(minus_one.asInt() == -1);
  CHECK((minus_one.bits() & 7u) == 6u);

  const auto minus_random = Atom::makeInt(-123456789);
  CHECK(minus_random.asInt() == -123456789);

  const auto max_int = Atom::makeInt(std::numeric_limits<std::int32_t>::max());
  CHECK(max_int.asInt() == std::numeric_limits<std::int32_t>::max());
  CHECK(max_int.isInt());

  const auto min_int = Atom::makeInt(std::numeric_limits<std::int32_t>::min());
  CHECK(min_int.asInt() == std::numeric_limits<std::int32_t>::min());
  CHECK(min_int.isInt());

  CHECK(Atom::makeInt(1).bits() != Atom::makeInt(2).bits());
  CHECK(!Atom::makeInt(3).isDouble());
  CHECK(!Atom::makeInt(3).isObject());
  CHECK(Atom::makeInt(3).isNumber());

  // Special constants keep their documented bit patterns.
  CHECK(Atom::null().bits() == 1u);
  CHECK(Atom::undefined().bits() == 4u);
  CHECK(Atom::boolean(false).bits() == 5u);
  CHECK(Atom::boolean(true).bits() == 13u);
  CHECK(Atom::null().isNull());
  CHECK(!Atom::null().isObject());
  CHECK(Atom::undefined().isUndefined());
  CHECK(Atom().isUndefined());  // default construction
  CHECK(Atom::boolean(true).isBool());
  CHECK(Atom::boolean(true).asBool());
  CHECK(!Atom::boolean(false).asBool());
  CHECK(!Atom::boolean(false).isNumber());

  const auto half = Atom::makeDouble(1.5);
  CHECK(half.isDouble());
  CHECK((half.bits() & 7u) == 7u);
  CHECK(half.asDouble() == 1.5);
  CHECK(half.toNumber() == 1.5);
  CHECK(!half.isInt());

  const auto pi = Atom::makeDouble(3.14159265358979);
  CHECK(std::fabs(pi.asDouble() - 3.14159265358979) < 1e-15);

  const auto nan = Atom::makeDouble(std::numeric_limits<double>::quiet_NaN());
  CHECK(std::isnan(nan.toNumber()));

  // Conversion helpers.
  CHECK(Atom::boolean(true).toNumber() == 1.0);
  CHECK(Atom::null().toNumber() == 0.0);
  CHECK(std::isnan(Atom::undefined().toNumber()));
  CHECK(Atom::makeDouble(3.9).toInt32() == 3);
  CHECK(Atom::makeDouble(-3.9).toInt32() == -3);
  CHECK(Atom::makeDouble(4294967297.0).toInt32() == 1);  // 2^32 + 1 wraps to 1
  CHECK(Atom::makeDouble(std::nan("")).toInt32() == 0);
  CHECK(Atom::boolean(false).toBoolean() == false);
  CHECK(Atom::makeInt(0).toBoolean() == false);
  CHECK(Atom::makeInt(-2).toBoolean() == true);
  CHECK(Atom::null().toBoolean() == false);
  CHECK(Atom::undefined().toBoolean() == false);
}

void testStringTable() {
  reflash::StringTable table;
  CHECK(table.size() == 0);

  const auto hello = table.intern("hello");
  const auto again = table.intern("hello");
  const auto world = table.intern("world");

  CHECK(hello == again);
  CHECK(hello != world);
  CHECK(hello != reflash::kInvalidStringId);
  CHECK(table.size() == 2);
  CHECK(table.view(hello) == "hello");
  CHECK(table.view(world) == "world");
  CHECK(table.find("hello") == hello);
  CHECK(table.find("absent") == reflash::kInvalidStringId);
  CHECK(table.view(reflash::kInvalidStringId).empty());
  CHECK(table.view(9999).empty());

  const auto empty = table.intern("");
  CHECK(empty != reflash::kInvalidStringId);
  CHECK(table.view(empty).empty());
  CHECK(table.find("") == empty);

  reflash::StringTable other;
  CHECK(other.intern("hello") == hello);  // ids depend only on insertion order

  // The global table is shared and stable.
  const auto global_id = reflash::globalStrings().intern("reflash.test.string");
  CHECK(reflash::globalStrings().intern("reflash.test.string") == global_id);
}

struct TestNode final : reflash::GCObject {
  TestNode() : GCObject(reflash::GcKind::Object) {}
  reflash::GCObject* child{nullptr};
  void traceChildren(std::vector<reflash::GCObject*>& out) const override {
    if (child != nullptr) {
      out.push_back(child);
    }
  }
};

void testGarbageCollector() {
  reflash::Heap heap;
  CHECK(heap.objectCount() == 0);

  auto* box = heap.allocate<reflash::DoubleBox>(2.5);
  CHECK(heap.objectCount() == 1);
  CHECK(box->value == 2.5);

  const std::vector<std::uintptr_t> rooted{reinterpret_cast<std::uintptr_t>(box) | 7u};
  CHECK(heap.collect(rooted) == 0);
  CHECK(heap.objectCount() == 1);

  CHECK(heap.collect(std::vector<std::uintptr_t>{}) == 1);
  CHECK(heap.objectCount() == 0);

  // Marking follows traceChildren, so an indirectly reachable object survives.
  auto* parent = heap.allocate<TestNode>();
  auto* child = heap.allocate<TestNode>();
  parent->child = child;
  CHECK(heap.objectCount() == 2);

  const std::vector<std::uintptr_t> parent_root{reinterpret_cast<std::uintptr_t>(parent) | 1u};
  CHECK(heap.collect(parent_root) == 0);
  CHECK(heap.objectCount() == 2);

  CHECK(heap.collect(std::vector<std::uintptr_t>{}) == 2);
  CHECK(heap.objectCount() == 0);

  // Non-pointer roots are ignored rather than dereferenced.
  const std::vector<std::uintptr_t> specials{Atom::null().bits(), Atom::undefined().bits(),
                                             Atom::boolean(false).bits(), Atom::boolean(true).bits(),
                                             Atom::makeInt(7).bits()};
  CHECK(heap.collect(specials) == 0);
}

void testAbcPrimitiveReaders() {
  {
    const std::vector<std::uint8_t> bytes{0xE5, 0x8E, 0x26};  // 624485
    swf::ByteReader reader{bytes};
    std::uint32_t value = 0;
    CHECK(swf::readU30(reader, value));
    CHECK(value == 624485u);
    CHECK(reader.remaining() == 0);
  }
  {
    const std::vector<std::uint8_t> bytes{0x80};  // truncated continuation
    swf::ByteReader reader{bytes};
    std::uint32_t value = 0;
    CHECK(!swf::readU30(reader, value));
  }
  {
    const std::vector<std::uint8_t> bytes{0xFF, 0xFF, 0xFF};
    swf::ByteReader reader{bytes};
    std::int32_t value = 0;
    CHECK(swf::readS24(reader, value));
    CHECK(value == -1);
  }
  {
    const std::vector<std::uint8_t> bytes{0x00, 0x01, 0x00};
    swf::ByteReader reader{bytes};
    std::int32_t value = 0;
    CHECK(swf::readS24(reader, value));
    CHECK(value == 256);
  }
  {
    const std::vector<std::uint8_t> bytes{0x00, 0x00, 0x80};  // -8388608
    swf::ByteReader reader{bytes};
    std::int32_t value = 0;
    CHECK(swf::readS24(reader, value));
    CHECK(value == -8388608);
  }
  {
    const std::vector<std::uint8_t> bytes{0x7F};
    swf::ByteReader reader{bytes};
    std::int32_t value = 0;
    CHECK(swf::readS32(reader, value));
    CHECK(value == -1);
  }
  {
    const std::vector<std::uint8_t> bytes{0xE8, 0x07};  // 1000
    swf::ByteReader reader{bytes};
    std::int32_t value = 0;
    CHECK(swf::readS32(reader, value));
    CHECK(value == 1000);
  }
  {
    const std::vector<std::uint8_t> bytes{0x98, 0x78};  // -1000
    swf::ByteReader reader{bytes};
    std::int32_t value = 0;
    CHECK(swf::readS32(reader, value));
    CHECK(value == -1000);
  }
  {
    std::vector<std::uint8_t> bytes;
    appendD64(bytes, 1.5);
    swf::ByteReader reader{bytes};
    double value = 0.0;
    CHECK(swf::readD64(reader, value));
    CHECK(value == 1.5);
    CHECK(bytes[7] == 0x3F);
  }
  {
    std::vector<std::uint8_t> bytes;
    appendU30(bytes, 6);
    const char text[] = "hello";
    bytes.insert(bytes.end(), text, text + 5);
    bytes.push_back(0);
    swf::ByteReader reader{bytes};
    std::string value;
    CHECK(swf::readAbcString(reader, value));
    CHECK(value == "hello");  // the trailing NUL is dropped
  }
}

void testAbcStructure() {
  AbcBuilder builder;
  const auto hook = addTraceTo(builder);
  Code code;
  code.op(Op::FindPropStrict).u30(hook.qname);
  code.op(Op::PushString).u30(builder.addString("structure"));
  code.op(Op::CallPropVoid).u30(hook.qname).u30(1);
  code.op(Op::ReturnVoid);
  builder.addScript(code, 2, 0);

  swf::Diagnostic diagnostic;
  const auto abc = parseAbc(builder.build(), &diagnostic);
  CHECK(abc.has_value());
  if (!abc) {
    std::fprintf(stderr, "  parse failed: %s (byte %zu)\n", diagnostic.message.c_str(),
                 diagnostic.offset);
    return;
  }

  CHECK(abc->minor_version == 16);
  CHECK(abc->major_version == 46);
  CHECK(abc->strings.size() >= 3);
  const bool has_trace = std::any_of(abc->strings.begin(), abc->strings.end(),
                                     [](const std::string& text) { return text == "trace"; });
  CHECK(has_trace);
  CHECK(abc->stringAt(abc->multinames[1].name) == "trace");
  CHECK(abc->namespaces.size() == 2);
  CHECK(abc->namespaces[1].kind == swf::NamespaceKind::PackageNamespace);
  CHECK(abc->multinames.size() == 2);
  CHECK(abc->multinames[1].kind == swf::MultinameKind::QName);
  CHECK(abc->multinameName(1) == "trace");
  CHECK(abc->methods.size() == 1);
  CHECK(abc->methods[0].param_types.empty());
  CHECK(abc->scripts.size() == 1);
  CHECK(abc->bodies.size() == 1);
  CHECK(abc->bodies[0].code.size() == code.bytes.size());
  CHECK(abc->bodyForMethod(0) == &abc->bodies[0]);
  CHECK(abc->bodyForMethod(1) == nullptr);
  CHECK(abc->instances.empty());
  CHECK(abc->classes.empty());

  // Truncated input is rejected rather than misparsed.
  auto truncated = builder.build();
  truncated.resize(truncated.size() / 2);
  swf::Diagnostic truncated_diagnostic;
  CHECK(!swf::AbcFile::parse(truncated, &truncated_diagnostic));
  CHECK(!truncated_diagnostic.message.empty());
  CHECK(!swf::AbcFile::parse(std::vector<std::uint8_t>{0x01}, nullptr).has_value());
}

void testHelloWorldScript() {
  AbcBuilder builder;
  const auto hook = addTraceTo(builder);
  const auto hello = builder.addString("Hello, ReFlash!");

  Code code;
  code.op(Op::FindPropStrict).u30(hook.qname);
  code.op(Op::PushString).u30(hello);
  code.op(Op::CallPropVoid).u30(hook.qname).u30(1);
  code.op(Op::ReturnVoid);
  const auto script = builder.addScript(code, 2, 0);

  const auto abc = parseAbc(builder.build());
  CHECK(abc.has_value());
  if (!abc) {
    return;
  }

  // The decoded IR is flat and branch operands are instruction indices.
  const auto verified = reflash::avm2::verifyAndDecode(*abc, abc->bodies[0]);
  CHECK(verified.has_value());
  if (verified) {
    CHECK(verified->insns.size() == 4);
    CHECK(verified->insns[0].op == raw(Op::FindPropStrict));
    CHECK(verified->insns[1].op == raw(Op::PushString));
    CHECK(verified->insns[2].op == raw(Op::CallPropVoid));
    CHECK(verified->insns[2].aux == 1);
    CHECK(verified->insns[3].op == raw(Op::ReturnVoid));
    CHECK(verified->max_depth == 2);
  }

  Vm vm{*abc};
  std::vector<std::string> traced;
  vm.setTraceSink([&traced](std::string_view line) { traced.emplace_back(line); });

  const auto result = vm.runScript(script);
  CHECK(result.status == RunStatus::Void);
  CHECK(result.message.empty());
  CHECK(traced.size() == 1);
  CHECK(!traced.empty() && traced[0] == "Hello, ReFlash!");
  CHECK(vm.traceLines().size() == 1);
}

void testSumLoop() {
  AbcBuilder builder;
  const auto hook = addTraceTo(builder);

  Code code;
  code.imm(0).op(Op::SetLocal0);  // sum = 0
  code.imm(1).op(Op::SetLocal1);  // i = 1
  const auto loop = code.here();
  code.op(Op::GetLocal1);  // i
  code.imm(10);
  const auto exit = code.branchTo(Op::IfGt);  // if i > 10 -> end
  code.op(Op::GetLocal0);                     // sum
  code.op(Op::GetLocal1);                     // i
  code.op(Op::Add);
  code.op(Op::SetLocal0);        // sum += i
  code.op(Op::InclocalI).u30(1); // i++
  const auto back = code.branchTo(Op::Jump);
  const auto end = code.here();
  code.patch(exit, end);
  code.patch(back, loop);

  code.op(Op::FindPropStrict).u30(hook.qname);
  code.op(Op::GetLocal0);
  code.op(Op::CallPropVoid).u30(hook.qname).u30(1);
  code.op(Op::GetLocal0);
  code.op(Op::ReturnValue);

  const auto script = builder.addScript(code, 2, 2);
  const auto abc = parseAbc(builder.build());
  CHECK(abc.has_value());
  if (!abc) {
    return;
  }

  const auto verified = reflash::avm2::verifyAndDecode(*abc, abc->bodies[0]);
  CHECK(verified.has_value());
  if (verified) {
    for (const auto& insn : verified->insns) {
      if (reflash::avm2::isBranch(insn.op)) {
        CHECK(insn.operand < verified->insns.size());  // resolved to an instruction index
      }
    }
  }

  Vm vm{*abc};
  const auto result = vm.runScript(script);
  CHECK(result.status == RunStatus::Returned);
  CHECK(result.value.isInt());
  CHECK(result.value.asInt() == 55);
  CHECK(vm.traceLines().size() == 1);
  CHECK(!vm.traceLines().empty() && vm.traceLines()[0] == "55");
}

void testThrownExceptionIsCaught() {
  AbcBuilder builder;
  const auto hook = addTraceTo(builder);

  Code code;
  code.op(Op::FindPropStrict).u30(hook.qname);
  code.op(Op::PushString).u30(builder.addString("before"));
  code.op(Op::CallPropVoid).u30(hook.qname).u30(1);
  code.op(Op::PushString).u30(builder.addString("boom"));
  code.op(Op::Throw);
  const auto handler = code.here();
  code.op(Op::FindPropStrict).u30(hook.qname);
  code.op(Op::Swap);  // stack is [exception, binding] -> [binding, exception]
  code.op(Op::CallPropVoid).u30(hook.qname).u30(1);
  code.op(Op::ReturnVoid);

  swf::ExceptionInfo exception;
  exception.from = 0;
  exception.to = static_cast<std::uint32_t>(handler);
  exception.target = static_cast<std::uint32_t>(handler);
  exception.exc_type = 0;
  exception.var_name = 0;
  const auto script = builder.addScript(code, 2, 0, {exception});

  const auto abc = parseAbc(builder.build());
  CHECK(abc.has_value());
  if (!abc) {
    return;
  }

  const auto verified = reflash::avm2::verifyAndDecode(*abc, abc->bodies[0]);
  CHECK(verified.has_value());
  if (verified) {
    CHECK(verified->exceptions.size() == 1);
    CHECK(verified->exceptions[0].target < verified->insns.size());
    CHECK(verified->exceptions[0].from == 0);
  }

  Vm vm{*abc};
  const auto result = vm.runScript(script);
  CHECK(result.status == RunStatus::Void);
  CHECK(vm.traceLines().size() == 2);
  if (vm.traceLines().size() == 2) {
    CHECK(vm.traceLines()[0] == "before");
    CHECK(vm.traceLines()[1] == "boom");
  }
}

void testUncaughtException() {
  AbcBuilder builder;
  Code code;
  code.op(Op::PushString).u30(builder.addString("unhandled"));
  code.op(Op::Throw);
  const auto script = builder.addScript(code, 1, 0);

  const auto abc = parseAbc(builder.build());
  CHECK(abc.has_value());
  if (!abc) {
    return;
  }
  Vm vm{*abc};
  const auto result = vm.runScript(script);
  CHECK(result.status == RunStatus::Threw);
  CHECK(result.message == "unhandled");

  // Unknown globals produce a catchable error value rather than a crash.
  AbcBuilder other_builder;
  const auto hook = addTraceTo(other_builder);
  Code missing;
  missing.op(Op::FindPropStrict).u30(hook.qname + 1000);  // out-of-range multiname index
  missing.op(Op::ReturnVoid);
  const auto other_script = other_builder.addScript(missing, 1, 0);
  const auto other_abc = parseAbc(other_builder.build());
  CHECK(other_abc.has_value());
  if (other_abc) {
    Vm other_vm{*other_abc};
    const auto other = other_vm.runScript(other_script);
    CHECK(other.status == RunStatus::Threw);
    CHECK(other.message.find("ReferenceError") != std::string::npos);
  }
}

void testVerifierRejectsBadMethods() {
  struct Case {
    const char* what;
    Code code;
    std::uint32_t max_stack;
    std::uint32_t local_count;
    const char* expected;
  };

  std::vector<Case> cases;

  {
    Code code;
    code.op(Op::Pop);  // nothing to pop
    code.op(Op::ReturnVoid);
    cases.push_back(Case{"stack underflow", code, 1, 0, "underflow"});
  }
  {
    Code code;
    code.op(Op::GetLocal).u30(5);  // local_count is 1
    code.op(Op::ReturnVoid);
    cases.push_back(Case{"local out of range", code, 1, 1, "out of range"});
  }
  {
    Code code;
    code.op(Op::GetLocal0);  // local_count is 0
    code.op(Op::Pop);
    code.op(Op::ReturnVoid);
    cases.push_back(Case{"implicit local out of range", code, 1, 0, "out of range"});
  }
  {
    Code code;
    code.op(Op::Jump).s24(1000);  // far past the end
    code.op(Op::ReturnVoid);
    cases.push_back(Case{"branch out of code", code, 1, 0, "outside the code"});
  }
  {
    Code code;
    code.op(Op::Jump).s24(1);  // lands inside the next instruction
    code.op(Op::PushByte).u8(1);
    code.op(Op::Pop);
    code.op(Op::ReturnVoid);
    cases.push_back(Case{"branch mid-instruction", code, 1, 0, "not an instruction boundary"});
  }
  {
    Code code;
    code.imm(1);
    code.imm(2);  // depth 2 > max_stack 1
    code.op(Op::Pop);
    code.op(Op::Pop);
    code.op(Op::ReturnVoid);
    cases.push_back(Case{"stack overflow", code, 1, 0, "overflow"});
  }
  {
    Code code;
    code.u8(0xFF);  // not an opcode this build decodes
    code.op(Op::ReturnVoid);
    cases.push_back(Case{"unknown opcode", code, 1, 0, "unknown opcode"});
  }
  {
    Code truncated;
    truncated.u8(static_cast<std::uint8_t>(raw(Op::PushString)));  // operand missing entirely
    cases.push_back(Case{"truncated operand", truncated, 1, 0, "truncated"});
  }
  {
    Code code;
    code.imm(1).op(Op::Pop);  // no return: control leaves the method
    cases.push_back(Case{"falls off the end", code, 1, 0, "falls off the end"});
  }

  for (const auto& test_case : cases) {
    AbcBuilder builder;
    const auto script = builder.addScript(test_case.code, test_case.max_stack,
                                          test_case.local_count);
    const auto abc = parseAbc(builder.build());
    CHECK(abc.has_value());
    if (!abc) {
      continue;
    }
    swf::Diagnostic diagnostic;
    const auto verified = reflash::avm2::verifyAndDecode(*abc, abc->bodies[0], &diagnostic);
    if (verified) {
      std::fprintf(stderr, "  verifier accepted a bad method: %s\n", test_case.what);
      CHECK(false);
      continue;
    }
    if (diagnostic.message.find(test_case.expected) == std::string::npos) {
      std::fprintf(stderr, "  %s: expected '%s' in '%s'\n", test_case.what, test_case.expected,
                   diagnostic.message.c_str());
      CHECK(false);
    }
    // And the VM surfaces the same rejection instead of executing.
    Vm vm{*abc};
    const auto result = vm.runScript(script);
    CHECK(result.status == RunStatus::Failed);
    CHECK(!result.message.empty());
  }
}

void testVerifierAcceptsWellFormedCode() {
  AbcBuilder builder;
  const auto hook = addTraceTo(builder);
  Code code;
  code.imm(3);
  code.op(Op::Dup);
  code.op(Op::Add);
  code.imm(2);
  code.op(Op::Multiply);
  code.op(Op::FindPropStrict).u30(hook.qname);
  code.op(Op::Swap);
  code.op(Op::CallPropVoid).u30(hook.qname).u30(1);
  code.op(Op::ReturnVoid);
  const auto script = builder.addScript(code, 3, 0);

  const auto abc = parseAbc(builder.build());
  CHECK(abc.has_value());
  if (!abc) {
    return;
  }
  swf::Diagnostic diagnostic;
  const auto verified = reflash::avm2::verifyAndDecode(*abc, abc->bodies[0], &diagnostic);
  CHECK(verified.has_value());
  if (!verified) {
    std::fprintf(stderr, "  unexpected rejection: %s\n", diagnostic.message.c_str());
    return;
  }
  CHECK(verified->max_depth == 2);

  Vm vm{*abc};
  const auto result = vm.runScript(script);
  CHECK(result.status == RunStatus::Void);
  CHECK(!vm.traceLines().empty() && vm.traceLines()[0] == "12");  // (3+3)*2
}

void testArithmeticAndLogic() {
  AbcBuilder builder;
  const auto hook = addTraceTo(builder);

  // trace(7 - 2, 3 * 4, 7 % 4, 1 << 4, -8 >> 1, -8 >>> 28, 5 & 3, 5 | 2, 5 ^ 1)
  Code code;
  code.op(Op::FindPropStrict).u30(hook.qname);
  code.imm(7).imm(2).op(Op::Subtract);
  code.imm(3).imm(4).op(Op::Multiply);
  code.imm(7).imm(4).op(Op::Modulo);
  code.imm(1).imm(4).op(Op::LShift);
  code.imm(-8).imm(1).op(Op::RShift);
  code.imm(-8).imm(28).op(Op::URShift);
  code.imm(5).imm(3).op(Op::BitAnd);
  code.imm(5).imm(2).op(Op::BitOr);
  code.imm(5).imm(1).op(Op::BitXor);
  code.op(Op::CallPropVoid).u30(hook.qname).u30(9);
  code.op(Op::ReturnVoid);
  // Nine results stay on the stack while the next pair is computed: peak = 11.
  const auto script = builder.addScript(code, 12, 0);

  const auto abc = parseAbc(builder.build());
  CHECK(abc.has_value());
  if (!abc) {
    return;
  }
  Vm vm{*abc};
  const auto result = vm.runScript(script);
  CHECK(result.status == RunStatus::Void);
  if (result.status != RunStatus::Void) {
    std::fprintf(stderr, "  arithmetic script: %s\n", result.message.c_str());
  }
  CHECK(!vm.traceLines().empty());
  if (!vm.traceLines().empty()) {
    CHECK(vm.traceLines()[0] == "5 12 3 16 -4 15 1 7 4");
  }
}

void testDoAbc2Tag() {
  AbcBuilder builder;
  const auto hook = addTraceTo(builder);
  Code code;
  code.op(Op::FindPropStrict).u30(hook.qname);
  code.op(Op::PushString).u30(builder.addString("from a DoABC2 tag"));
  code.op(Op::CallPropVoid).u30(hook.qname).u30(1);
  code.op(Op::ReturnVoid);
  builder.addScript(code, 2, 0);
  const auto abc_bytes = builder.build();

  std::vector<std::uint8_t> payload;
  payload.push_back(0x01);  // flags = 1 (LE u32)
  payload.push_back(0x00);
  payload.push_back(0x00);
  payload.push_back(0x00);
  const std::string name = "frame1";
  payload.insert(payload.end(), name.begin(), name.end());
  payload.push_back(0);
  payload.insert(payload.end(), abc_bytes.begin(), abc_bytes.end());

  swf::Diagnostic diagnostic;
  const auto tag = swf::parseDoAbcTagPayload(swf::TagCode::DoABC2, payload, &diagnostic);
  CHECK(tag.has_value());
  if (tag) {
    CHECK(tag->flags == 1);
    CHECK(tag->name == "frame1");
    CHECK(tag->abc.size() == abc_bytes.size());
  }

  const auto abc = swf::parseAbcFromTag(swf::TagCode::DoABC2, payload, &diagnostic);
  CHECK(abc.has_value());
  if (abc) {
    Vm vm{*abc};
    const auto result = vm.runScript(0);
    CHECK(result.status == RunStatus::Void);
    CHECK(!vm.traceLines().empty() && vm.traceLines()[0] == "from a DoABC2 tag");
  }

  // DoABC (72) carries the abcFile with no prologue.
  const auto direct = swf::parseAbcFromTag(swf::TagCode::DoABC, abc_bytes, &diagnostic);
  CHECK(direct.has_value());
  CHECK(!swf::parseAbcFromTag(swf::TagCode::ShowFrame, abc_bytes, &diagnostic).has_value());
  CHECK(diagnostic.message.find("DoABC") != std::string::npos);
}

int g_custom_calls = 0;

Atom custom_native(reflash::avm2::MethodEnv*, int, Atom*) {
  ++g_custom_calls;
  return Atom::makeInt(7);
}

void testVmHelpersAndGc() {
  AbcBuilder builder;
  Code code;
  code.imm(5).op(Op::Pop);
  code.op(Op::ReturnVoid);
  builder.addScript(code, 1, 0);

  const auto abc = parseAbc(builder.build());
  CHECK(abc.has_value());
  if (!abc) {
    return;
  }
  Vm vm{*abc};
  CHECK(vm.runScript(99).status == RunStatus::Failed);
  CHECK(vm.runMethod(0).status == RunStatus::Void);
  CHECK(vm.runMethod(42).status == RunStatus::Failed);

  // Boxing doubles and collecting with no live registers reclaims them.
  (void)Atom::makeDouble(1.25);
  vm.collectGarbage();
  (void)reflash::defaultHeap().objectCount();  // must not crash

  // Natives use the unified (MethodEnv*, argc, argv) convention.
  vm.defineNative("custom", custom_native);
  CHECK(g_custom_calls == 0);

  CHECK(reflash::avm2::atomToString(Atom::makeInt(-3)) == "-3");
  CHECK(reflash::avm2::atomToString(Atom::makeDouble(2.5)) == "2.5");
  CHECK(reflash::avm2::atomToString(Atom::makeDouble(55.0)) == "55");
  CHECK(reflash::avm2::atomToString(Atom::boolean(true)) == "true");
  CHECK(reflash::avm2::atomToString(Atom::null()) == "null");
  CHECK(reflash::avm2::atomToString(Atom::undefined()) == "undefined");
  CHECK(reflash::avm2::atomToString(Atom::makeDouble(std::nan(""))) == "NaN");
}

}  // namespace

int main() {
  std::printf("avm2 tests\n");

  testAtomEncoding();
  testStringTable();
  testGarbageCollector();
  testAbcPrimitiveReaders();
  testAbcStructure();
  testHelloWorldScript();
  testSumLoop();
  testThrownExceptionIsCaught();
  testUncaughtException();
  testVerifierRejectsBadMethods();
  testVerifierAcceptsWellFormedCode();
  testArithmeticAndLogic();
  testDoAbc2Tag();
  testVmHelpersAndGc();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d check(s) failed\n", g_failures);
    return 1;
  }
  std::printf("all checks passed\n");
  return 0;
}
