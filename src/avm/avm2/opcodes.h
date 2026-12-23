#pragma once

#include <cstdint>

namespace reflash::avm2 {

/// AVM2 opcodes plus the pre-decoded IR forms.
///
/// Values up to 0xFF are the real bytecode values from the AVM2 Overview
/// (Appendix A); everything above is IR-only, which keeps the decoded stream
/// distinguishable from raw bytes.
enum class Op : std::uint16_t {
  Nop = 0x02,
  Throw = 0x03,
  Kill = 0x08,

  IfNlt = 0x0C,
  IfNle = 0x0D,
  IfNgt = 0x0E,
  IfNge = 0x0F,
  Jump = 0x10,
  IfTrue = 0x11,
  IfFalse = 0x12,
  IfEq = 0x13,
  IfNe = 0x14,
  IfLt = 0x15,
  IfLe = 0x16,
  IfGt = 0x17,
  IfGe = 0x18,
  IfStrictEq = 0x19,
  IfStrictNe = 0x1A,
  PushWith = 0x1C,
  PopScope = 0x1D,

  PushNull = 0x20,
  PushUndefined = 0x21,
  PushByte = 0x24,
  PushShort = 0x25,
  PushTrue = 0x26,
  PushFalse = 0x27,
  PushNaN = 0x28,
  Pop = 0x29,
  Dup = 0x2A,
  Swap = 0x2B,
  PushString = 0x2C,
  PushInt = 0x2D,
  PushUInt = 0x2E,
  PushDouble = 0x2F,
  PushScope = 0x30,
  PushNamespace = 0x31,

  Call = 0x41,
  Construct = 0x42,
  CallProperty = 0x46,
  ReturnVoid = 0x47,
  ReturnValue = 0x48,
  ConstructSuper = 0x49,
  ConstructProp = 0x4A,
  CallSuperVoid = 0x4E,
  CallPropVoid = 0x4F,

  FindPropStrict = 0x5D,
  FindProperty = 0x5E,
  GetLex = 0x60,
  SetProperty = 0x61,
  GetLocal = 0x62,
  SetLocal = 0x63,
  GetGlobalScope = 0x64,
  GetScopeObject = 0x65,
  GetProperty = 0x66,
  InitProperty = 0x68,

  ConvertS = 0x70,
  ConvertI = 0x73,
  ConvertU = 0x74,
  ConvertD = 0x75,
  ConvertB = 0x76,
  ConvertO = 0x77,

  Coerce = 0x80,
  CoerceS = 0x85,
  CoerceO = 0x89,

  Negate = 0x90,
  Increment = 0x91,
  Inclocal = 0x92,
  Decrement = 0x93,
  Declocal = 0x94,
  Typeof = 0x95,
  Not = 0x96,
  BitNot = 0x97,

  Add = 0xA0,
  Subtract = 0xA1,
  Multiply = 0xA2,
  Divide = 0xA3,
  Modulo = 0xA4,
  LShift = 0xA5,
  RShift = 0xA6,
  URShift = 0xA7,
  BitAnd = 0xA8,
  BitOr = 0xA9,
  BitXor = 0xAA,
  Equals = 0xAB,
  StrictEquals = 0xAC,
  LessThan = 0xAD,
  LessEquals = 0xAE,
  GreaterThan = 0xAF,
  GreaterEquals = 0xB0,

  IncrementI = 0xC0,
  DecrementI = 0xC1,
  InclocalI = 0xC2,
  DeclocalI = 0xC3,
  NegateI = 0xC4,
  AddI = 0xC5,
  SubtractI = 0xC6,
  MultiplyI = 0xC7,

  GetLocal0 = 0xD0,
  GetLocal1 = 0xD1,
  GetLocal2 = 0xD2,
  GetLocal3 = 0xD3,
  SetLocal0 = 0xD4,
  SetLocal1 = 0xD5,
  SetLocal2 = 0xD6,
  SetLocal3 = 0xD7,

  /// IR-only: every pushbyte/pushshort/pushint/pushuint collapses to this.
  /// `operand` holds the value bits and `aux` is 1 when the source was unsigned.
  PushImm = 0x100,
};

inline constexpr std::uint16_t toRaw(Op op) noexcept { return static_cast<std::uint16_t>(op); }

/// One decoded instruction. The fixed stride keeps the instruction stream flat;
/// branch operands are resolved to absolute instruction indices.
struct Insn {
  std::uint16_t op{0};
  std::uint16_t aux{0};
  std::uint32_t operand{0};
};

static_assert(sizeof(Insn) == 8, "Insn must stay 8 bytes");

/// How the decoder reads an instruction's operands out of the byte stream.
enum class OperandKind : std::uint8_t {
  None,
  U8,       // one byte (pushbyte is signed; getscopeobject is not)
  U30,      // one variable-length index
  S24,      // three-byte branch displacement
  U30x2,    // multiname index plus argument count
  U30AndU8, // trait-ish pairs are not used yet, kept for completeness
};

struct OpcodeEntry {
  Op op;
  const char* name;
  OperandKind operand{OperandKind::None};
  std::uint8_t pops{0};
  std::uint8_t pushes{0};
  bool terminal{false};
  bool dynamic_pops{false};  // pops = aux + 1 (call family)
  bool branch{false};
  bool conditional{false};   // ifxx: falls through when not taken
};

inline constexpr OpcodeEntry kOpcodeTable[] = {
    {Op::Nop, "nop", OperandKind::None, 0, 0},
    {Op::Throw, "throw", OperandKind::None, 1, 0, true},
    {Op::Kill, "kill", OperandKind::U30, 0, 0},

    {Op::IfNlt, "ifnlt", OperandKind::S24, 2, 0, false, false, true, true},
    {Op::IfNle, "ifnle", OperandKind::S24, 2, 0, false, false, true, true},
    {Op::IfNgt, "ifngt", OperandKind::S24, 2, 0, false, false, true, true},
    {Op::IfNge, "ifnge", OperandKind::S24, 2, 0, false, false, true, true},
    {Op::Jump, "jump", OperandKind::S24, 0, 0, false, false, true, false},
    {Op::IfTrue, "iftrue", OperandKind::S24, 1, 0, false, false, true, true},
    {Op::IfFalse, "iffalse", OperandKind::S24, 1, 0, false, false, true, true},
    {Op::IfEq, "ifeq", OperandKind::S24, 2, 0, false, false, true, true},
    {Op::IfNe, "ifne", OperandKind::S24, 2, 0, false, false, true, true},
    {Op::IfLt, "iflt", OperandKind::S24, 2, 0, false, false, true, true},
    {Op::IfLe, "ifle", OperandKind::S24, 2, 0, false, false, true, true},
    {Op::IfGt, "ifgt", OperandKind::S24, 2, 0, false, false, true, true},
    {Op::IfGe, "ifge", OperandKind::S24, 2, 0, false, false, true, true},
    {Op::IfStrictEq, "ifstricteq", OperandKind::S24, 2, 0, false, false, true, true},
    {Op::IfStrictNe, "ifstrictne", OperandKind::S24, 2, 0, false, false, true, true},
    {Op::PushWith, "pushwith", OperandKind::None, 1, 0},
    {Op::PopScope, "popscope", OperandKind::None, 0, 0},

    {Op::PushNull, "pushnull", OperandKind::None, 0, 1},
    {Op::PushUndefined, "pushundefined", OperandKind::None, 0, 1},
    {Op::PushByte, "pushbyte", OperandKind::U8, 0, 1},
    {Op::PushShort, "pushshort", OperandKind::U30, 0, 1},
    {Op::PushTrue, "pushtrue", OperandKind::None, 0, 1},
    {Op::PushFalse, "pushfalse", OperandKind::None, 0, 1},
    {Op::PushNaN, "pushnan", OperandKind::None, 0, 1},
    {Op::Pop, "pop", OperandKind::None, 1, 0},
    {Op::Dup, "dup", OperandKind::None, 1, 2},
    {Op::Swap, "swap", OperandKind::None, 2, 2},
    {Op::PushString, "pushstring", OperandKind::U30, 0, 1},
    {Op::PushInt, "pushint", OperandKind::U30, 0, 1},
    {Op::PushUInt, "pushuint", OperandKind::U30, 0, 1},
    {Op::PushDouble, "pushdouble", OperandKind::U30, 0, 1},
    {Op::PushScope, "pushscope", OperandKind::None, 1, 0},
    {Op::PushNamespace, "pushnamespace", OperandKind::U30, 0, 1},

    {Op::Call, "call", OperandKind::U30, 0, 1, false, true},
    {Op::Construct, "construct", OperandKind::U30, 0, 1, false, true},
    {Op::CallProperty, "callproperty", OperandKind::U30x2, 0, 1, false, true},
    {Op::ReturnVoid, "returnvoid", OperandKind::None, 0, 0, true},
    {Op::ReturnValue, "returnvalue", OperandKind::None, 1, 0, true},
    {Op::ConstructSuper, "constructsuper", OperandKind::U30, 0, 0, false, true},
    {Op::ConstructProp, "constructprop", OperandKind::U30x2, 0, 1, false, true},
    {Op::CallSuperVoid, "callsupervoid", OperandKind::U30x2, 0, 0, false, true},
    {Op::CallPropVoid, "callpropvoid", OperandKind::U30x2, 0, 0, false, true},

    {Op::FindPropStrict, "findpropstrict", OperandKind::U30, 0, 1},
    {Op::FindProperty, "findproperty", OperandKind::U30, 0, 1},
    {Op::GetLex, "getlex", OperandKind::U30, 0, 1},
    {Op::SetProperty, "setproperty", OperandKind::U30, 2, 0},
    {Op::GetLocal, "getlocal", OperandKind::U30, 0, 1},
    {Op::SetLocal, "setlocal", OperandKind::U30, 1, 0},
    {Op::GetGlobalScope, "getglobalscope", OperandKind::None, 0, 1},
    {Op::GetScopeObject, "getscopeobject", OperandKind::U8, 0, 1},
    {Op::GetProperty, "getproperty", OperandKind::U30, 1, 1},
    {Op::InitProperty, "initproperty", OperandKind::U30, 2, 0},

    {Op::ConvertS, "convert_s", OperandKind::None, 1, 1},
    {Op::ConvertI, "convert_i", OperandKind::None, 1, 1},
    {Op::ConvertU, "convert_u", OperandKind::None, 1, 1},
    {Op::ConvertD, "convert_d", OperandKind::None, 1, 1},
    {Op::ConvertB, "convert_b", OperandKind::None, 1, 1},
    {Op::ConvertO, "convert_o", OperandKind::None, 1, 1},

    {Op::Coerce, "coerce", OperandKind::U30, 1, 1},
    {Op::CoerceS, "coerce_s", OperandKind::None, 1, 1},
    {Op::CoerceO, "coerce_o", OperandKind::None, 1, 1},

    {Op::Negate, "negate", OperandKind::None, 1, 1},
    {Op::Increment, "increment", OperandKind::None, 1, 1},
    {Op::Inclocal, "inclocal", OperandKind::U30, 0, 0},
    {Op::Decrement, "decrement", OperandKind::None, 1, 1},
    {Op::Declocal, "declocal", OperandKind::U30, 0, 0},
    {Op::Typeof, "typeof", OperandKind::None, 1, 1},
    {Op::Not, "not", OperandKind::None, 1, 1},
    {Op::BitNot, "bitnot", OperandKind::None, 1, 1},

    {Op::Add, "add", OperandKind::None, 2, 1},
    {Op::Subtract, "subtract", OperandKind::None, 2, 1},
    {Op::Multiply, "multiply", OperandKind::None, 2, 1},
    {Op::Divide, "divide", OperandKind::None, 2, 1},
    {Op::Modulo, "modulo", OperandKind::None, 2, 1},
    {Op::LShift, "lshift", OperandKind::None, 2, 1},
    {Op::RShift, "rshift", OperandKind::None, 2, 1},
    {Op::URShift, "urshift", OperandKind::None, 2, 1},
    {Op::BitAnd, "bitand", OperandKind::None, 2, 1},
    {Op::BitOr, "bitor", OperandKind::None, 2, 1},
    {Op::BitXor, "bitxor", OperandKind::None, 2, 1},
    {Op::Equals, "equals", OperandKind::None, 2, 1},
    {Op::StrictEquals, "strictequals", OperandKind::None, 2, 1},
    {Op::LessThan, "lessthan", OperandKind::None, 2, 1},
    {Op::LessEquals, "lessequals", OperandKind::None, 2, 1},
    {Op::GreaterThan, "greaterthan", OperandKind::None, 2, 1},
    {Op::GreaterEquals, "greaterequals", OperandKind::None, 2, 1},

    {Op::IncrementI, "increment_i", OperandKind::None, 1, 1},
    {Op::DecrementI, "decrement_i", OperandKind::None, 1, 1},
    {Op::InclocalI, "inclocal_i", OperandKind::U30, 0, 0},
    {Op::DeclocalI, "declocal_i", OperandKind::U30, 0, 0},
    {Op::NegateI, "negate_i", OperandKind::None, 1, 1},
    {Op::AddI, "add_i", OperandKind::None, 2, 1},
    {Op::SubtractI, "subtract_i", OperandKind::None, 2, 1},
    {Op::MultiplyI, "multiply_i", OperandKind::None, 2, 1},

    {Op::GetLocal0, "getlocal0", OperandKind::None, 0, 1},
    {Op::GetLocal1, "getlocal1", OperandKind::None, 0, 1},
    {Op::GetLocal2, "getlocal2", OperandKind::None, 0, 1},
    {Op::GetLocal3, "getlocal3", OperandKind::None, 0, 1},
    {Op::SetLocal0, "setlocal0", OperandKind::None, 1, 0},
    {Op::SetLocal1, "setlocal1", OperandKind::None, 1, 0},
    {Op::SetLocal2, "setlocal2", OperandKind::None, 1, 0},
    {Op::SetLocal3, "setlocal3", OperandKind::None, 1, 0},

    {Op::PushImm, "push_imm", OperandKind::None, 0, 1},
};

inline const OpcodeEntry* opcodeInfo(std::uint16_t raw) noexcept {
  for (const auto& entry : kOpcodeTable) {
    if (toRaw(entry.op) == raw) {
      return &entry;
    }
  }
  return nullptr;
}

inline const char* opName(std::uint16_t raw) noexcept {
  const auto* info = opcodeInfo(raw);
  return info != nullptr ? info->name : "unknown";
}

struct StackEffect {
  std::uint32_t pops{0};
  std::uint32_t pushes{0};
};

inline StackEffect stackEffect(std::uint16_t raw, std::uint16_t aux) noexcept {
  const auto* info = opcodeInfo(raw);
  if (info == nullptr) {
    return {};
  }
  const std::uint32_t pops = info->dynamic_pops ? static_cast<std::uint32_t>(aux) + 1u
                                                : static_cast<std::uint32_t>(info->pops);
  return StackEffect{pops, info->pushes};
}

inline bool isBranch(std::uint16_t raw) noexcept {
  const auto* info = opcodeInfo(raw);
  return info != nullptr && info->branch;
}

inline bool isConditionalBranch(std::uint16_t raw) noexcept {
  const auto* info = opcodeInfo(raw);
  return info != nullptr && info->conditional;
}

inline bool isTerminal(std::uint16_t raw) noexcept {
  const auto* info = opcodeInfo(raw);
  return info != nullptr && info->terminal;
}

inline bool hasLocalOperand(std::uint16_t raw) noexcept {
  switch (static_cast<Op>(raw)) {
    case Op::Kill:
    case Op::GetLocal:
    case Op::SetLocal:
    case Op::Inclocal:
    case Op::Declocal:
    case Op::InclocalI:
    case Op::DeclocalI:
      return true;
    default:
      return false;
  }
}

/// Local index baked into the opcode (getlocal0..3, setlocal0..3), or -1.
inline int implicitLocalIndex(std::uint16_t raw) noexcept {
  switch (static_cast<Op>(raw)) {
    case Op::GetLocal0:
    case Op::SetLocal0:
      return 0;
    case Op::GetLocal1:
    case Op::SetLocal1:
      return 1;
    case Op::GetLocal2:
    case Op::SetLocal2:
      return 2;
    case Op::GetLocal3:
    case Op::SetLocal3:
      return 3;
    default:
      return -1;
  }
}

}  // namespace reflash::avm2
