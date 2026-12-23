#include "avm/avm2/interp.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <optional>
#include <string>

namespace reflash::avm2 {
namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

bool isString(Atom value) {
  return value.isObject() && value.asObject()->kind == GcKind::String;
}

std::string_view stringOf(Atom value) {
  if (!isString(value)) {
    return {};
  }
  return globalStrings().view(static_cast<const StringObject*>(value.asObject())->id);
}

std::string formatDouble(double value) {
  if (std::isnan(value)) {
    return "NaN";
  }
  if (std::isinf(value)) {
    return value < 0 ? "-Infinity" : "Infinity";
  }
  if (value == 0.0) {
    return "0";
  }
  char buffer[40];
  std::snprintf(buffer, sizeof(buffer), "%.15g", value);
  return buffer;
}

/// Keeps integral results as int atoms so `1 + 1` stays an int, like AVM2's
/// integer fast paths; everything else becomes a boxed double.
Atom makeNumber(double value) {
  if (std::isfinite(value) && std::trunc(value) == value && value >= -2147483648.0 &&
      value <= 2147483647.0) {
    return Atom::makeInt(static_cast<std::int32_t>(value));
  }
  return Atom::makeDouble(value);
}

Atom makeUnsigned(std::uint32_t value) {
  if (value <= 0x7FFFFFFFu) {
    return Atom::makeInt(static_cast<std::int32_t>(value));
  }
  return Atom::makeDouble(static_cast<double>(value));
}

std::int32_t wrapInt(std::int64_t value) {
  return static_cast<std::int32_t>(static_cast<std::uint32_t>(value));
}

bool strictEquals(Atom a, Atom b) {
  if (a.isNumber() && b.isNumber()) {
    return a.toNumber() == b.toNumber();
  }
  if (a.isBool() && b.isBool()) {
    return a.asBool() == b.asBool();
  }
  if (isString(a) && isString(b)) {
    return stringOf(a) == stringOf(b);
  }
  if (a.isNull() || b.isNull()) {
    return a.isNull() && b.isNull();
  }
  if (a.isUndefined() || b.isUndefined()) {
    return a.isUndefined() && b.isUndefined();
  }
  return a.bits() == b.bits();
}

bool looseEquals(Atom a, Atom b) {
  if (a.isNull() || a.isUndefined()) {
    return b.isNull() || b.isUndefined();
  }
  if (b.isNull() || b.isUndefined()) {
    return false;
  }
  if (a.isNumber() && b.isNumber()) {
    return a.toNumber() == b.toNumber();
  }
  if (isString(a) && isString(b)) {
    return stringOf(a) == stringOf(b);
  }
  if (isString(a) || isString(b)) {
    return a.toNumber() == b.toNumber();  // NaN compares false, as in AS3
  }
  return strictEquals(a, b);
}

/// Relational compare returning -1/0/1, or nullopt when NaN is involved.
std::optional<int> compareValues(Atom a, Atom b) {
  if (isString(a) && isString(b)) {
    const int result = stringOf(a).compare(stringOf(b));
    return result < 0 ? -1 : (result > 0 ? 1 : 0);
  }
  const double left = a.toNumber();
  const double right = b.toNumber();
  if (std::isnan(left) || std::isnan(right)) {
    return std::nullopt;
  }
  if (left < right) {
    return -1;
  }
  return left > right ? 1 : 0;
}

Atom typeofAtom(Atom value) {
  const char* name = "object";
  if (value.isUndefined()) {
    name = "undefined";
  } else if (value.isNull()) {
    name = "object";
  } else if (value.isBool()) {
    name = "boolean";
  } else if (value.isNumber()) {
    name = "number";
  } else if (isString(value)) {
    name = "string";
  } else if (value.isObject() && value.asObject()->kind == GcKind::Binding) {
    name = "function";
  }
  return Atom::makeObject(defaultHeap().allocate<StringObject>(globalStrings().intern(name)));
}

}  // namespace

std::string atomToString(Atom value) {
  if (value.isInt()) {
    return std::to_string(value.asInt());
  }
  if (value.isDouble()) {
    return formatDouble(value.asDouble());
  }
  if (value.isBool()) {
    return value.asBool() ? "true" : "false";
  }
  if (value.isNull()) {
    return "null";
  }
  if (value.isUndefined()) {
    return "undefined";
  }
  if (isString(value)) {
    return std::string{stringOf(value)};
  }
  return "[object Object]";
}

Vm::Vm(const swf::AbcFile& abc) : abc_(abc) {
  defineNative("trace", [](std::span<const Atom> args, Atom, Vm& vm) {
    std::string line;
    for (std::size_t i = 0; i < args.size(); ++i) {
      if (i != 0) {
        line.push_back(' ');
      }
      line += atomToString(args[i]);
    }
    vm.emitTrace(line);
    return Atom::undefined();
  });
}

void Vm::setTraceSink(std::function<void(std::string_view)> sink) {
  trace_sink_ = std::move(sink);
}

void Vm::defineNative(std::string_view name, NativeFunction function) {
  natives_[globalStrings().intern(name)] = std::move(function);
}

void Vm::emitTrace(std::string_view line) {
  trace_lines_.emplace_back(line);
  if (trace_sink_) {
    trace_sink_(trace_lines_.back());
  }
}

Atom Vm::internedString(StringId id) {
  return Atom::makeObject(defaultHeap().allocate<StringObject>(id));
}

RunResult Vm::fail(std::string message) {
  RunResult result;
  result.status = RunStatus::Failed;
  result.message = std::move(message);
  return result;
}

RunResult Vm::runScript(std::size_t script_index) {
  if (script_index >= abc_.scripts.size()) {
    return fail("script index out of range");
  }
  const auto init = abc_.scripts[script_index].init;
  if (const auto* body = abc_.bodyForMethod(init)) {
    return runBody(*body);
  }
  return fail("script " + std::to_string(script_index) + " has no method body");
}

RunResult Vm::runMethod(std::uint32_t method_index) {
  if (const auto* body = abc_.bodyForMethod(method_index)) {
    return runBody(*body);
  }
  return fail("method " + std::to_string(method_index) + " has no body");
}

RunResult Vm::runBody(const swf::MethodBody& body) {
  swf::Diagnostic diagnostic;
  const auto verified = verifyAndDecode(abc_, body, &diagnostic);
  if (!verified) {
    return fail(diagnostic.message + " (byte " + std::to_string(diagnostic.offset) + ")");
  }
  return runVerified(*verified);
}

std::size_t Vm::collectGarbage() {
  std::vector<std::uintptr_t> roots;
  if (frame_ != nullptr) {
    for (const auto& atom : frame_->stack) {
      roots.push_back(atom.bits());
    }
    for (const auto& atom : frame_->locals) {
      roots.push_back(atom.bits());
    }
    for (const auto& atom : frame_->scopes) {
      roots.push_back(atom.bits());
    }
  }
  return defaultHeap().collect(roots);
}

RunResult Vm::runVerified(const VerifiedMethod& method) {
  if (method.body == nullptr || method.insns.empty()) {
    return fail("empty instruction stream");
  }

  Frame frame;
  frame.stack.reserve(static_cast<std::size_t>(method.body->max_stack) + 4);
  frame.locals.assign(method.local_count, Atom::undefined());

  frame_ = &frame;
  struct Guard {
    Frame** slot;
    ~Guard() { *slot = nullptr; }
  } guard{&frame_};

  const auto& insns = method.insns;
  bool corrupted = false;

  const auto push = [&frame](Atom value) { frame.stack.push_back(value); };
  const auto pop = [&frame, &corrupted]() {
    if (frame.stack.empty()) {
      corrupted = true;
      return Atom::undefined();
    }
    const Atom value = frame.stack.back();
    frame.stack.pop_back();
    return value;
  };
  const auto unary = [&pop, &push](auto&& transform) {
    const Atom value = pop();
    push(transform(value));
  };
  const auto binary = [&pop, &push](auto&& transform) {
    const Atom right = pop();
    const Atom left = pop();
    push(transform(left, right));
  };

  std::uint32_t pc = 0;
  while (pc < insns.size()) {
    const std::uint32_t current = pc;
    const Insn& insn = insns[current];
    ++pc;

    const auto jumpToHandler = [&](Atom exception) -> std::optional<RunResult> {
      for (const auto& handler : method.exceptions) {
        if (current < handler.from || current >= handler.to) {
          continue;
        }
        const auto depth = handler.target < method.entry_depth.size()
                               ? method.entry_depth[handler.target]
                               : 1u;
        if (depth == kInvalidInsn) {
          continue;
        }
        frame.stack.resize(depth > 0 ? depth - 1 : 0);
        frame.stack.push_back(exception);
        pc = handler.target;
        return std::nullopt;
      }
      RunResult result;
      result.status = RunStatus::Threw;
      result.value = exception;
      result.message = atomToString(exception);
      return result;
    };

    const auto throwValue = [&](Atom exception) -> std::optional<RunResult> {
      return jumpToHandler(exception);
    };
    const auto throwTypeError = [&](std::string_view what) -> std::optional<RunResult> {
      const auto message = std::string{what};
      return jumpToHandler(
          Atom::makeObject(defaultHeap().allocate<StringObject>(globalStrings().intern(message))));
    };

    const auto resolveGlobal = [&](std::uint32_t multiname_index) -> std::optional<Atom> {
      const auto name = globalStrings().intern(abc_.multinameName(multiname_index));
      if (natives_.find(name) == natives_.end()) {
        return std::nullopt;
      }
      return Atom::makeObject(defaultHeap().allocate<Binding>(name));
    };

    /// Both `call` and `callprop*` place the callee below its arguments.
    const auto callWithArgs = [&](std::uint32_t argc) -> std::optional<Atom> {
      std::vector<Atom> args(argc);
      for (std::uint32_t i = argc; i > 0; --i) {
        args[i - 1] = pop();
      }
      const Atom callee = pop();
      if (!callee.isObject() || callee.asObject()->kind != GcKind::Binding) {
        return std::nullopt;
      }
      const auto name = static_cast<Binding*>(callee.asObject())->name;
      const auto found = natives_.find(name);
      if (found == natives_.end()) {
        return std::nullopt;
      }
      return found->second(args, Atom::undefined(), *this);
    };

    switch (static_cast<Op>(insn.op)) {
      case Op::Nop:
        break;

      case Op::Kill:
        frame.locals[insn.operand] = Atom::undefined();
        break;

      case Op::PushNull:
        push(Atom::null());
        break;
      case Op::PushUndefined:
        push(Atom::undefined());
        break;
      case Op::PushTrue:
        push(Atom::boolean(true));
        break;
      case Op::PushFalse:
        push(Atom::boolean(false));
        break;
      case Op::PushNaN:
        push(Atom::makeDouble(kNaN));
        break;
      case Op::PushImm:
        push(insn.aux == 1 ? makeUnsigned(insn.operand)
                           : Atom::makeInt(static_cast<std::int32_t>(insn.operand)));
        break;
      case Op::PushString: {
        const auto text = abc_.stringAt(insn.operand);
        push(internedString(globalStrings().intern(text)));
        break;
      }
      case Op::PushDouble:
        if (insn.operand >= abc_.doubles.size()) {
          return fail("pushdouble index out of range");
        }
        push(Atom::makeDouble(abc_.doubles[insn.operand]));
        break;

      case Op::Pop:
        (void)pop();
        break;
      case Op::Dup: {
        const Atom value = pop();
        push(value);
        push(value);
        break;
      }
      case Op::Swap: {
        const Atom top = pop();
        const Atom below = pop();
        push(top);
        push(below);
        break;
      }

      case Op::GetLocal:
        push(frame.locals[insn.operand]);
        break;
      case Op::SetLocal:
        frame.locals[insn.operand] = pop();
        break;
      case Op::GetLocal0:
      case Op::GetLocal1:
      case Op::GetLocal2:
      case Op::GetLocal3:
        push(frame.locals[static_cast<std::size_t>(implicitLocalIndex(insn.op))]);
        break;
      case Op::SetLocal0:
      case Op::SetLocal1:
      case Op::SetLocal2:
      case Op::SetLocal3:
        frame.locals[static_cast<std::size_t>(implicitLocalIndex(insn.op))] = pop();
        break;

      case Op::InclocalI:
      case Op::DeclocalI: {
        Atom& local = frame.locals[insn.operand];
        const int delta = insn.op == toRaw(Op::InclocalI) ? 1 : -1;
        local = Atom::makeInt(wrapInt(static_cast<std::int64_t>(local.toInt32()) + delta));
        break;
      }
      case Op::Inclocal:
      case Op::Declocal: {
        Atom& local = frame.locals[insn.operand];
        const double delta = insn.op == toRaw(Op::Inclocal) ? 1.0 : -1.0;
        local = makeNumber(local.toNumber() + delta);
        break;
      }

      case Op::Increment:
      case Op::Decrement:
        unary([&](Atom value) {
          return makeNumber(value.toNumber() + (insn.op == toRaw(Op::Increment) ? 1.0 : -1.0));
        });
        break;
      case Op::IncrementI:
      case Op::DecrementI:
        unary([&](Atom value) {
          return Atom::makeInt(
              wrapInt(static_cast<std::int64_t>(value.toInt32()) +
                      (insn.op == toRaw(Op::IncrementI) ? 1 : -1)));
        });
        break;

      case Op::Negate:
        unary([](Atom value) { return makeNumber(-value.toNumber()); });
        break;
      case Op::NegateI:
        unary([](Atom value) { return Atom::makeInt(wrapInt(-static_cast<std::int64_t>(value.toInt32()))); });
        break;
      case Op::Not:
        unary([](Atom value) { return Atom::boolean(!value.toBoolean()); });
        break;
      case Op::BitNot:
        unary([](Atom value) { return Atom::makeInt(~value.toInt32()); });
        break;
      case Op::Typeof:
        unary([](Atom value) { return typeofAtom(value); });
        break;

      case Op::Add:
        binary([](Atom left, Atom right) -> Atom {
          if (isString(left) || isString(right)) {
            const auto text = atomToString(left) + atomToString(right);
            return Atom::makeObject(
                defaultHeap().allocate<StringObject>(globalStrings().intern(text)));
          }
          if (left.isInt() && right.isInt()) {
            const auto sum = static_cast<std::int64_t>(left.asInt()) + right.asInt();
            if (sum >= -2147483648LL && sum <= 2147483647LL) {
              return Atom::makeInt(static_cast<std::int32_t>(sum));
            }
            return Atom::makeDouble(static_cast<double>(sum));
          }
          return makeNumber(left.toNumber() + right.toNumber());
        });
        break;
      case Op::Subtract:
        binary([](Atom left, Atom right) {
          return makeNumber(left.toNumber() - right.toNumber());
        });
        break;
      case Op::Multiply:
        binary([](Atom left, Atom right) {
          return makeNumber(left.toNumber() * right.toNumber());
        });
        break;
      case Op::Divide:
        binary([](Atom left, Atom right) {
          return Atom::makeDouble(left.toNumber() / right.toNumber());
        });
        break;
      case Op::Modulo:
        binary([](Atom left, Atom right) {
          return makeNumber(std::fmod(left.toNumber(), right.toNumber()));
        });
        break;
      case Op::AddI:
        binary([](Atom left, Atom right) {
          return Atom::makeInt(wrapInt(static_cast<std::int64_t>(left.toInt32()) + right.toInt32()));
        });
        break;
      case Op::SubtractI:
        binary([](Atom left, Atom right) {
          return Atom::makeInt(wrapInt(static_cast<std::int64_t>(left.toInt32()) - right.toInt32()));
        });
        break;
      case Op::MultiplyI:
        binary([](Atom left, Atom right) {
          return Atom::makeInt(
              wrapInt(static_cast<std::int64_t>(left.toInt32()) * right.toInt32()));
        });
        break;
      case Op::LShift:
        binary([](Atom left, Atom right) {
          return Atom::makeInt(
              static_cast<std::int32_t>(static_cast<std::uint32_t>(left.toInt32())
                                        << (static_cast<std::uint32_t>(right.toInt32()) & 31u)));
        });
        break;
      case Op::RShift:
        binary([](Atom left, Atom right) {
          return Atom::makeInt(left.toInt32() >>
                               (static_cast<std::uint32_t>(right.toInt32()) & 31u));
        });
        break;
      case Op::URShift:
        binary([](Atom left, Atom right) {
          const auto shifted = static_cast<std::uint32_t>(left.toInt32()) >>
                               (static_cast<std::uint32_t>(right.toInt32()) & 31u);
          return Atom::makeDouble(static_cast<double>(shifted));
        });
        break;
      case Op::BitAnd:
        binary([](Atom left, Atom right) { return Atom::makeInt(left.toInt32() & right.toInt32()); });
        break;
      case Op::BitOr:
        binary([](Atom left, Atom right) { return Atom::makeInt(left.toInt32() | right.toInt32()); });
        break;
      case Op::BitXor:
        binary([](Atom left, Atom right) { return Atom::makeInt(left.toInt32() ^ right.toInt32()); });
        break;

      case Op::Equals:
        binary([](Atom left, Atom right) { return Atom::boolean(looseEquals(left, right)); });
        break;
      case Op::StrictEquals:
        binary([](Atom left, Atom right) { return Atom::boolean(strictEquals(left, right)); });
        break;
      case Op::LessThan:
        binary([](Atom left, Atom right) {
          const auto order = compareValues(left, right);
          return Atom::boolean(order && *order < 0);
        });
        break;
      case Op::LessEquals:
        binary([](Atom left, Atom right) {
          const auto order = compareValues(left, right);
          return Atom::boolean(order && *order <= 0);
        });
        break;
      case Op::GreaterThan:
        binary([](Atom left, Atom right) {
          const auto order = compareValues(left, right);
          return Atom::boolean(order && *order > 0);
        });
        break;
      case Op::GreaterEquals:
        binary([](Atom left, Atom right) {
          const auto order = compareValues(left, right);
          return Atom::boolean(order && *order >= 0);
        });
        break;

      case Op::ConvertS:
      case Op::CoerceS: {
        const Atom value = pop();
        const auto text = atomToString(value);
        push(Atom::makeObject(defaultHeap().allocate<StringObject>(globalStrings().intern(text))));
        break;
      }
      case Op::ConvertI:
      case Op::ConvertU:
        unary([](Atom value) { return Atom::makeInt(value.toInt32()); });
        break;
      case Op::ConvertD:
        unary([](Atom value) { return Atom::makeDouble(value.toNumber()); });
        break;
      case Op::ConvertB:
        unary([](Atom value) { return Atom::boolean(value.toBoolean()); });
        break;
      case Op::ConvertO:
      case Op::Coerce:
      case Op::CoerceO:
        break;

      case Op::Jump:
        pc = insn.operand;
        break;
      case Op::IfTrue:
        if (pop().toBoolean()) {
          pc = insn.operand;
        }
        break;
      case Op::IfFalse:
        if (!pop().toBoolean()) {
          pc = insn.operand;
        }
        break;
      case Op::IfEq:
      case Op::IfNe:
      case Op::IfLt:
      case Op::IfLe:
      case Op::IfGt:
      case Op::IfGe:
      case Op::IfStrictEq:
      case Op::IfStrictNe: {
        const Atom right = pop();
        const Atom left = pop();
        bool taken = false;
        switch (static_cast<Op>(insn.op)) {
          case Op::IfEq:
            taken = looseEquals(left, right);
            break;
          case Op::IfNe:
            taken = !looseEquals(left, right);
            break;
          case Op::IfStrictEq:
            taken = strictEquals(left, right);
            break;
          case Op::IfStrictNe:
            taken = !strictEquals(left, right);
            break;
          default: {
            const auto order = compareValues(left, right);
            const int relation = order.value_or(2);
            switch (static_cast<Op>(insn.op)) {
              case Op::IfLt:
                taken = relation == -1;
                break;
              case Op::IfLe:
                taken = relation == -1 || relation == 0;
                break;
              case Op::IfGt:
                taken = relation == 1;
                break;
              default:
                taken = relation == 1 || relation == 0;
                break;
            }
            break;
          }
        }
        if (taken) {
          pc = insn.operand;
        }
        break;
      }
      case Op::IfNlt:
      case Op::IfNle:
      case Op::IfNgt:
      case Op::IfNge: {
        const Atom right = pop();
        const Atom left = pop();
        const auto order = compareValues(left, right);
        // Negated comparisons treat NaN as "not less than", i.e. they are taken.
        const int relation = order.value_or(2);
        bool taken = false;
        switch (static_cast<Op>(insn.op)) {
          case Op::IfNlt:
            taken = relation != -1;
            break;
          case Op::IfNle:
            taken = relation != -1 && relation != 0;
            break;
          case Op::IfNgt:
            taken = relation != 1;
            break;
          default:
            taken = relation != 1 && relation != 0;
            break;
        }
        if (taken) {
          pc = insn.operand;
        }
        break;
      }

      case Op::ReturnVoid: {
        RunResult result;
        result.status = RunStatus::Void;
        return result;
      }
      case Op::ReturnValue: {
        RunResult result;
        result.status = RunStatus::Returned;
        result.value = pop();
        return result;
      }
      case Op::Throw: {
        const Atom value = pop();
        if (const auto thrown = throwValue(value)) {
          return *thrown;
        }
        break;
      }

      case Op::PushScope:
        frame.scopes.push_back(pop());
        break;
      case Op::PopScope:
        if (!frame.scopes.empty()) {
          frame.scopes.pop_back();
        }
        break;
      case Op::PushWith:
        (void)pop();
        break;
      case Op::GetScopeObject: {
        const auto index = insn.operand;
        push(index < frame.scopes.size() ? frame.scopes[index] : Atom::undefined());
        break;
      }
      case Op::GetGlobalScope:
        push(Atom::makeObject(defaultHeap().allocate<GCObject>(GcKind::Object)));
        break;
      case Op::PushNamespace:
        push(Atom::makeObject(defaultHeap().allocate<GCObject>(GcKind::Object)));
        break;

      case Op::FindPropStrict:
      case Op::FindProperty:
      case Op::GetLex: {
        const auto binding = resolveGlobal(insn.operand);
        if (!binding) {
          const auto name = std::string{abc_.multinameName(insn.operand)};
          if (const auto thrown = throwTypeError("ReferenceError: " + name + " is not defined")) {
            return *thrown;
          }
          break;
        }
        push(*binding);
        break;
      }

      case Op::CallProperty:
      case Op::CallPropVoid:
      case Op::CallSuperVoid: {
        const auto result = callWithArgs(insn.aux);
        if (!result) {
          if (const auto thrown = throwTypeError("TypeError: value is not a function")) {
            return *thrown;
          }
          break;
        }
        if (insn.op != toRaw(Op::CallPropVoid) && insn.op != toRaw(Op::CallSuperVoid)) {
          push(*result);
        }
        break;
      }
      case Op::Call:
      case Op::Construct: {
        const auto result = callWithArgs(insn.aux);
        if (!result) {
          if (const auto thrown = throwTypeError("TypeError: value is not a function")) {
            return *thrown;
          }
          break;
        }
        push(*result);
        break;
      }

      case Op::SetProperty:
      case Op::InitProperty:
      case Op::GetProperty:
      case Op::ConstructProp:
      case Op::ConstructSuper: {
        if (const auto thrown = throwTypeError("TypeError: property access needs object support")) {
          return *thrown;
        }
        break;
      }

      default:
        return fail("unsupported opcode " + std::string{opName(insn.op)});
    }

    if (corrupted) {
      return fail("internal error: operand stack underflow at instruction " +
                  std::to_string(current));
    }
  }

  RunResult result;
  result.status = RunStatus::Void;
  return result;
}

}  // namespace reflash::avm2
