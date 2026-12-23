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
#include "support/abc_builder.h"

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

using reflash::test::AbcBuilder;
using reflash::test::Code;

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
