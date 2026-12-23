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
  LookupSwitch = 0x1B,
  NextName = 0x1E,
  PushWith = 0x1C,
  PopScope = 0x1D,

  PushNull = 0x20,
  PushUndefined = 0x21,
  PushByte = 0x24,
  PushShort = 0x25,
  PushTrue = 0x26,
  PushFalse = 0x27,
  PushNaN = 0x28,
  NextValue = 0x23,
  Pop = 0x29,
  Dup = 0x2A,
  Swap = 0x2B,
  PushString = 0x2C,
  PushInt = 0x2D,
  PushUInt = 0x2E,
  PushDouble = 0x2F,
  PushScope = 0x30,
  PushNamespace = 0x31,
  HasNext2 = 0x32,

  Call = 0x41,
  Construct = 0x42,
  CallMethod = 0x43,
  CallSuper = 0x45,
  CallProperty = 0x46,
  ReturnVoid = 0x47,
  ReturnValue = 0x48,
  ConstructSuper = 0x49,
  ConstructProp = 0x4A,
  CallSuperVoid = 0x4E,
  CallPropVoid = 0x4F,

  NewFunction = 0x40,
  NewObject = 0x55,
  NewArray = 0x56,
  NewClass = 0x58,
  FindPropStrict = 0x5D,
  FindProperty = 0x5E,
  GetLex = 0x60,
  SetProperty = 0x61,
  GetLocal = 0x62,
  SetLocal = 0x63,
  GetGlobalScope = 0x64,
  GetScopeObject = 0x65,
  GetProperty = 0x66,
  GetOuterScope = 0x67,
  InitProperty = 0x68,
  DeleteProperty = 0x6A,
  GetSlot = 0x6C,
  SetSlot = 0x6D,

  ConvertS = 0x70,
  ConvertI = 0x73,
  ConvertU = 0x74,
  ConvertD = 0x75,
  ConvertB = 0x76,
  ConvertO = 0x77,

  Coerce = 0x80,
  AsType = 0x86,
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
  InstanceOf = 0xB1,
  IsType = 0xB2,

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
  U30x2,       // multiname/register index plus argument count
  U30AndU8,    // two-register operand pairs (hasnext2)
  LookupSwitch // s24 default, u30 case count, case count x s24
};

/// How the static operand-stack cost is derived.
enum class StackPops : std::uint8_t {
  Fixed,      // `pops` field
  Arg,        // aux
  ArgPlusOne, // aux + 1 (callee/receiver below the arguments)
  TwiceArg,   // 2 * aux (newobject's name/value pairs)
};

struct OpcodeEntry {
  Op op;
  const char* name;
  OperandKind operand{OperandKind::None};
  std::uint8_t pops{0};
  std::uint8_t pushes{0};
  bool terminal{false};
  StackPops pops_kind{StackPops::Fixed};
  bool branch{false};
  bool conditional{false};   // ifxx: falls through when not taken
};

inline constexpr OpcodeEntry kOpcodeTable[] = {
    {Op::Nop, "nop", OperandKind::None, 0, 0, false, StackPops::Fixed},
    {Op::Throw, "throw", OperandKind::None, 1, 0, true, StackPops::Fixed},
    {Op::Kill, "kill", OperandKind::U30, 0, 0, false, StackPops::Fixed},

    {Op::IfNlt, "ifnlt", OperandKind::S24, 2, 0, false, StackPops::Fixed, true, true},
    {Op::IfNle, "ifnle", OperandKind::S24, 2, 0, false, StackPops::Fixed, true, true},
    {Op::IfNgt, "ifngt", OperandKind::S24, 2, 0, false, StackPops::Fixed, true, true},
    {Op::IfNge, "ifnge", OperandKind::S24, 2, 0, false, StackPops::Fixed, true, true},
    {Op::Jump, "jump", OperandKind::S24, 0, 0, false, StackPops::Fixed, true, false},
    {Op::IfTrue, "iftrue", OperandKind::S24, 1, 0, false, StackPops::Fixed, true, true},
    {Op::IfFalse, "iffalse", OperandKind::S24, 1, 0, false, StackPops::Fixed, true, true},
    {Op::IfEq, "ifeq", OperandKind::S24, 2, 0, false, StackPops::Fixed, true, true},
    {Op::IfNe, "ifne", OperandKind::S24, 2, 0, false, StackPops::Fixed, true, true},
    {Op::IfLt, "iflt", OperandKind::S24, 2, 0, false, StackPops::Fixed, true, true},
    {Op::IfLe, "ifle", OperandKind::S24, 2, 0, false, StackPops::Fixed, true, true},
    {Op::IfGt, "ifgt", OperandKind::S24, 2, 0, false, StackPops::Fixed, true, true},
    {Op::IfGe, "ifge", OperandKind::S24, 2, 0, false, StackPops::Fixed, true, true},
    {Op::IfStrictEq, "ifstricteq", OperandKind::S24, 2, 0, false, StackPops::Fixed, true, true},
    {Op::IfStrictNe, "ifstrictne", OperandKind::S24, 2, 0, false, StackPops::Fixed, true, true},
    {Op::PushWith, "pushwith", OperandKind::None, 1, 0, false, StackPops::Fixed},
    {Op::PopScope, "popscope", OperandKind::None, 0, 0, false, StackPops::Fixed},

    {Op::PushNull, "pushnull", OperandKind::None, 0, 1, false, StackPops::Fixed},
    {Op::PushUndefined, "pushundefined", OperandKind::None, 0, 1, false, StackPops::Fixed},
    {Op::PushByte, "pushbyte", OperandKind::U8, 0, 1, false, StackPops::Fixed},
    {Op::PushShort, "pushshort", OperandKind::U30, 0, 1, false, StackPops::Fixed},
    {Op::PushTrue, "pushtrue", OperandKind::None, 0, 1, false, StackPops::Fixed},
    {Op::PushFalse, "pushfalse", OperandKind::None, 0, 1, false, StackPops::Fixed},
    {Op::PushNaN, "pushnan", OperandKind::None, 0, 1, false, StackPops::Fixed},
    {Op::Pop, "pop", OperandKind::None, 1, 0, false, StackPops::Fixed},
    {Op::Dup, "dup", OperandKind::None, 1, 2, false, StackPops::Fixed},
    {Op::Swap, "swap", OperandKind::None, 2, 2, false, StackPops::Fixed},
    {Op::PushString, "pushstring", OperandKind::U30, 0, 1, false, StackPops::Fixed},
    {Op::PushInt, "pushint", OperandKind::U30, 0, 1, false, StackPops::Fixed},
    {Op::PushUInt, "pushuint", OperandKind::U30, 0, 1, false, StackPops::Fixed},
    {Op::PushDouble, "pushdouble", OperandKind::U30, 0, 1, false, StackPops::Fixed},
    {Op::PushScope, "pushscope", OperandKind::None, 1, 0, false, StackPops::Fixed},
    {Op::PushNamespace, "pushnamespace", OperandKind::U30, 0, 1, false, StackPops::Fixed},

    {Op::Call, "call", OperandKind::U30, 0, 1, false, StackPops::ArgPlusOne},
    {Op::Construct, "construct", OperandKind::U30, 0, 1, false, StackPops::ArgPlusOne},
    {Op::CallProperty, "callproperty", OperandKind::U30x2, 0, 1, false, StackPops::ArgPlusOne},
    {Op::ReturnVoid, "returnvoid", OperandKind::None, 0, 0, true, StackPops::Fixed},
    {Op::ReturnValue, "returnvalue", OperandKind::None, 1, 0, true, StackPops::Fixed},
    {Op::ConstructSuper, "constructsuper", OperandKind::U30, 0, 0, false, StackPops::ArgPlusOne},
    {Op::ConstructProp, "constructprop", OperandKind::U30x2, 0, 1, false, StackPops::ArgPlusOne},
    {Op::CallSuperVoid, "callsupervoid", OperandKind::U30x2, 0, 0, false, StackPops::ArgPlusOne},
    {Op::CallPropVoid, "callpropvoid", OperandKind::U30x2, 0, 0, false, StackPops::ArgPlusOne},

    {Op::FindPropStrict, "findpropstrict", OperandKind::U30, 0, 1, false, StackPops::Fixed},
    {Op::FindProperty, "findproperty", OperandKind::U30, 0, 1, false, StackPops::Fixed},
    {Op::GetLex, "getlex", OperandKind::U30, 0, 1, false, StackPops::Fixed},
    {Op::SetProperty, "setproperty", OperandKind::U30, 2, 0, false, StackPops::Fixed},
    {Op::GetLocal, "getlocal", OperandKind::U30, 0, 1, false, StackPops::Fixed},
    {Op::SetLocal, "setlocal", OperandKind::U30, 1, 0, false, StackPops::Fixed},
    {Op::GetGlobalScope, "getglobalscope", OperandKind::None, 0, 1, false, StackPops::Fixed},
    {Op::GetScopeObject, "getscopeobject", OperandKind::U8, 0, 1, false, StackPops::Fixed},
    {Op::GetProperty, "getproperty", OperandKind::U30, 1, 1, false, StackPops::Fixed},
    {Op::InitProperty, "initproperty", OperandKind::U30, 2, 0, false, StackPops::Fixed},

    {Op::ConvertS, "convert_s", OperandKind::None, 1, 1, false, StackPops::Fixed},
    {Op::ConvertI, "convert_i", OperandKind::None, 1, 1, false, StackPops::Fixed},
    {Op::ConvertU, "convert_u", OperandKind::None, 1, 1, false, StackPops::Fixed},
    {Op::ConvertD, "convert_d", OperandKind::None, 1, 1, false, StackPops::Fixed},
    {Op::ConvertB, "convert_b", OperandKind::None, 1, 1, false, StackPops::Fixed},
    {Op::ConvertO, "convert_o", OperandKind::None, 1, 1, false, StackPops::Fixed},

    {Op::Coerce, "coerce", OperandKind::U30, 1, 1, false, StackPops::Fixed},
    {Op::CoerceS, "coerce_s", OperandKind::None, 1, 1, false, StackPops::Fixed},
    {Op::CoerceO, "coerce_o", OperandKind::None, 1, 1, false, StackPops::Fixed},

    {Op::Negate, "negate", OperandKind::None, 1, 1, false, StackPops::Fixed},
    {Op::Increment, "increment", OperandKind::None, 1, 1, false, StackPops::Fixed},
    {Op::Inclocal, "inclocal", OperandKind::U30, 0, 0, false, StackPops::Fixed},
    {Op::Decrement, "decrement", OperandKind::None, 1, 1, false, StackPops::Fixed},
    {Op::Declocal, "declocal", OperandKind::U30, 0, 0, false, StackPops::Fixed},
    {Op::Typeof, "typeof", OperandKind::None, 1, 1, false, StackPops::Fixed},
    {Op::Not, "not", OperandKind::None, 1, 1, false, StackPops::Fixed},
    {Op::BitNot, "bitnot", OperandKind::None, 1, 1, false, StackPops::Fixed},

    {Op::Add, "add", OperandKind::None, 2, 1, false, StackPops::Fixed},
    {Op::Subtract, "subtract", OperandKind::None, 2, 1, false, StackPops::Fixed},
    {Op::Multiply, "multiply", OperandKind::None, 2, 1, false, StackPops::Fixed},
    {Op::Divide, "divide", OperandKind::None, 2, 1, false, StackPops::Fixed},
    {Op::Modulo, "modulo", OperandKind::None, 2, 1, false, StackPops::Fixed},
    {Op::LShift, "lshift", OperandKind::None, 2, 1, false, StackPops::Fixed},
    {Op::RShift, "rshift", OperandKind::None, 2, 1, false, StackPops::Fixed},
    {Op::URShift, "urshift", OperandKind::None, 2, 1, false, StackPops::Fixed},
    {Op::BitAnd, "bitand", OperandKind::None, 2, 1, false, StackPops::Fixed},
    {Op::BitOr, "bitor", OperandKind::None, 2, 1, false, StackPops::Fixed},
    {Op::BitXor, "bitxor", OperandKind::None, 2, 1, false, StackPops::Fixed},
    {Op::Equals, "equals", OperandKind::None, 2, 1, false, StackPops::Fixed},
    {Op::StrictEquals, "strictequals", OperandKind::None, 2, 1, false, StackPops::Fixed},
    {Op::LessThan, "lessthan", OperandKind::None, 2, 1, false, StackPops::Fixed},
    {Op::LessEquals, "lessequals", OperandKind::None, 2, 1, false, StackPops::Fixed},
    {Op::GreaterThan, "greaterthan", OperandKind::None, 2, 1, false, StackPops::Fixed},
    {Op::GreaterEquals, "greaterequals", OperandKind::None, 2, 1, false, StackPops::Fixed},

    {Op::IncrementI, "increment_i", OperandKind::None, 1, 1, false, StackPops::Fixed},
    {Op::DecrementI, "decrement_i", OperandKind::None, 1, 1, false, StackPops::Fixed},
    {Op::InclocalI, "inclocal_i", OperandKind::U30, 0, 0, false, StackPops::Fixed},
    {Op::DeclocalI, "declocal_i", OperandKind::U30, 0, 0, false, StackPops::Fixed},
    {Op::NegateI, "negate_i", OperandKind::None, 1, 1, false, StackPops::Fixed},
    {Op::AddI, "add_i", OperandKind::None, 2, 1, false, StackPops::Fixed},
    {Op::SubtractI, "subtract_i", OperandKind::None, 2, 1, false, StackPops::Fixed},
    {Op::MultiplyI, "multiply_i", OperandKind::None, 2, 1, false, StackPops::Fixed},

    {Op::GetLocal0, "getlocal0", OperandKind::None, 0, 1, false, StackPops::Fixed},
    {Op::GetLocal1, "getlocal1", OperandKind::None, 0, 1, false, StackPops::Fixed},
    {Op::GetLocal2, "getlocal2", OperandKind::None, 0, 1, false, StackPops::Fixed},
    {Op::GetLocal3, "getlocal3", OperandKind::None, 0, 1, false, StackPops::Fixed},
    {Op::SetLocal0, "setlocal0", OperandKind::None, 1, 0, false, StackPops::Fixed},
    {Op::SetLocal1, "setlocal1", OperandKind::None, 1, 0, false, StackPops::Fixed},
    {Op::SetLocal2, "setlocal2", OperandKind::None, 1, 0, false, StackPops::Fixed},
    {Op::SetLocal3, "setlocal3", OperandKind::None, 1, 0, false, StackPops::Fixed},

    {Op::LookupSwitch, "lookupswitch", OperandKind::LookupSwitch, 1, 0, false, StackPops::Fixed},
    {Op::NextName, "nextname", OperandKind::None, 2, 1, false, StackPops::Fixed},
    {Op::NextValue, "nextvalue", OperandKind::None, 2, 1, false, StackPops::Fixed},
    {Op::HasNext2, "hasnext2", OperandKind::U30x2, 0, 1, false, StackPops::Fixed},

    {Op::NewFunction, "newfunction", OperandKind::U30, 0, 1, false, StackPops::Fixed},
    {Op::NewObject, "newobject", OperandKind::U30, 0, 1, false, StackPops::TwiceArg},
    {Op::NewArray, "newarray", OperandKind::U30, 0, 1, false, StackPops::Arg},
    {Op::NewClass, "newclass", OperandKind::U30, 1, 1, false, StackPops::Fixed},
    {Op::CallMethod, "callmethod", OperandKind::U30x2, 0, 1, false, StackPops::ArgPlusOne},
    {Op::CallSuper, "callsuper", OperandKind::U30x2, 0, 1, false, StackPops::ArgPlusOne},
    {Op::GetOuterScope, "getouterscope", OperandKind::U30, 0, 1, false, StackPops::Fixed},
    {Op::DeleteProperty, "deleteproperty", OperandKind::U30, 1, 1, false, StackPops::Fixed},
    {Op::GetSlot, "getslot", OperandKind::U30, 0, 1, false, StackPops::Fixed},
    {Op::SetSlot, "setslot", OperandKind::U30, 1, 0, false, StackPops::Fixed},
    {Op::AsType, "astype", OperandKind::U30, 1, 1, false, StackPops::Fixed},
    {Op::InstanceOf, "instanceof", OperandKind::None, 2, 1, false, StackPops::Fixed},
    {Op::IsType, "istype", OperandKind::U30, 1, 1, false, StackPops::Fixed},

    {Op::PushImm, "push_imm", OperandKind::None, 0, 1, false, StackPops::Fixed},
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
  std::uint32_t pops = info->pops;
  switch (info->pops_kind) {
    case StackPops::Fixed:
      break;
    case StackPops::Arg:
      pops = aux;
      break;
    case StackPops::ArgPlusOne:
      pops = static_cast<std::uint32_t>(aux) + 1u;
      break;
    case StackPops::TwiceArg:
      pops = 2u * static_cast<std::uint32_t>(aux);
      break;
  }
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
    case Op::HasNext2:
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
