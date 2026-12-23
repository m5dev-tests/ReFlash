#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "avm/avm2/interp.h"
#include "avm/avm2/opcodes.h"
#include "avm/avm2/verify.h"
#include "core/atom.h"
#include "core/name.h"
#include "core/scriptobject.h"
#include "core/traits.h"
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
using reflash::avm2::Op;
using reflash::avm2::RunStatus;
using reflash::avm2::Vm;

std::uint16_t raw(Op op) { return reflash::avm2::toRaw(op); }

// --- bytecode assembler ----------------------------------------------------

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
    const bool done =
        (remaining == 0 && (byte & 0x40) == 0) || (remaining == -1 && (byte & 0x40) != 0);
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
  /// pushbyte for immediates in [-128, 127].
  Code& imm(std::int32_t value) {
    op(Op::PushByte);
    bytes.push_back(static_cast<std::uint8_t>(static_cast<std::int8_t>(value)));
    return *this;
  }
  Code& s(std::uint32_t pool_index) {  // pushstring
    op(Op::PushString);
    return u30(pool_index);
  }
  Code& d(std::uint32_t pool_index) {  // pushdouble
    op(Op::PushDouble);
    return u30(pool_index);
  }
  Code& callPropVoid(std::uint32_t multiname, std::uint32_t argc) {
    op(Op::CallPropVoid);
    u30(multiname);
    return u30(argc);
  }
  Code& callProp(std::uint32_t multiname, std::uint32_t argc) {
    op(Op::CallProperty);
    u30(multiname);
    return u30(argc);
  }
  Code& getProp(std::uint32_t multiname) {
    op(Op::GetProperty);
    return u30(multiname);
  }
  Code& setProp(std::uint32_t multiname) {
    op(Op::SetProperty);
    return u30(multiname);
  }
  /// getlex on a name.
  Code& getLex(std::uint32_t multiname) {
    op(Op::GetLex);
    return u30(multiname);
  }

  std::size_t here() const { return bytes.size(); }

  std::size_t branchTo(Op opcode) {
    op(opcode);
    const auto token = bytes.size();
    bytes.resize(token + 3, 0);
    return token;
  }
  /// Resolves a branch whose displacement is relative to the instruction end.
  void patch(std::size_t token, std::size_t target) {
    const auto delta = static_cast<std::int32_t>(target) - static_cast<std::int32_t>(token + 3);
    store24(token, delta);
  }
  /// Resolves a displacement relative to `base` (lookupswitch semantics).
  void patchRelative(std::size_t token, std::size_t base, std::size_t target) {
    store24(token, static_cast<std::int32_t>(target) - static_cast<std::int32_t>(base));
  }

  std::vector<std::uint8_t> bytes;

 private:
  void store24(std::size_t token, std::int32_t delta) {
    const auto bits = static_cast<std::uint32_t>(delta);
    bytes[token] = static_cast<std::uint8_t>(bits & 0xFF);
    bytes[token + 1] = static_cast<std::uint8_t>((bits >> 8) & 0xFF);
    bytes[token + 2] = static_cast<std::uint8_t>((bits >> 16) & 0xFF);
  }
};

// --- abcFile builder -------------------------------------------------------

class AbcBuilder {
 public:
  struct MethodSpec {
    std::uint32_t param_count{0};
    std::uint32_t max_stack{8};
    std::uint32_t local_count{1};  // includes `this` for instance methods
    std::vector<std::uint8_t> code;
    std::vector<swf::ExceptionInfo> exceptions;
  };

  struct TraitSpec {
    std::string name;
    swf::TraitKind kind{swf::TraitKind::Slot};
    std::uint32_t method{0};
    std::uint32_t disp_id{0};
    std::uint32_t slot_id{0};
    std::uint32_t vindex{0};
    swf::ConstantKind vkind{swf::ConstantKind::Int};
    std::uint32_t name_mn{0};  // filled by prepare()
  };

  struct ClassSpec {
    std::string name;
    std::string super;
    std::vector<TraitSpec> traits;
    std::uint32_t cinit{0};
    std::uint32_t iinit{0};
    std::uint8_t flags{0};
    std::uint32_t name_mn{0};   // filled by prepare()
    std::uint32_t super_mn{0};  // filled by prepare()
  };

  struct ScriptSpec {
    std::uint32_t init_method{0};
    std::vector<TraitSpec> traits;
  };

  AbcBuilder() {
    strings_.emplace_back();
    integers_.push_back(0);
    doubles_.push_back(0.0);
    namespaces_.push_back(NamespaceEntry{0x16, 0});
    multinames_.push_back(MultinameEntry{0x07, {0, 0}});
    methods_.push_back(MethodSpec{});  // index 0 is the "no method" sentinel
  }

  std::uint32_t addString(std::string_view text) {
    strings_.emplace_back(text);
    return static_cast<std::uint32_t>(strings_.size() - 1);
  }
  std::uint32_t addInt(std::int32_t value) {
    integers_.push_back(value);
    return static_cast<std::uint32_t>(integers_.size() - 1);
  }
  std::uint32_t addDouble(double value) {
    doubles_.push_back(value);
    return static_cast<std::uint32_t>(doubles_.size() - 1);
  }
  std::uint32_t addNamespace(std::uint8_t kind, std::uint32_t name) {
    namespaces_.push_back(NamespaceEntry{kind, name});
    return static_cast<std::uint32_t>(namespaces_.size() - 1);
  }
  std::uint32_t addQName(std::uint32_t ns, std::uint32_t name) {
    multinames_.push_back(MultinameEntry{0x07, {ns, name}});
    return static_cast<std::uint32_t>(multinames_.size() - 1);
  }
  /// Package QName for a plain name, as the compiler emits for public members.
  std::uint32_t qname(std::string_view name) {
    if (package_ns_ == 0) {
      package_ns_ = addNamespace(0x16, addString(""));
    }
    return addQName(package_ns_, addString(name));
  }
  /// MultinameL: the property name comes from the stack (`a[i]`).
  std::uint32_t multinameL() {
    if (package_ns_ == 0) {
      package_ns_ = addNamespace(0x16, addString(""));
    }
    if (multiname_l_ == 0) {
      const auto ns_set = addNamespaceSet();
      multinames_.push_back(MultinameEntry{0x1B, {ns_set}});
      multiname_l_ = static_cast<std::uint32_t>(multinames_.size() - 1);
    }
    return multiname_l_;
  }
  std::uint32_t addNamespaceSet() {
    namespace_sets_.push_back(std::vector<std::uint32_t>{package_ns_});
    return static_cast<std::uint32_t>(namespace_sets_.size() - 1);
  }

  std::uint32_t addMethod(MethodSpec spec) {
    methods_.push_back(spec);
    return static_cast<std::uint32_t>(methods_.size() - 1);
  }

  std::size_t addClass(ClassSpec spec) {
    classes_.push_back(std::move(spec));
    return classes_.size() - 1;
  }

  std::size_t addScript(ScriptSpec spec) {
    scripts_.push_back(std::move(spec));
    return scripts_.size() - 1;
  }

  /// Resolves every name the class/script tables need *before* the pools are
  /// written, because qname() appends to the pools.
  void prepare() {
    if (prepared_) {
      return;
    }
    prepared_ = true;
    for (auto& klass : classes_) {
      klass.name_mn = qname(klass.name);
      klass.super_mn = klass.super.empty() ? 0 : qname(klass.super);
      for (auto& trait : klass.traits) {
        trait.name_mn = qname(trait.name);
      }
    }
    for (auto& script : scripts_) {
      for (auto& trait : script.traits) {
        trait.name_mn = qname(trait.name);
      }
    }
  }

  std::vector<std::uint8_t> build() {
    prepare();
    std::vector<std::uint8_t> out{16, 0, 46, 0};

    appendU30(out, static_cast<std::uint32_t>(integers_.size()));
    for (std::size_t i = 1; i < integers_.size(); ++i) {
      appendS32(out, integers_[i]);
    }
    appendU30(out, 1);  // uint pool: none
    appendU30(out, static_cast<std::uint32_t>(doubles_.size()));
    for (std::size_t i = 1; i < doubles_.size(); ++i) {
      appendD64(out, doubles_[i]);
    }
    appendU30(out, static_cast<std::uint32_t>(strings_.size()));
    for (std::size_t i = 1; i < strings_.size(); ++i) {
      appendU30(out, static_cast<std::uint32_t>(strings_[i].size() + 1));
      out.insert(out.end(), strings_[i].begin(), strings_[i].end());
      out.push_back(0);
    }
    appendU30(out, static_cast<std::uint32_t>(namespaces_.size()));
    for (std::size_t i = 1; i < namespaces_.size(); ++i) {
      out.push_back(namespaces_[i].kind);
      appendU30(out, namespaces_[i].name);
    }
    appendU30(out, static_cast<std::uint32_t>(namespace_sets_.size() + 1));
    for (const auto& set : namespace_sets_) {
      appendU30(out, static_cast<std::uint32_t>(set.size()));
      for (const auto ns : set) {
        appendU30(out, ns);
      }
    }
    appendU30(out, static_cast<std::uint32_t>(multinames_.size()));
    for (std::size_t i = 1; i < multinames_.size(); ++i) {
      out.push_back(multinames_[i].kind);
      for (const auto field : multinames_[i].fields) {
        appendU30(out, field);
      }
    }

    // method_info
    appendU30(out, static_cast<std::uint32_t>(methods_.size() - 1));
    for (std::size_t i = 1; i < methods_.size(); ++i) {
      appendU30(out, methods_[i].param_count);
      appendU30(out, 0);  // return type: any
      for (std::uint32_t p = 0; p < methods_[i].param_count; ++p) {
        appendU30(out, 0);  // parameter type: any
      }
      appendU30(out, 0);  // name
      out.push_back(0);   // flags
    }

    appendU30(out, 0);  // metadata

    // instance_info[] then class_info[]
    appendU30(out, static_cast<std::uint32_t>(classes_.size()));
    for (const auto& klass : classes_) {
      appendU30(out, klass.name_mn);
      appendU30(out, klass.super_mn);
      out.push_back(klass.flags);
      appendU30(out, 0);  // interfaces
      appendU30(out, klass.iinit);
      appendTraits(out, klass.traits);
    }
    for (const auto& klass : classes_) {
      appendU30(out, klass.cinit);
      appendTraits(out, {});  // no static traits in these tests
    }

    // script_info[]
    appendU30(out, static_cast<std::uint32_t>(scripts_.size()));
    for (const auto& script : scripts_) {
      appendU30(out, script.init_method);
      appendTraits(out, script.traits);
    }

    // method_body_info[] for every method that has code
    std::size_t body_count = 0;
    for (std::size_t i = 1; i < methods_.size(); ++i) {
      if (!methods_[i].code.empty()) {
        ++body_count;
      }
    }
    appendU30(out, static_cast<std::uint32_t>(body_count));
    for (std::size_t i = 1; i < methods_.size(); ++i) {
      const auto& method = methods_[i];
      if (method.code.empty()) {
        continue;
      }
      appendU30(out, static_cast<std::uint32_t>(i));
      appendU30(out, method.max_stack);
      appendU30(out, method.local_count);
      appendU30(out, 0);  // init_scope_depth
      appendU30(out, 0);  // max_scope_depth
      appendU30(out, static_cast<std::uint32_t>(method.code.size()));
      out.insert(out.end(), method.code.begin(), method.code.end());
      appendU30(out, static_cast<std::uint32_t>(method.exceptions.size()));
      for (const auto& exception : method.exceptions) {
        appendU30(out, exception.from);
        appendU30(out, exception.to);
        appendU30(out, exception.target);
        appendU30(out, exception.exc_type);
        appendU30(out, exception.var_name);
      }
      appendU30(out, 0);  // traits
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
    std::vector<std::uint32_t> fields;
  };

  void appendTraits(std::vector<std::uint8_t>& out, const std::vector<TraitSpec>& traits) {
    appendU30(out, static_cast<std::uint32_t>(traits.size()));
    for (const auto& trait : traits) {
      appendU30(out, trait.name_mn);
      out.push_back(static_cast<std::uint8_t>(static_cast<std::uint8_t>(trait.kind) & 0x0F));
      switch (trait.kind) {
        case swf::TraitKind::Slot:
        case swf::TraitKind::Const:
          appendU30(out, trait.slot_id);
          appendU30(out, 0);  // type name
          appendU30(out, trait.vindex);
          if (trait.vindex != 0) {
            out.push_back(static_cast<std::uint8_t>(trait.vkind));
          }
          break;
        default:
          appendU30(out, trait.disp_id);
          appendU30(out, trait.method);
          break;
      }
    }
  }

  std::vector<std::string> strings_;
  std::vector<std::int32_t> integers_;
  std::vector<double> doubles_;
  std::vector<NamespaceEntry> namespaces_;
  std::vector<std::vector<std::uint32_t>> namespace_sets_;
  std::vector<MultinameEntry> multinames_;
  std::vector<MethodSpec> methods_;
  std::vector<ClassSpec> classes_;
  std::vector<ScriptSpec> scripts_;
  std::uint32_t package_ns_{0};
  std::uint32_t multiname_l_{0};
  bool prepared_{false};
};

/// Parses ABC bytes into a Vm and returns a ready VM plus its script count.
struct Harness {
  std::optional<swf::AbcFile> abc;
  std::unique_ptr<Vm> vm;
  std::vector<std::string> trace;

  bool build(const std::vector<std::uint8_t>& bytes) {
    swf::Diagnostic diagnostic;
    abc = swf::AbcFile::parse(bytes, &diagnostic);
    if (!abc) {
      std::fprintf(stderr, "  abc parse failed: %s (byte %zu)\n", diagnostic.message.c_str(),
                   diagnostic.offset);
      return false;
    }
    vm = std::make_unique<Vm>(*abc);
    vm->setTraceSink([this](std::string_view line) { trace.emplace_back(line); });
    return true;
  }
};

}  // namespace

namespace {

using reflash::avm2::ArrayObject;
using reflash::avm2::ClassObject;
using reflash::avm2::ScriptObject;

void expectTrace(const Harness& harness, const std::vector<std::string>& expected) {
  if (harness.trace.size() != expected.size()) {
    std::fprintf(stderr, "  trace count %zu, expected %zu\n", harness.trace.size(), expected.size());
    for (const auto& line : harness.trace) {
      std::fprintf(stderr, "    got: %s\n", line.c_str());
    }
    CHECK(false);
    return;
  }
  for (std::size_t i = 0; i < expected.size(); ++i) {
    if (harness.trace[i] != expected[i]) {
      std::fprintf(stderr, "  trace[%zu] = '%s', expected '%s'\n", i, harness.trace[i].c_str(),
                   expected[i].c_str());
      CHECK(false);
    }
  }
}

bool runScriptOk(Harness& harness, std::size_t script, const char* what) {
  const auto result = harness.vm->runScript(script);
  if (result.status != RunStatus::Void) {
    std::fprintf(stderr, "  %s script: %s\n", what, result.message.c_str());
    CHECK(false);
    return false;
  }
  return true;
}

// 1. Object dynamic properties, hasOwnProperty, delete, prototype fallback.
void testObjectModel() {
  AbcBuilder builder;
  const auto trace = builder.qname("trace");
  const auto has_own = builder.qname("hasOwnProperty");
  const auto to_string = builder.qname("toString");
  const auto px = builder.qname("x");
  const auto py = builder.qname("y");
  const auto s_x = builder.addString("x");
  const auto s_nope = builder.addString("nope");

  Code code;
  code.op(Op::NewObject).u30(0);
  code.op(Op::SetLocal).u30(1);
  code.op(Op::GetLocal).u30(1).imm(41);
  code.setProp(px);
  code.op(Op::GetLocal).u30(1);
  code.op(Op::GetLocal).u30(1).getProp(px).op(Op::Increment);
  code.setProp(py);

  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(1).getProp(px);
  code.op(Op::GetLocal).u30(1).getProp(py);
  code.callPropVoid(trace, 2);

  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(1).s(s_x).callProp(has_own, 1);
  code.op(Op::GetLocal).u30(1).s(s_nope).callProp(has_own, 1);
  code.callPropVoid(trace, 2);

  code.op(Op::GetLocal).u30(1).op(Op::DeleteProperty).u30(px).op(Op::Pop);
  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(1).s(s_x).callProp(has_own, 1);
  code.callPropVoid(trace, 1);

  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(1).callProp(to_string, 0);
  code.callPropVoid(trace, 1);
  code.op(Op::ReturnVoid);

  const auto script = builder.addScript({builder.addMethod({0, 4, 2, code.bytes, {}}), {}});
  Harness harness;
  if (!harness.build(builder.build())) {
    return;
  }
  if (runScriptOk(harness, script, "object model")) {
    expectTrace(harness, {"41 42", "true false", "false", "[object Object]"});
  }
  harness.vm->collectGarbage();
}

// 2. Array literal, numeric indexing, push/pop/join/slice/indexOf.
void testArrayNatives() {
  AbcBuilder builder;
  const auto trace = builder.qname("trace");
  const auto length = builder.qname("length");
  const auto push_m = builder.qname("push");
  const auto pop_m = builder.qname("pop");
  const auto join_m = builder.qname("join");
  const auto slice_m = builder.qname("slice");
  const auto index_of = builder.qname("indexOf");
  const auto dynamic = builder.multinameL();

  Code code;
  code.imm(10).imm(20).imm(30).op(Op::NewArray).u30(3);
  code.op(Op::SetLocal).u30(1);

  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(1).getProp(length);
  code.callPropVoid(trace, 1);

  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(1).imm(0).getProp(dynamic);
  code.op(Op::GetLocal).u30(1).imm(2).getProp(dynamic);
  code.callPropVoid(trace, 2);

  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(1).imm(40).callProp(push_m, 1);
  code.callPropVoid(trace, 1);

  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(1).s(builder.addString("-")).callProp(join_m, 1);
  code.callPropVoid(trace, 1);

  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(1).imm(20).callProp(index_of, 1);
  code.callPropVoid(trace, 1);

  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(1).imm(1).imm(3).callProp(slice_m, 2);
  code.s(builder.addString(",")).callProp(join_m, 1);
  code.callPropVoid(trace, 1);

  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(1).callProp(pop_m, 0);
  code.op(Op::GetLocal).u30(1).getProp(length);
  code.callPropVoid(trace, 2);

  code.op(Op::GetLocal).u30(1).imm(0).imm(99);
  code.op(Op::SetProperty).u30(dynamic);
  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(1).imm(0).getProp(dynamic);
  code.callPropVoid(trace, 1);
  code.op(Op::ReturnVoid);

  const auto script = builder.addScript({builder.addMethod({0, 8, 2, code.bytes, {}}), {}});
  Harness harness;
  if (!harness.build(builder.build())) {
    return;
  }
  if (runScriptOk(harness, script, "array")) {
    expectTrace(harness, {"3", "10 30", "4", "10-20-30-40", "1", "20,30", "40 3", "99"});
  }
}

}  // namespace

namespace {

// 3. String concatenation and String methods.
void testStringNatives() {
  AbcBuilder builder;
  const auto trace = builder.qname("trace");
  const auto upper = builder.qname("toUpperCase");
  const auto lower = builder.qname("toLowerCase");
  const auto split_m = builder.qname("split");
  const auto join_m = builder.qname("join");
  const auto substring_m = builder.qname("substring");
  const auto substr_m = builder.qname("substr");
  const auto index_of = builder.qname("indexOf");
  const auto length = builder.qname("length");
  const auto from_char_code = builder.qname("fromCharCode");

  Code code;
  code.op(Op::FindPropStrict).u30(trace);
  code.s(builder.addString("Hello")).s(builder.addString(" ")).op(Op::Add);
  code.s(builder.addString("ReFlash")).op(Op::Add);
  code.callPropVoid(trace, 1);

  code.op(Op::FindPropStrict).u30(trace);
  code.s(builder.addString("hello")).callProp(upper, 0);
  code.callPropVoid(trace, 1);

  code.op(Op::FindPropStrict).u30(trace);
  code.s(builder.addString("HeLLo")).callProp(lower, 0);
  code.callPropVoid(trace, 1);

  code.op(Op::FindPropStrict).u30(trace);
  code.s(builder.addString("a,b,c")).s(builder.addString(",")).callProp(split_m, 1);
  code.callPropVoid(trace, 1);

  code.op(Op::FindPropStrict).u30(trace);
  code.s(builder.addString("a,b,c"))
      .s(builder.addString(","))
      .callProp(split_m, 1)
      .s(builder.addString("|"))
      .callProp(join_m, 1);
  code.callPropVoid(trace, 1);

  code.op(Op::FindPropStrict).u30(trace);
  code.s(builder.addString("abcdef")).imm(1).imm(4).callProp(substring_m, 2);
  code.callPropVoid(trace, 1);

  code.op(Op::FindPropStrict).u30(trace);
  code.s(builder.addString("abcdef")).imm(2).imm(2).callProp(substr_m, 2);
  code.callPropVoid(trace, 1);

  code.op(Op::FindPropStrict).u30(trace);
  code.s(builder.addString("abcdef")).s(builder.addString("cd")).callProp(index_of, 1);
  code.callPropVoid(trace, 1);

  code.op(Op::FindPropStrict).u30(trace);
  code.s(builder.addString("abcdef")).getProp(length);
  code.callPropVoid(trace, 1);

  code.op(Op::FindPropStrict).u30(trace);
  code.getLex(builder.qname("String"));
  code.imm(82).imm(70).callProp(from_char_code, 2);
  code.callPropVoid(trace, 1);
  code.op(Op::ReturnVoid);

  const auto script = builder.addScript({builder.addMethod({0, 8, 1, code.bytes, {}}), {}});
  Harness harness;
  if (!harness.build(builder.build())) {
    return;
  }
  if (runScriptOk(harness, script, "string")) {
    expectTrace(harness, {"Hello ReFlash", "HELLO", "hello", "a,b,c", "a|b|c", "bcd", "cd", "2",
                          "6", "RF"});
  }
}

// 4. Math functions/constants and Number.toFixed.
void testMathAndNumber() {
  AbcBuilder builder;
  const auto trace = builder.qname("trace");
  const auto sqrt_m = builder.qname("sqrt");
  const auto floor_m = builder.qname("floor");
  const auto sin_m = builder.qname("sin");
  const auto pi = builder.qname("PI");
  const auto to_fixed = builder.qname("toFixed");
  const auto number_to_string = builder.qname("toString");
  const auto math = builder.qname("Math");

  Code code;
  code.op(Op::FindPropStrict).u30(trace);
  code.getLex(math).getProp(sqrt_m).imm(16).op(Op::Call).u30(1);
  code.getLex(math).getProp(floor_m).d(builder.addDouble(2.7)).op(Op::Call).u30(1);
  code.getLex(math).getProp(sin_m).imm(0).op(Op::Call).u30(1);
  code.getLex(math).getProp(pi);
  code.callPropVoid(trace, 4);

  code.op(Op::FindPropStrict).u30(trace);
  code.d(builder.addDouble(3.14159)).imm(2).callProp(to_fixed, 1);
  code.callPropVoid(trace, 1);

  code.op(Op::FindPropStrict).u30(trace);
  code.imm(7).callProp(number_to_string, 0);
  code.callPropVoid(trace, 1);
  code.op(Op::ReturnVoid);

  const auto script = builder.addScript({builder.addMethod({0, 8, 1, code.bytes, {}}), {}});
  Harness harness;
  if (!harness.build(builder.build())) {
    return;
  }
  if (runScriptOk(harness, script, "math")) {
    expectTrace(harness, {"4 2 0 3.14159265358979", "3.14", "7"});
  }
}

// 5. Date construction and getters.
void testDate() {
  AbcBuilder builder;
  const auto trace = builder.qname("trace");
  const auto date = builder.qname("Date");
  const auto get_time = builder.qname("getTime");
  const auto get_year = builder.qname("getFullYear");
  const auto get_month = builder.qname("getMonth");
  const auto get_date = builder.qname("getDate");
  const auto get_hours = builder.qname("getHours");
  const auto get_minutes = builder.qname("getMinutes");
  const auto get_seconds = builder.qname("getSeconds");
  const auto get_ms = builder.qname("getMilliseconds");
  const double epoch = 1700000000000.0;  // 2023-11-14T22:13:20Z

  Code code;
  code.getLex(date).d(builder.addDouble(epoch)).op(Op::Construct).u30(1);
  code.op(Op::SetLocal).u30(1);

  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(1).callProp(get_time, 0);
  code.callPropVoid(trace, 1);

  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(1).callProp(get_year, 0);
  code.op(Op::GetLocal).u30(1).callProp(get_month, 0);
  code.op(Op::GetLocal).u30(1).callProp(get_date, 0);
  code.op(Op::GetLocal).u30(1).callProp(get_hours, 0);
  code.op(Op::GetLocal).u30(1).callProp(get_minutes, 0);
  code.op(Op::GetLocal).u30(1).callProp(get_seconds, 0);
  code.op(Op::GetLocal).u30(1).callProp(get_ms, 0);
  code.callPropVoid(trace, 7);
  code.op(Op::ReturnVoid);

  const auto script = builder.addScript({builder.addMethod({0, 9, 2, code.bytes, {}}), {}});
  Harness harness;
  if (!harness.build(builder.build())) {
    return;
  }
  if (runScriptOk(harness, script, "date")) {
    expectTrace(harness, {"1700000000000", "2023 10 14 22 13 20 0"});
  }
}

}  // namespace

namespace {

// 6. newfunction closures plus Function.call / Function.apply.
void testClosures() {
  AbcBuilder builder;
  const auto trace = builder.qname("trace");
  const auto call_m = builder.qname("call");
  const auto apply_m = builder.qname("apply");
  const auto value = builder.qname("value");

  Code add_one;
  add_one.op(Op::GetLocal).u30(1).op(Op::Increment).op(Op::ReturnValue);
  const auto m_add_one = builder.addMethod({1, 3, 2, add_one.bytes, {}});

  Code this_value;
  this_value.op(Op::GetLocal).u30(0).getProp(value).op(Op::ReturnValue);
  const auto m_this_value = builder.addMethod({0, 3, 1, this_value.bytes, {}});

  Code multiply;
  multiply.op(Op::GetLocal).u30(1).op(Op::GetLocal).u30(2).op(Op::Multiply).op(Op::ReturnValue);
  const auto m_multiply = builder.addMethod({2, 3, 3, multiply.bytes, {}});

  Code code;
  code.op(Op::NewFunction).u30(m_add_one);
  code.op(Op::SetLocal).u30(1);
  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(1).imm(41).op(Op::Call).u30(1);
  code.callPropVoid(trace, 1);

  code.s(builder.addString("value")).imm(5).op(Op::NewObject).u30(1);
  code.op(Op::SetLocal).u30(2);
  code.op(Op::NewFunction).u30(m_this_value);
  code.op(Op::SetLocal).u30(3);

  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(3).op(Op::GetLocal).u30(2).callProp(call_m, 1);
  code.callPropVoid(trace, 1);

  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(3).op(Op::GetLocal).u30(2).op(Op::PushNull).callProp(apply_m, 2);
  code.callPropVoid(trace, 1);

  code.op(Op::NewFunction).u30(m_multiply);
  code.op(Op::SetLocal).u30(1);
  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(1).op(Op::PushNull).imm(3).imm(4).op(Op::NewArray).u30(2);
  code.callProp(apply_m, 2);
  code.callPropVoid(trace, 1);
  code.op(Op::ReturnVoid);

  const auto script = builder.addScript({builder.addMethod({0, 8, 4, code.bytes, {}}), {}});
  Harness harness;
  if (!harness.build(builder.build())) {
    return;
  }
  if (runScriptOk(harness, script, "closure")) {
    expectTrace(harness, {"42", "5", "5", "12"});
  }
}

// 7. for-in style enumeration: hasnext2, nextname, nextvalue.
void testEnumeration() {
  AbcBuilder builder;
  const auto trace = builder.qname("trace");

  Code code;
  code.imm(5).imm(6).op(Op::NewArray).u30(2);
  code.op(Op::SetLocal).u30(1);
  code.imm(0).op(Op::SetLocal).u30(2);

  for (int i = 0; i < 2; ++i) {
    code.op(Op::HasNext2).u30(1).u30(2).op(Op::Pop);
    code.op(Op::FindPropStrict).u30(trace);
    code.op(Op::GetLocal).u30(1).op(Op::GetLocal).u30(2).op(Op::NextName);
    code.op(Op::GetLocal).u30(1).op(Op::GetLocal).u30(2).op(Op::NextValue);
    code.callPropVoid(trace, 2);
  }
  code.op(Op::HasNext2).u30(1).u30(2);
  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::Swap);
  code.callPropVoid(trace, 1);
  code.op(Op::ReturnVoid);

  const auto script = builder.addScript({builder.addMethod({0, 8, 3, code.bytes, {}}), {}});
  Harness harness;
  if (!harness.build(builder.build())) {
    return;
  }
  if (runScriptOk(harness, script, "enumeration")) {
    expectTrace(harness, {"0 5", "1 6", "false"});
  }
}

}  // namespace

namespace {

// 8. Classes: inheritance, constructsuper, slots, virtual dispatch, lookupswitch.
void testClassesAndSwitch() {
  AbcBuilder builder;
  const auto trace = builder.qname("trace");
  const auto p_legs = builder.qname("legs");
  const auto p_name = builder.qname("name");
  const auto m_describe = builder.qname("describe");
  const auto mn_label = builder.qname("label");
  const auto c_animal = builder.qname("Animal");
  const auto c_bird = builder.qname("Bird");
  const auto c_counter = builder.qname("Counter");

  Code animal_init;
  animal_init.op(Op::GetLocal).u30(0).op(Op::GetLocal).u30(1).setProp(p_name).op(Op::ReturnVoid);
  const auto m_animal_init = builder.addMethod({1, 3, 2, animal_init.bytes, {}});

  Code animal_describe;
  animal_describe.op(Op::GetLocal).u30(0).getProp(p_name);
  animal_describe.s(builder.addString(":")).op(Op::Add);
  animal_describe.op(Op::GetLocal).u30(0).getProp(p_legs).op(Op::Add);
  animal_describe.op(Op::ReturnValue);
  const auto m_animal_describe = builder.addMethod({0, 6, 1, animal_describe.bytes, {}});

  Code bird_init;
  bird_init.op(Op::GetLocal).u30(0).s(builder.addString("tweety"));
  bird_init.op(Op::ConstructSuper).u30(1).op(Op::ReturnVoid);
  const auto m_bird_init = builder.addMethod({0, 3, 1, bird_init.bytes, {}});

  Code bird_describe;
  bird_describe.s(builder.addString("bird:"));
  bird_describe.op(Op::GetLocal).u30(0).getProp(p_legs).op(Op::Add);
  bird_describe.op(Op::ReturnValue);
  const auto m_bird_describe = builder.addMethod({0, 4, 1, bird_describe.bytes, {}});

  Code counter_init;
  counter_init.op(Op::ReturnVoid);
  const auto m_counter_init = builder.addMethod({0, 2, 1, counter_init.bytes, {}});

  Code label_code;
  label_code.op(Op::GetLocal).u30(1);
  const auto switch_start = label_code.here();
  label_code.op(Op::LookupSwitch);
  const auto default_token = label_code.here();
  label_code.s24(0);
  label_code.u30(2);
  const auto case0_token = label_code.here();
  label_code.s24(0);
  const auto case1_token = label_code.here();
  label_code.s24(0);
  const auto zero_at = label_code.here();
  label_code.s(builder.addString("zeroval"));
  label_code.op(Op::ReturnValue);
  const auto one_at = label_code.here();
  label_code.s(builder.addString("oneval"));
  label_code.op(Op::ReturnValue);
  const auto many_at = label_code.here();
  label_code.s(builder.addString("manyval"));
  label_code.op(Op::ReturnValue);
  label_code.patchRelative(default_token, switch_start, many_at);
  label_code.patchRelative(case0_token, switch_start, zero_at);
  label_code.patchRelative(case1_token, switch_start, one_at);
  const auto m_label = builder.addMethod({1, 3, 2, label_code.bytes, {}});

  AbcBuilder::ClassSpec animal;
  animal.name = "Animal";
  animal.iinit = m_animal_init;
  animal.traits = {
      {"legs", swf::TraitKind::Slot, 0, 0, 1, builder.addInt(4), swf::ConstantKind::Int},
      {"name", swf::TraitKind::Slot, 0, 0, 2, 0, swf::ConstantKind::Int},
      {"describe", swf::TraitKind::Method, m_animal_describe, 0, 0, 0, swf::ConstantKind::Int},
  };
  builder.addClass(animal);

  AbcBuilder::ClassSpec bird;
  bird.name = "Bird";
  bird.super = "Animal";
  bird.iinit = m_bird_init;
  bird.traits = {
      {"describe", swf::TraitKind::Method, m_bird_describe, 0, 0, 0, swf::ConstantKind::Int},
  };
  builder.addClass(bird);

  AbcBuilder::ClassSpec counter;
  counter.name = "Counter";
  counter.iinit = m_counter_init;
  counter.traits = {
      {"label", swf::TraitKind::Method, m_label, 0, 0, 0, swf::ConstantKind::Int},
  };
  builder.addClass(counter);

  Code code;
  code.getLex(c_animal).s(builder.addString("rex")).op(Op::Construct).u30(1);
  code.op(Op::SetLocal).u30(1);

  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(1).callProp(m_describe, 0);
  code.op(Op::GetLocal).u30(1).getProp(p_legs);
  code.callPropVoid(trace, 2);

  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(1).op(Op::GetSlot).u30(0);
  code.callPropVoid(trace, 1);

  code.op(Op::GetLocal).u30(1).imm(2).op(Op::SetSlot).u30(0);
  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(1).getProp(p_legs);
  code.callPropVoid(trace, 1);

  code.getLex(c_bird).op(Op::Construct).u30(0);
  code.op(Op::SetLocal).u30(2);
  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(2).callProp(m_describe, 0);
  code.op(Op::GetLocal).u30(2).getProp(p_name);
  code.callPropVoid(trace, 2);

  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(2).getLex(c_animal).op(Op::InstanceOf);
  code.op(Op::GetLocal).u30(2).getLex(c_bird).op(Op::InstanceOf);
  code.callPropVoid(trace, 2);

  code.getLex(c_counter).op(Op::Construct).u30(0);
  code.op(Op::SetLocal).u30(3);
  code.op(Op::FindPropStrict).u30(trace);
  code.op(Op::GetLocal).u30(3).imm(0).callProp(mn_label, 1);
  code.op(Op::GetLocal).u30(3).imm(1).callProp(mn_label, 1);
  code.op(Op::GetLocal).u30(3).imm(5).callProp(mn_label, 1);
  code.callPropVoid(trace, 3);
  code.op(Op::ReturnVoid);

  const auto script = builder.addScript({builder.addMethod({0, 8, 4, code.bytes, {}}), {}});
  Harness harness;
  if (!harness.build(builder.build())) {
    return;
  }
  if (runScriptOk(harness, script, "class")) {
    expectTrace(harness, {"rex:4 4", "4", "2", "bird:4 tweety", "true true",
                          "zeroval oneval manyval"});
  }

  CHECK(harness.vm->findClass("Animal") != nullptr);
  ClassObject* bird_class = harness.vm->findClass("Bird");
  CHECK(bird_class != nullptr && bird_class->baseClass() == harness.vm->findClass("Animal"));
  harness.vm->collectGarbage();
}

}  // namespace

int main() {
  std::printf("avm2 natives tests\n");
  testObjectModel();
  testArrayNatives();
  testStringNatives();
  testMathAndNumber();
  testDate();
  testClosures();
  testEnumeration();
  testClassesAndSwitch();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d check(s) failed\n", g_failures);
    return 1;
  }
  std::printf("all checks passed\n");
  return 0;
}
