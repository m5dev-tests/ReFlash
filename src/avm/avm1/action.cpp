#include "avm/avm1/action.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <limits>
#include <string>
#include <utility>

#include "avm/avm1/clip.h"
#include "avm/avm2/interp.h"

namespace reflash::avm1 {
namespace {

// --- opcodes ---------------------------------------------------------------

enum Op : std::uint8_t {
  kActionEnd = 0x00,
  kNextFrame = 0x04,
  kPrevFrame = 0x05,
  kPlay = 0x06,
  kStop = 0x07,
  kToggleQuality = 0x08,
  kStopSounds = 0x09,
  kAdd = 0x0A,
  kSubtract = 0x0B,
  kMultiply = 0x0C,
  kDivide = 0x0D,
  kEquals = 0x0E,
  kLess = 0x0F,
  kAnd = 0x10,
  kOr = 0x11,
  kNot = 0x12,
  kStringEquals = 0x13,
  kStringLength = 0x14,
  kStringExtract = 0x15,
  kPop = 0x17,
  kToInteger = 0x18,
  kGetVariable = 0x1C,
  kSetVariable = 0x1D,
  kSetTarget2 = 0x20,
  kStringAdd = 0x21,
  kGetProperty = 0x22,
  kSetProperty = 0x23,
  kCloneSprite = 0x24,
  kRemoveSprite = 0x25,
  kTrace = 0x26,
  kStartDrag = 0x27,
  kEndDrag = 0x28,
  kStringLess = 0x29,
  kRandomNumber = 0x30,
  kMBStringLength = 0x31,
  kCharToAscii = 0x32,
  kAsciiToChar = 0x33,
  kGetTime = 0x34,
  kMBStringExtract = 0x35,
  kMBCharToAscii = 0x36,
  kMBAsciiToChar = 0x37,
  kDelete = 0x3A,
  kDelete2 = 0x3B,
  kDefineLocal = 0x3C,
  kCallFunction = 0x3D,
  kReturn = 0x3E,
  kModulo = 0x3F,
  kNewObject = 0x40,
  kDefineLocal2 = 0x41,
  kInitArray = 0x42,
  kInitObject = 0x43,
  kTypeOf = 0x44,
  kTargetPath = 0x45,
  kEnumerate = 0x46,
  kAdd2 = 0x47,
  kLess2 = 0x48,
  kEquals2 = 0x49,
  kToNumber = 0x4A,
  kToString = 0x4B,
  kPushDuplicate = 0x4C,
  kStackSwap = 0x4D,
  kGetMember = 0x4E,
  kSetMember = 0x4F,
  kIncrement = 0x50,
  kDecrement = 0x51,
  kCallMethod = 0x52,
  kNewMethod = 0x53,
  kInstanceOf = 0x54,
  kEnumerate2 = 0x55,
  kBitAnd = 0x60,
  kBitOr = 0x61,
  kBitXor = 0x62,
  kBitLShift = 0x63,
  kBitRShift = 0x64,
  kBitURShift = 0x65,
  kStrictEquals = 0x66,
  kGreater = 0x67,
  kStringGreater = 0x68,
  kExtends = 0x69,
  kGotoFrame = 0x81,
  kGetURL = 0x83,
  kStoreRegister = 0x87,
  kConstantPool = 0x88,
  kWaitForFrame = 0x8A,
  kSetTarget = 0x8B,
  kGoToLabel = 0x8C,
  kWaitForFrame2 = 0x8D,
  kDefineFunction2 = 0x8E,
  kWith = 0x94,
  kPush = 0x96,
  kJump = 0x99,
  kGetURL2 = 0x9A,
  kDefineFunction = 0x9B,
  kIf = 0x9D,
  kCall = 0x9E,
  kGotoFrame2 = 0x9F,
};

std::string hexByte(std::uint8_t value) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string out{"0x"};
  out.push_back(kDigits[(value >> 4) & 0x0F]);
  out.push_back(kDigits[value & 0x0F]);
  return out;
}

bool isStringAtom(Atom value) {
  return value.isObject() && value.asObject()->kind == GcKind::String;
}

std::string stringOfAtom(Atom value) {
  if (!isStringAtom(value)) {
    return {};
  }
  return std::string{globalStrings().view(static_cast<StringObject*>(value.asObject())->id)};
}

/// Flash's clip property index to name mapping (ActionGetProperty/SetProperty).
std::string_view propertyName(std::int32_t index) {
  static constexpr std::string_view kNames[] = {
      "_x",        "_y",           "_xscale",  "_yscale",      "_currentframe",
      "_totalframes", "_alpha",    "_visible", "_width",       "_height",
      "_rotation", "_target",      "_framesloaded", "_name",    "_droptarget",
      "_url",      "_highquality", "_focusrect", "_soundbuftime", "_quality",
      "_xmouse",   "_ymouse",      "_caption",
  };
  if (index < 0 || static_cast<std::size_t>(index) >= std::size(kNames)) {
    return {};
  }
  return kNames[index];
}

std::string typeOf(Atom value) {
  if (value.isUndefined()) {
    return "undefined";
  }
  if (value.isNull()) {
    return "null";
  }
  if (value.isBool()) {
    return "boolean";
  }
  if (value.isNumber()) {
    return "number";
  }
  if (isStringAtom(value)) {
    return "string";
  }
  if (isFunction(value)) {
    return "function";
  }
  return "object";
}

/// ECMA-262 ToNumber with ActionScript's string parsing.
double numberValue(Atom value) {
  if (value.isInt()) {
    return static_cast<double>(value.asInt());
  }
  if (value.isDouble()) {
    return value.asDouble();
  }
  if (value.isBool()) {
    return value.asBool() ? 1.0 : 0.0;
  }
  if (value.isNull()) {
    return 0.0;
  }
  if (value.isUndefined()) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  if (isStringAtom(value)) {
    std::string text = stringOfAtom(value);
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
      return 0.0;
    }
    const auto last = text.find_last_not_of(" \t\r\n");
    text = text.substr(first, last - first + 1);
    if (text.rfind("0x", 0) == 0 || text.rfind("0X", 0) == 0) {
      return static_cast<double>(std::strtoul(text.c_str() + 2, nullptr, 16));
    }
    char* end = nullptr;
    const double parsed = std::strtod(text.c_str(), &end);
    if (end == text.c_str() || (end != nullptr && *end != '\0')) {
      return std::numeric_limits<double>::quiet_NaN();
    }
    return parsed;
  }
  return std::numeric_limits<double>::quiet_NaN();
}

// --- bytecode reader -------------------------------------------------------

class Code {
 public:
  explicit Code(std::span<const std::uint8_t> bytes) : bytes_(bytes) {}

  bool atEnd() const noexcept { return pos_ >= bytes_.size(); }
  std::size_t position() const noexcept { return pos_; }

  bool u8(std::uint8_t& out) {
    if (pos_ >= bytes_.size()) {
      return false;
    }
    out = bytes_[pos_++];
    return true;
  }

  bool u16(std::uint16_t& out) {
    if (pos_ + 2 > bytes_.size()) {
      return false;
    }
    out = static_cast<std::uint16_t>(bytes_[pos_] | (bytes_[pos_ + 1] << 8));
    pos_ += 2;
    return true;
  }

  bool u32(std::uint32_t& out) {
    if (pos_ + 4 > bytes_.size()) {
      return false;
    }
    out = static_cast<std::uint32_t>(bytes_[pos_]) |
          (static_cast<std::uint32_t>(bytes_[pos_ + 1]) << 8) |
          (static_cast<std::uint32_t>(bytes_[pos_ + 2]) << 16) |
          (static_cast<std::uint32_t>(bytes_[pos_ + 3]) << 24);
    pos_ += 4;
    return true;
  }

  bool f32(float& out) {
    std::uint32_t bits = 0;
    if (!u32(bits)) {
      return false;
    }
    std::memcpy(&out, &bits, sizeof(out));
    return true;
  }

  bool f64(double& out) {
    std::uint32_t low = 0;
    std::uint32_t high = 0;
    if (!u32(low) || !u32(high)) {
      return false;
    }
    const std::uint64_t bits = static_cast<std::uint64_t>(low) |
                               (static_cast<std::uint64_t>(high) << 32);
    std::memcpy(&out, &bits, sizeof(out));
    return true;
  }

  bool cstring(std::string& out) {
    out.clear();
    while (pos_ < bytes_.size()) {
      const char ch = static_cast<char>(bytes_[pos_++]);
      if (ch == '\0') {
        return true;
      }
      out.push_back(ch);
    }
    return false;
  }

  std::span<const std::uint8_t> take(std::size_t count) {
    if (pos_ + count > bytes_.size()) {
      pos_ = bytes_.size();
      return {};
    }
    const auto slice = bytes_.subspan(pos_, count);
    pos_ += count;
    return slice;
  }

 private:
  std::span<const std::uint8_t> bytes_;
  std::size_t pos_{0};
};

/// Skips `count` whole actions starting at `code`'s current position.
bool skipActions(Code& code, std::size_t count) {
  for (std::size_t i = 0; i < count; ++i) {
    std::uint8_t opcode = 0;
    if (!code.u8(opcode)) {
      return false;
    }
    if (opcode < 0x80) {
      continue;
    }
    std::uint16_t length = 0;
    if (!code.u16(length)) {
      return false;
    }
    const auto payload = code.take(length);
    if (payload.size() != length) {
      return false;
    }
    if (opcode == 0x9B || opcode == 0x8E) {
      // DefineFunction/2 keep their body outside the action length.
      Code header{payload};
      std::string name;
      std::uint16_t param_count = 0;
      if (!header.cstring(name) || !header.u16(param_count)) {
        return false;
      }
      if (opcode == 0x8E) {
        std::uint8_t register_count = 0;
        std::uint16_t flags = 0;
        if (!header.u8(register_count) || !header.u16(flags)) {
          return false;
        }
      }
      for (std::uint16_t p = 0; p < param_count; ++p) {
        if (opcode == 0x8E) {
          std::uint8_t parameter_register = 0;
          if (!header.u8(parameter_register)) {
            return false;
          }
        }
        std::string parameter;
        if (!header.cstring(parameter)) {
          return false;
        }
      }
      std::uint16_t body_size = 0;
      if (!header.u16(body_size)) {
        return false;
      }
      if (code.take(body_size).size() != body_size) {
        return false;
      }
    }
  }
  return true;
}

/// One activation record: a bytecode block plus its operand stack window.

// --- tracing ---------------------------------------------------------------

/// `REFLASH_TRACE_ACTIONS=1` prints every dispatched opcode with its immediate
/// operands. Decoding the game's scripts otherwise needs a separate disassembler,
/// so the interpreter doubles as one.
bool traceActionsEnabled() {
  static const bool enabled = std::getenv("REFLASH_TRACE_ACTIONS") != nullptr;
  return enabled;
}

std::string_view opcodeName(std::uint8_t opcode) {
  switch (opcode) {
    case kActionEnd: return "End";
    case kNextFrame: return "NextFrame";
    case kPrevFrame: return "PrevFrame";
    case kPlay: return "Play";
    case kStop: return "Stop";
    case kAdd: return "Add";
    case kSubtract: return "Subtract";
    case kMultiply: return "Multiply";
    case kDivide: return "Divide";
    case kEquals: return "Equals";
    case kLess: return "Less";
    case kAnd: return "And";
    case kOr: return "Or";
    case kNot: return "Not";
    case kPop: return "Pop";
    case kToInteger: return "ToInteger";
    case kGetVariable: return "GetVariable";
    case kSetVariable: return "SetVariable";
    case kSetTarget2: return "SetTarget2";
    case kStringAdd: return "StringAdd";
    case kGetProperty: return "GetProperty";
    case kSetProperty: return "SetProperty";
    case kCloneSprite: return "CloneSprite";
    case kRemoveSprite: return "RemoveSprite";
    case kTrace: return "Trace";
    case kStartDrag: return "StartDrag";
    case kEndDrag: return "EndDrag";
    case kRandomNumber: return "RandomNumber";
    case kGetTime: return "GetTime";
    case kDelete: return "Delete";
    case kDelete2: return "Delete2";
    case kDefineLocal: return "DefineLocal";
    case kCallFunction: return "CallFunction";
    case kReturn: return "Return";
    case kModulo: return "Modulo";
    case kNewObject: return "NewObject";
    case kInitArray: return "InitArray";
    case kInitObject: return "InitObject";
    case kTypeOf: return "TypeOf";
    case kTargetPath: return "TargetPath";
    case kEnumerate: return "Enumerate";
    case kAdd2: return "Add2";
    case kLess2: return "Less2";
    case kEquals2: return "Equals2";
    case kToNumber: return "ToNumber";
    case kToString: return "ToString";
    case kPushDuplicate: return "PushDuplicate";
    case kStackSwap: return "StackSwap";
    case kGetMember: return "GetMember";
    case kSetMember: return "SetMember";
    case kIncrement: return "Increment";
    case kDecrement: return "Decrement";
    case kCallMethod: return "CallMethod";
    case kNewMethod: return "NewMethod";
    case kInstanceOf: return "InstanceOf";
    case kStrictEquals: return "StrictEquals";
    case kGreater: return "Greater";
    case kGotoFrame: return "GotoFrame";
    case kGetURL: return "GetURL";
    case kStoreRegister: return "StoreRegister";
    case kConstantPool: return "ConstantPool";
    case kSetTarget: return "SetTarget";
    case kGoToLabel: return "GotoLabel";
    case kDefineFunction2: return "DefineFunction2";
    case kWith: return "With";
    case kPush: return "Push";
    case kJump: return "Jump";
    case kGetURL2: return "GetURL2";
    case kDefineFunction: return "DefineFunction";
    case kIf: return "If";
    case kCall: return "Call";
    case kGotoFrame2: return "GotoFrame2";
    default: return "?";
  }
}

/// Renders the immediate operands of the opcode at `bytes` for the tracer.
std::string describeOperands(std::uint8_t opcode, std::span<const std::uint8_t> bytes) {
  Code code{bytes};
  std::string out;
  const auto append = [&out](std::string_view text) {
    if (!out.empty()) {
      out.push_back(' ');
    }
    for (const char ch : text) {
      if (ch == '\n') {
        out += "\\n";
      } else if (ch == '\r') {
        out += "\\r";
      } else if (ch == '\t') {
        out += "\\t";
      } else {
        out.push_back(ch);
      }
    }
  };
  switch (opcode) {
    case kPush: {
      std::uint8_t type = 0;
      while (code.u8(type)) {
        switch (type) {
          case 0: {
            std::string text;
            if (!code.cstring(text)) {
              return out;
            }
            append("\"" + text + "\"");
            break;
          }
          case 1: {  // float
            float value = 0.0f;
            if (!code.f32(value)) {
              return out;
            }
            append(std::to_string(static_cast<double>(value)));
            break;
          }
          case 2: append("null"); break;
          case 3: append("undefined"); break;
          case 4: {
            std::uint8_t reg = 0;
            if (!code.u8(reg)) {
              return out;
            }
            append("r" + std::to_string(reg));
            break;
          }
          case 5: {
            std::uint8_t flag = 0;
            if (!code.u8(flag)) {
              return out;
            }
            append(flag != 0 ? "true" : "false");
            break;
          }
          case 6: {
            double value = 0.0;
            if (!code.f64(value)) {
              return out;
            }
            append(std::to_string(value));
            break;
          }
          case 7: {
            std::uint32_t value = 0;
            if (!code.u32(value)) {
              return out;
            }
            append(std::to_string(static_cast<std::int32_t>(value)));
            break;
          }
          case 8:
          case 9: {
            std::uint32_t index = 0;
            if (type == 8) {
              std::uint8_t small = 0;
              if (!code.u8(small)) {
                return out;
              }
              index = small;
            } else {
              std::uint16_t wide = 0;
              if (!code.u16(wide)) {
                return out;
              }
              index = wide;
            }
            append("const[" + std::to_string(index) + "]");
            break;
          }
          default: return out;
        }
      }
      break;
    }
    case kGoToLabel:
    case kGetURL: {
      std::string text;
      (void)code.cstring(text);
      append("\"" + text + "\"");
      break;
    }
    case kGotoFrame:
    case kJump:
    case kSetTarget: {
      std::uint16_t value = 0;
      if (code.u16(value)) {
        append(std::to_string(value));
      }
      break;
    }
    case kConstantPool: {
      std::uint16_t count = 0;
      if (!code.u16(count)) {
        return out;
      }
      for (std::uint16_t i = 0; i < count; ++i) {
        std::string text;
        if (!code.cstring(text)) {
          break;
        }
        append("[" + std::to_string(i) + "]=\"" + text + "\"");
      }
      break;
    }
    case kDefineFunction:
    case kDefineFunction2: {
      std::string name;
      (void)code.cstring(name);
      append("\"" + name + "\"");
      break;
    }
    default:
      break;
  }
  return out;
}

struct Frame {
  std::span<const std::uint8_t> code;
  std::size_t ip{0};
  std::size_t stack_base{0};
  Atom this_value{Atom::undefined()};
  Atom locals{Atom::undefined()};
  std::vector<Atom> scope;
  std::array<Atom, 256> registers{};
  std::uint8_t register_count{0};
  std::vector<Atom> constant_pool;
};

/// Actions one script block may execute before it is abandoned. Flash aborts
/// runaway scripts after a few seconds; a fixed count is cheaper and stable.
constexpr std::size_t kActionBudget = 2'000'000;

class Machine {
 public:
  Machine(Runtime& runtime, DisplayObject* target, Atom this_value, std::vector<Atom> scope)
      : runtime_(runtime), target_(target), root_this_(this_value), root_scope_(std::move(scope)) {}

  Result execute(std::span<const std::uint8_t> code, std::span<const Atom> args = {},
                 const FunctionObject::Spec* spec = nullptr, std::uint8_t register_count = 0);

 private:
  Frame& frame() { return frames_.back(); }

  Result fail(std::string message) {
    Result result;
    result.status = Status::Failed;
    result.message = std::move(message);
    return result;
  }

  void push(Atom value) { stack_.push_back(value); }

  bool pop(Atom& out) {
    if (stack_.size() <= frame().stack_base) {
      return false;
    }
    out = stack_.back();
    stack_.pop_back();
    return true;
  }

  /// Pops `count` arguments into `args` (in call order).
  bool popArgs(std::size_t count, std::vector<Atom>& args) {
    // Arguments are pushed last-to-first, so the first pop is the first argument.
    args.assign(count, Atom::undefined());
    for (std::size_t i = 0; i < count; ++i) {
      if (!pop(args[i])) {
        return false;
      }
    }
    return true;
  }

  bool readPushValue(Code& code);

  /// Calls `function`. Native functions run inline; bytecode functions push a
  /// frame, and this returns with `completed == false`.
  void callValue(Atom function, Atom this_value, std::span<const Atom> args, Atom& out,
                 bool& completed);

  /// Calls and always produces a value, running any pushed frame to completion.
  Atom callAndRun(Atom function, Atom this_value, std::span<const Atom> args);

  Atom memberOf(Atom object, std::string_view name) {
    return runtime_.getMember(object, name);
  }

  Result runLoop(std::size_t stop_depth = 0);

  Runtime& runtime_;
  DisplayObject* target_{nullptr};
  Atom root_this_;
  std::vector<Atom> root_scope_;
  std::vector<Atom> stack_;
  std::vector<Frame> frames_;
  int depth_guard_{0};
  /// Actions executed by this script, capped so a runaway loop cannot freeze
  /// the player the way a real Flash script timeout would prevent.
  std::size_t budget_{kActionBudget};
};

bool Machine::readPushValue(Code& code) {
  std::uint8_t type = 0;
  if (!code.u8(type)) {
    return false;
  }
  switch (type) {
    case 0: {
      std::string text;
      if (!code.cstring(text)) {
        return false;
      }
      push(makeString(text));
      return true;
    }
    case 1: {
      float value = 0.0f;
      if (!code.f32(value)) {
        return false;
      }
      push(Atom::makeDouble(static_cast<double>(value)));
      return true;
    }
    case 2:
      push(Atom::null());
      return true;
    case 3:
      push(Atom::undefined());
      return true;
    case 4: {
      std::uint8_t index = 0;
      if (!code.u8(index)) {
        return false;
      }
      const Frame& current = frame();
      push(index < current.register_count ? current.registers[index] : Atom::undefined());
      return true;
    }
    case 5: {
      std::uint8_t value = 0;
      if (!code.u8(value)) {
        return false;
      }
      push(Atom::boolean(value != 0));
      return true;
    }
    case 6: {
      const auto bytes = code.take(8);
      if (bytes.size() != 8) {
        return false;
      }
      std::uint64_t raw = 0;
      for (int i = 0; i < 8; ++i) {
        raw |= static_cast<std::uint64_t>(bytes[static_cast<std::size_t>(i)]) << (8 * i);
      }
      double value = 0.0;
      std::memcpy(&value, &raw, sizeof value);
      // A few SWF writers store doubles with their 32-bit halves swapped. Take
      // that reading only when the plain one is denormal or absurd, so ordinary
      // constants keep their exact bit pattern.
      const double magnitude = std::abs(value);
      if (magnitude != 0.0 && (magnitude < 1e-30 || magnitude > 1e30)) {
        const std::uint64_t swapped = (raw << 32) | (raw >> 32);
        double alternate = 0.0;
        std::memcpy(&alternate, &swapped, sizeof alternate);
        const double alternate_magnitude = std::abs(alternate);
        if (alternate_magnitude > 1e-30 && alternate_magnitude < 1e30) {
          value = alternate;
        }
      }
      push(Atom::makeDouble(value));
      return true;
    }
    case 7: {
      std::uint32_t value = 0;
      if (!code.u32(value)) {
        return false;
      }
      push(Atom::makeInt(static_cast<std::int32_t>(value)));
      return true;
    }
    case 8: {
      std::uint8_t index = 0;
      if (!code.u8(index)) {
        return false;
      }
      push(index < frame().constant_pool.size() ? frame().constant_pool[index]
                                                : Atom::undefined());
      return true;
    }
    case 9: {
      std::uint16_t index = 0;
      if (!code.u16(index)) {
        return false;
      }
      push(index < frame().constant_pool.size() ? frame().constant_pool[index]
                                                : Atom::undefined());
      return true;
    }
    default:
      return false;
  }
}

namespace {

/// Binds a function's declared parameters into a fresh locals object and its
/// register slots, so both direct invokes and nested calls see the arguments.
// DefineFunction2 flag bits that preload a value into a fixed register slot.
enum : std::uint16_t {
  kPreloadThis = 0x0001,
  kPreloadParent = 0x0002,
  kPreloadRoot = 0x0004,
  kSuppressSuper = 0x0008,
  kPreloadSuper = 0x0010,
  kSuppressArguments = 0x0020,
  kPreloadArguments = 0x0040,
  kSuppressThis = 0x0080,
  kPreloadGlobal = 0x0100,
};

void bindParameters(Runtime& runtime, const FunctionObject::Spec& spec,
                    std::span<const Atom> args, Frame& frame) {
  const auto scope = std::span<const Atom>{frame.scope};
  const auto preload = [&frame](std::uint8_t slot, Atom value) {
    if (slot >= frame.registers.size()) {
      return;
    }
    frame.registers[slot] = value;
    frame.register_count =
        std::max(frame.register_count, static_cast<std::uint8_t>(slot + 1));
  };
  // SuppressThis only hides the `this` variable; a PreloadThis register still
  // receives the real value.
  const Atom this_value = frame.this_value;
  if ((spec.flags & kSuppressThis) != 0) {
    frame.this_value = Atom::undefined();
  }
  // Registers are numbered this, _root, _parent, _super, _arguments, _global,
  // skipping values the compiler suppressed: handlers that suppress `this`
  // read `_parent` from register 1. Flash 5-era compilers also emit
  // PreloadArguments when the body wants `_root`, so that bit allocates the
  // root slot too.
  std::uint8_t slot = 1;
  const auto preload_next = [&](Atom value) {
    preload(slot, value);
    ++slot;
  };
  const auto flagged = [&spec](std::uint16_t bit) { return (spec.flags & bit) != 0; };
  if (flagged(kPreloadThis) || !flagged(kSuppressThis)) {
    preload_next(this_value);
  }
  if (flagged(kPreloadRoot) || flagged(kPreloadArguments)) {
    preload_next(runtime.getVariable("_root", scope, frame.this_value));
  }
  if (flagged(kPreloadParent) || flagged(kSuppressThis)) {
    preload_next(runtime.getVariable("_parent", scope, this_value));
  }
  if (flagged(kPreloadSuper)) {
    preload_next(Atom::undefined());
  }
  if (flagged(kPreloadArguments)) {
    preload_next(makeArray(std::vector<Atom>{args.begin(), args.end()}));
  }
  if (flagged(kPreloadGlobal)) {
    preload_next(runtime.getVariable("_global", scope, frame.this_value));
  }

  Atom locals = makeObject();
  for (std::size_t i = 0; i < spec.parameters.size(); ++i) {
    const Atom value = i < args.size() ? args[i] : Atom::undefined();
    if (i < spec.parameter_registers.size() && spec.parameter_registers[i] != 0) {
      const std::uint8_t reg = spec.parameter_registers[i];
      if (reg < frame.registers.size()) {
        frame.registers[reg] = value;
        frame.register_count =
            std::max(frame.register_count, static_cast<std::uint8_t>(reg + 1));
      }
    }
    runtime.setMember(locals, spec.parameters[i], value);
  }
  frame.locals = locals;
  frame.scope.push_back(locals);
}

}  // namespace

void Machine::callValue(Atom function, Atom this_value, std::span<const Atom> args, Atom& out,
                        bool& completed) {
  completed = true;
  if (auto* fn = asFunction(function)) {
    if (fn->isNative()) {
      out = fn->invoke(runtime_, this_value, args);
      return;
    }
    if (depth_guard_ >= 64) {
      out = Atom::undefined();
      runtime_.warn("call depth limit reached; call ignored");
      return;
    }
    Frame next;
    next.code = fn->code();
    next.stack_base = stack_.size();
    next.this_value = fn->boundThis().isUndefined() ? this_value : fn->boundThis();
    next.register_count = fn->registerCount();
    next.scope = fn->scope();
    next.constant_pool = fn->spec().constant_pool;
    // Parameters live in a fresh locals object that shadows the captured scope.
    bindParameters(runtime_, fn->spec(), args, next);
    frames_.push_back(std::move(next));
    completed = false;
    return;
  }
  // Calling a non-function is a no-op that yields undefined, as in Flash.
  out = Atom::undefined();
}

Atom Machine::callAndRun(Atom function, Atom this_value, std::span<const Atom> args) {
  Atom out = Atom::undefined();
  bool completed = false;
  const std::size_t depth = frames_.size();
  callValue(function, this_value, args, out, completed);
  if (completed) {
    return out;
  }
  ++depth_guard_;
  // Runs until the callee returns, then resumes the caller's instruction stream.
  const Result nested = runLoop(depth);
  --depth_guard_;
  if (!nested.ok()) {
    runtime_.warn("nested call failed: " + nested.message);
  }
  if (frames_.size() <= depth) {
    Atom value;
    if (pop(value)) {
      out = value;
    }
  }
  return out;
}

Result Machine::execute(std::span<const std::uint8_t> code, std::span<const Atom> args,
                        const FunctionObject::Spec* spec, std::uint8_t register_count) {
  Frame root;
  root.code = code;
  root.stack_base = 0;
  root.this_value = root_this_;
  root.register_count = register_count;
  root.scope = root_scope_;
  if (spec != nullptr) {
    root.constant_pool = spec->constant_pool;
  }
  if (spec != nullptr) {
    bindParameters(runtime_, *spec, args, root);
  } else {
    // A timeline script has no frame of its own: its variables are the clip's,
    // so `function f(){}` and `DefineLocal` persist on the clip afterwards.
    root.locals = root_this_;
    if (root_this_.isObject()) {
      root.scope.push_back(root_this_);
    }
  }
  frames_.push_back(std::move(root));
  return runLoop();
}

Result Machine::runLoop(std::size_t stop_depth) {
  while (frames_.size() > stop_depth) {
    if (budget_ == 0) {
      return fail("script ran too long (action budget exhausted)");
    }
    --budget_;
    Frame& current = frame();
    if (current.ip >= current.code.size()) {
      // Running off the end of a block behaves like an implicit return.
      Atom value = Atom::undefined();
      frames_.pop_back();
      if (frames_.empty()) {
        Result result;
        result.value = value;
        return result;
      }
      stack_.push_back(value);
      continue;
    }

    Code code{current.code.subspan(current.ip)};
    std::uint8_t opcode = 0;
    if (!code.u8(opcode)) {
      return fail("truncated action block");
    }
    const auto traceAction = [opcode](std::span<const std::uint8_t> payload) {
      if (!traceActionsEnabled()) {
        return;
      }
      const auto operands = describeOperands(opcode, payload);
      std::fprintf(stderr, "[avm1] %-16s %s\n", std::string{opcodeName(opcode)}.c_str(),
                   operands.c_str());
    };

    const auto scopeSpan = [&current] {
      return std::span<const Atom>{current.scope};
    };

    if (opcode < 0x80) {
      current.ip += code.position();
      traceAction({});
      switch (opcode) {
        case kActionEnd: {
          frames_.pop_back();
          if (frames_.empty()) {
            Result result;
            return result;
          }
          stack_.push_back(Atom::undefined());
          continue;
        }
        case kNextFrame:
        case kPrevFrame: {
          if (target_ != nullptr) {
            if (auto* clip = dynamic_cast<MovieClipObject*>(target_)) {
              clip->step(opcode == kNextFrame ? 1 : -1);
            }
          }
          continue;
        }
        case kPlay:
          if (target_ != nullptr) {
            runtime_.play(*target_);
          }
          continue;
        case kStop:
          if (target_ != nullptr) {
            runtime_.stop(*target_);
          }
          continue;
        case kToggleQuality:
          continue;
        case kStopSounds:
          runtime_.stopAllSounds();
          continue;
        case kAdd:
        case kAdd2:
        case kStringAdd: {
          Atom right;
          Atom left;
          if (!pop(right) || !pop(left)) {
            return fail("Add: stack underflow");
          }
          if (opcode != kStringAdd && left.isNumber() && right.isNumber()) {
            push(Atom::makeDouble(numberValue(left) + numberValue(right)));
          } else {
            push(makeString(toString(left) + toString(right)));
          }
          continue;
        }
        case kSubtract:
        case kMultiply:
        case kDivide:
        case kModulo: {
          Atom right;
          Atom left;
          if (!pop(right) || !pop(left)) {
            return fail("arithmetic: stack underflow");
          }
          const double a = numberValue(left);
          const double b = numberValue(right);
          double value = 0.0;
          switch (opcode) {
            case kSubtract:
              value = a - b;
              break;
            case kMultiply:
              value = a * b;
              break;
            case kDivide:
              value = a / b;
              break;
            default:
              value = std::fmod(a, b);
              break;
          }
          push(Atom::makeDouble(value));
          continue;
        }
        case kEquals:
        case kEquals2:
        case kStrictEquals: {
          Atom right;
          Atom left;
          if (!pop(right) || !pop(left)) {
            return fail("Equals: stack underflow");
          }
          bool equal = false;
          if (opcode == kStrictEquals) {
            equal = avm2::atomStrictEquals(left, right);
            if (!equal && left.isNumber() && right.isNumber()) {
              equal = numberValue(left) == numberValue(right);
            }
          } else if (left.isNumber() && right.isNumber()) {
            equal = numberValue(left) == numberValue(right);
          } else if ((left.isNull() || left.isUndefined()) && (right.isNull() || right.isUndefined())) {
            equal = true;
          } else if (left.isNull() || left.isUndefined() || right.isNull() || right.isUndefined()) {
            equal = false;
          } else if (left.isObject() && right.isObject()) {
            equal = left.bits() == right.bits();
          } else {
            equal = toString(left) == toString(right);
          }
          push(Atom::boolean(equal));
          continue;
        }
        case kLess:
        case kLess2:
        case kStringLess:
        case kGreater:
        case kStringGreater: {
          Atom right;
          Atom left;
          if (!pop(right) || !pop(left)) {
            return fail("comparison: stack underflow");
          }
          const bool as_string = opcode == kStringLess || opcode == kStringGreater;
          const bool greater = opcode == kGreater || opcode == kStringGreater;
          bool result = false;
          if (as_string) {
            const int order = toString(left).compare(toString(right));
            result = greater ? order > 0 : order < 0;
          } else {
            const double a = numberValue(left);
            const double b = numberValue(right);
            result = greater ? a > b : a < b;
          }
          push(Atom::boolean(result));
          continue;
        }
        case kAnd:
        case kOr: {
          Atom right;
          Atom left;
          if (!pop(right) || !pop(left)) {
            return fail("logical: stack underflow");
          }
          const bool a = toBoolean(left);
          const bool b = toBoolean(right);
          push(Atom::boolean(opcode == kAnd ? (a && b) : (a || b)));
          continue;
        }
        case kNot: {
          Atom value;
          if (!pop(value)) {
            return fail("Not: stack underflow");
          }
          push(Atom::boolean(!toBoolean(value)));
          continue;
        }
        case kStringEquals: {
          Atom right;
          Atom left;
          if (!pop(right) || !pop(left)) {
            return fail("StringEquals: stack underflow");
          }
          push(Atom::boolean(toString(left) == toString(right)));
          continue;
        }
        case kStringLength:
        case kMBStringLength: {
          Atom value;
          if (!pop(value)) {
            return fail("StringLength: stack underflow");
          }
          push(Atom::makeInt(static_cast<std::int32_t>(toString(value).size())));
          continue;
        }
        case kStringExtract:
        case kMBStringExtract: {
          Atom count;
          Atom index;
          Atom text;
          if (!pop(count) || !pop(index) || !pop(text)) {
            return fail("StringExtract: stack underflow");
          }
          const std::string source = toString(text);
          const auto start = static_cast<std::size_t>(std::max<std::int32_t>(0, index.toInt32()));
          const auto length = static_cast<std::size_t>(std::max<std::int32_t>(0, count.toInt32()));
          push(makeString(start < source.size() ? source.substr(start, length) : std::string{}));
          continue;
        }
        case kPop: {
          Atom ignored;
          if (!pop(ignored)) {
            return fail("Pop: stack underflow");
          }
          continue;
        }
        case kToInteger: {
          Atom value;
          if (!pop(value)) {
            return fail("ToInteger: stack underflow");
          }
          push(Atom::makeInt(static_cast<std::int32_t>(numberValue(value))));
          continue;
        }
        case kToNumber: {
          Atom value;
          if (!pop(value)) {
            return fail("ToNumber: stack underflow");
          }
          push(Atom::makeDouble(numberValue(value)));
          continue;
        }
        case kToString: {
          Atom value;
          if (!pop(value)) {
            return fail("ToString: stack underflow");
          }
          push(makeString(toString(value)));
          continue;
        }
        case kTypeOf: {
          Atom value;
          if (!pop(value)) {
            return fail("TypeOf: stack underflow");
          }
          push(makeString(typeOf(value)));
          continue;
        }
        case kIncrement:
        case kDecrement: {
          Atom value;
          if (!pop(value)) {
            return fail("Increment: stack underflow");
          }
          push(Atom::makeDouble(numberValue(value) + (opcode == kIncrement ? 1.0 : -1.0)));
          continue;
        }
        case kGetVariable: {
          Atom name;
          if (!pop(name)) {
            return fail("GetVariable: stack underflow");
          }
          push(runtime_.getVariable(toString(name), scopeSpan(), current.this_value));
          continue;
        }
        case kSetVariable: {
          // Stack: name, value (value on top). The Flash compiler pushes the
          // name first so the value it computes can land on top of it.
          Atom name;
          Atom value;
          if (!pop(value) || !pop(name)) {
            return fail("SetVariable: stack underflow");
          }
          runtime_.setVariable(toString(name), value, scopeSpan(), current.this_value);
          continue;
        }
        case kSetTarget2: {
          Atom name;
          if (!pop(name)) {
            return fail("SetTarget2: stack underflow");
          }
          const auto path = toString(name);
          DisplayObject* next = runtime_.resolveTarget(path, runtime_.currentTarget());
          runtime_.pushTarget(next != nullptr ? next : runtime_.currentTarget());
          continue;
        }
        case kGetProperty: {
          Atom index;
          Atom object;
          if (!pop(index) || !pop(object)) {
            return fail("GetProperty: stack underflow");
          }
          Atom value = Atom::undefined();
          if (DisplayObject* clip = runtime_.resolveClip(object, target_)) {
            runtime_.readClipProperty(*clip, propertyName(index.toInt32()), value);
          }
          push(value);
          continue;
        }
        case kSetProperty: {
          Atom index;
          Atom object;
          Atom value;
          if (!pop(index) || !pop(object) || !pop(value)) {
            return fail("SetProperty: stack underflow");
          }
          if (DisplayObject* clip = runtime_.resolveClip(object, target_)) {
            runtime_.writeClipProperty(*clip, propertyName(index.toInt32()), value);
          }
          continue;
        }
        case kCloneSprite:
        case kRemoveSprite:
        case kStartDrag:
        case kEndDrag:
          // Sprite cloning and dragging are not modelled yet.
          continue;
        case kTrace: {
          Atom value;
          if (!pop(value)) {
            return fail("Trace: stack underflow");
          }
          runtime_.trace(toString(value));
          continue;
        }
        case kRandomNumber: {
          Atom bound;
          if (!pop(bound)) {
            return fail("RandomNumber: stack underflow");
          }
          const auto limit = std::max<std::int32_t>(0, bound.toInt32());
          push(Atom::makeInt(limit <= 1 ? 0 : static_cast<std::int32_t>(std::rand() % limit)));
          continue;
        }
        case kCharToAscii:
        case kMBCharToAscii: {
          Atom value;
          if (!pop(value)) {
            return fail("CharToAscii: stack underflow");
          }
          const std::string text = toString(value);
          push(Atom::makeInt(text.empty()
                                 ? 0
                                 : static_cast<std::int32_t>(static_cast<unsigned char>(text.front()))));
          continue;
        }
        case kAsciiToChar:
        case kMBAsciiToChar: {
          Atom value;
          if (!pop(value)) {
            return fail("AsciiToChar: stack underflow");
          }
          push(makeString(std::string(1, static_cast<char>(value.toInt32() & 0xFF))));
          continue;
        }
        case kGetTime: {
          const double seconds = static_cast<double>(std::time(nullptr));
          push(Atom::makeDouble(seconds * 1000.0));
          continue;
        }
        case kDelete: {
          Atom name;
          Atom object;
          if (!pop(name) || !pop(object)) {
            return fail("Delete: stack underflow");
          }
          push(Atom::boolean(runtime_.deleteMember(object, toString(name))));
          continue;
        }
        case kDelete2: {
          Atom name;
          if (!pop(name)) {
            return fail("Delete2: stack underflow");
          }
          runtime_.deleteVariable(toString(name), scopeSpan(), current.this_value);
          continue;
        }
        case kDefineLocal:
        case kDefineLocal2: {
          // Stack: name, value (value on top).
          Atom value = Atom::undefined();
          if (opcode == kDefineLocal && !pop(value)) {
            return fail("DefineLocal: stack underflow");
          }
          Atom name;
          if (!pop(name)) {
            return fail("DefineLocal: stack underflow");
          }
          runtime_.setMember(current.locals, toString(name), value);
          continue;
        }
        case kCallFunction:
        case kNewObject: {
          // Stack: arg1..argN, numArgs, name (name on top).
          Atom name;
          Atom count_atom;
          if (!pop(name) || !pop(count_atom)) {
            return fail("CallFunction: stack underflow");
          }
          std::vector<Atom> args;
          if (!popArgs(static_cast<std::size_t>(std::max<std::int32_t>(0, count_atom.toInt32())),
                       args)) {
            return fail("CallFunction: stack underflow");
          }
          const Atom function = runtime_.getVariable(toString(name), scopeSpan(), current.this_value);
          const Atom result = callAndRun(function, runtime_.currentThis(), args);
          push(opcode == kNewObject && !result.isObject() ? makeObject() : result);
          continue;
        }
        case kReturn: {
          Atom value;
          if (!pop(value)) {
            return fail("Return: stack underflow");
          }
          frames_.pop_back();
          if (frames_.empty()) {
            Result result;
            result.status = Status::Returned;
            result.value = value;
            return result;
          }
          stack_.push_back(value);
          continue;
        }
        case kInitArray: {
          // The element count is a stack value, not an inline operand.
          Atom count_atom;
          if (!pop(count_atom)) {
            return fail("InitArray: stack underflow");
          }
          const auto count =
              static_cast<std::uint32_t>(std::max<std::int32_t>(0, count_atom.toInt32()));
          if (count > 65536) {
            return fail("InitArray: unreasonable element count");
          }
          std::vector<Atom> elements;
          if (!popArgs(count, elements)) {
            return fail("InitArray: stack underflow");
          }
          push(makeArray(std::move(elements)));
          continue;
        }
        case kInitObject: {
          Atom count_atom;
          if (!pop(count_atom)) {
            return fail("InitObject: stack underflow");
          }
          const auto count =
              static_cast<std::uint32_t>(std::max<std::int32_t>(0, count_atom.toInt32()));
          if (count > 65536) {
            return fail("InitObject: unreasonable property count");
          }
          std::vector<std::pair<std::string, Atom>> entries(count);
          for (std::size_t i = count; i-- > 0;) {
            Atom value;
            Atom name;
            if (!pop(value) || !pop(name)) {
              return fail("InitObject: stack underflow");
            }
            entries[i] = {toString(name), value};
          }
          Atom object = makeObject();
          for (const auto& [name, value] : entries) {
            runtime_.setMember(object, name, value);
          }
          push(object);
          continue;
        }
        case kTargetPath: {
          Atom value;
          if (!pop(value)) {
            return fail("TargetPath: stack underflow");
          }
          if (DisplayObject* clip = runtime_.resolveClip(value)) {
            push(makeString(runtime_.targetPath(*clip)));
          } else {
            push(makeString(""));
          }
          continue;
        }
        case kEnumerate:
        case kEnumerate2: {
          Atom value;
          if (!pop(value)) {
            return fail("Enumerate: stack underflow");
          }
          push(runtime_.makeEnumerator(value));
          continue;
        }
        case kPushDuplicate: {
          if (stack_.size() <= current.stack_base) {
            return fail("PushDuplicate: empty stack");
          }
          push(stack_.back());
          continue;
        }
        case kStackSwap: {
          if (stack_.size() < current.stack_base + 2) {
            return fail("StackSwap: stack underflow");
          }
          std::swap(stack_[stack_.size() - 1], stack_[stack_.size() - 2]);
          continue;
        }
        case kGetMember: {
          Atom name;
          Atom object;
          if (!pop(name) || !pop(object)) {
            return fail("GetMember: stack underflow");
          }
          push(memberOf(object, toString(name)));
          continue;
        }
        case kSetMember: {
          // Stack: object, name, value (value on top).
          Atom value;
          Atom name;
          Atom object;
          if (!pop(value) || !pop(name) || !pop(object)) {
            return fail("SetMember: stack underflow");
          }
          runtime_.setMember(object, toString(name), value);
          continue;
        }
        case kCallMethod:
        case kNewMethod: {
          // Stack: arg1..argN, numArgs, object, methodName (name on top).
          Atom name;
          Atom object;
          Atom count_atom;
          if (!pop(name) || !pop(object) || !pop(count_atom)) {
            return fail("CallMethod: stack underflow");
          }
          std::vector<Atom> args;
          if (!popArgs(static_cast<std::size_t>(std::max<std::int32_t>(0, count_atom.toInt32())),
                       args)) {
            return fail("CallMethod: stack underflow");
          }
          const Atom function = memberOf(object, toString(name));
          const Atom result = callAndRun(function, object, args);
          push(opcode == kNewMethod && !result.isObject() ? makeObject() : result);
          continue;
        }
        case kInstanceOf: {
          Atom constructor;
          Atom value;
          if (!pop(constructor) || !pop(value)) {
            return fail("InstanceOf: stack underflow");
          }
          push(Atom::boolean(false));
          continue;
        }
        case kBitAnd:
        case kBitOr:
        case kBitXor:
        case kBitLShift:
        case kBitRShift:
        case kBitURShift: {
          Atom right;
          Atom left;
          if (!pop(right) || !pop(left)) {
            return fail("bitwise: stack underflow");
          }
          const auto a = left.toInt32();
          const auto b = right.toInt32();
          std::int32_t result = 0;
          switch (opcode) {
            case kBitAnd:
              result = a & b;
              break;
            case kBitOr:
              result = a | b;
              break;
            case kBitXor:
              result = a ^ b;
              break;
            case kBitLShift:
              result = static_cast<std::int32_t>(static_cast<std::uint32_t>(a) << (b & 31));
              break;
            case kBitRShift:
              result = a >> (b & 31);
              break;
            default:
              result = static_cast<std::int32_t>(static_cast<std::uint32_t>(a) >> (b & 31));
              break;
          }
          push(Atom::makeInt(result));
          continue;
        }
        case kExtends: {
          Atom base;
          Atom derived;
          if (!pop(base) || !pop(derived)) {
            return fail("Extends: stack underflow");
          }
          continue;
        }
        case kGotoFrame: {
          std::uint16_t frame_number = 0;
          if (!code.u16(frame_number)) {
            return fail("GotoFrame: truncated frame");
          }
          current.ip += code.position();
          if (target_ != nullptr) {
            runtime_.gotoFrame(*target_, static_cast<std::int32_t>(frame_number) + 1, false);
          }
          continue;
        }
        case kGotoFrame2: {
          std::uint8_t flags = 0;
          if (!code.u8(flags)) {
            return fail("GotoFrame2: truncated flags");
          }
          if ((flags & 0x01u) != 0) {
            std::uint16_t bias = 0;
            if (!code.u16(bias)) {
              return fail("GotoFrame2: truncated scene bias");
            }
          }
          current.ip += code.position();
          const bool play = (flags & 0x02u) != 0;
          Atom frame_value;
          if (!pop(frame_value)) {
            return fail("GotoFrame2: stack underflow");
          }
          if (target_ != nullptr) {
            if (frame_value.isNumber()) {
              runtime_.gotoFrame(*target_, frame_value.toInt32(), play);
            } else {
              runtime_.gotoFrame(*target_, toString(frame_value), play);
            }
          }
          continue;
        }
        case kGoToLabel: {
          std::string label;
          if (!code.cstring(label)) {
            return fail("GoToLabel: truncated label");
          }
          current.ip += code.position();
          if (target_ != nullptr) {
            runtime_.gotoFrame(*target_, label, true);
          }
          continue;
        }
        case kSetTarget: {
          std::string path;
          if (!code.cstring(path)) {
            return fail("SetTarget: truncated path");
          }
          current.ip += code.position();
          DisplayObject* next = runtime_.resolveTarget(path, runtime_.currentTarget());
          runtime_.pushTarget(next != nullptr ? next : runtime_.currentTarget());
          continue;
        }
        case kIf:
        case kJump: {
          std::uint16_t raw = 0;
          if (!code.u16(raw)) {
            return fail("branch: truncated offset");
          }
          current.ip += code.position();
          bool take = true;
          if (opcode == kIf) {
            Atom condition;
            if (!pop(condition)) {
              return fail("If: stack underflow");
            }
            take = toBoolean(condition);
          }
          if (!take) {
            continue;
          }
          const auto offset = static_cast<std::int16_t>(raw);
          const auto target_ip = static_cast<std::int64_t>(current.ip) + offset;
          if (target_ip < 0 || static_cast<std::size_t>(target_ip) > current.code.size()) {
            return fail("branch: offset out of range");
          }
          current.ip = static_cast<std::size_t>(target_ip);
          continue;
        }
        case kWaitForFrame:
        case kWaitForFrame2: {
          std::uint16_t frame_number = 0;
          std::uint8_t skip = 0;
          if (opcode == kWaitForFrame) {
            if (!code.u16(frame_number) || !code.u8(skip)) {
              return fail("WaitForFrame: truncated operands");
            }
          } else {
            if (!code.u8(skip)) {
              return fail("WaitForFrame2: truncated skip count");
            }
            Atom frame_value;
            if (!pop(frame_value)) {
              return fail("WaitForFrame2: stack underflow");
            }
            frame_number = static_cast<std::uint16_t>(
                std::max<std::int32_t>(0, frame_value.toInt32()));
          }
          current.ip += code.position();
          if (target_ != nullptr) {
            const auto* clip = dynamic_cast<const MovieClipObject*>(target_);
            const auto loaded = clip != nullptr ? clip->loadedFrames() : 0;
            if (loaded < frame_number && skip > 0) {
              Code rest{current.code.subspan(current.ip)};
              if (!skipActions(rest, skip)) {
                return fail("WaitForFrame: skipped past the end of the block");
              }
              current.ip += rest.position();
            }
          }
          continue;
        }
        case kWith: {
          std::uint16_t length = 0;
          if (!code.u16(length)) {
            return fail("With: truncated length");
          }
          current.ip += code.position();
          Atom object;
          if (!pop(object)) {
            return fail("With: stack underflow");
          }
          const auto body = current.code.subspan(current.ip, std::min<std::size_t>(
                                                           length, current.code.size() - current.ip));
          current.ip += body.size();
          Frame with_frame;
          with_frame.code = body;
          with_frame.stack_base = stack_.size();
          with_frame.this_value = current.this_value;
          with_frame.locals = current.locals;
          with_frame.scope = current.scope;
          with_frame.scope.push_back(object);
          with_frame.registers = current.registers;
          with_frame.register_count = current.register_count;
          frames_.push_back(std::move(with_frame));
          continue;
        }
        case kCall: {
          Atom frame_value;
          if (!pop(frame_value)) {
            return fail("Call: stack underflow");
          }
          runtime_.callFrameScript(frame_value, target_);
          continue;
        }
        case kGetURL: {
          std::string url;
          std::string window;
          if (!code.cstring(url) || !code.cstring(window)) {
            return fail("GetURL: truncated strings");
          }
          current.ip += code.position();
          runtime_.warn("GetURL(" + url + ") is not supported yet");
          continue;
        }
        default:
          return fail("unsupported action " + hexByte(opcode));
      }
    }

    // Extended action: a UI16 payload length follows the opcode.
    std::uint16_t length = 0;
    if (!code.u16(length)) {
      return fail("truncated action length");
    }
    const auto payload = code.take(length);
    if (payload.size() != length) {
      return fail("action overruns the block");
    }
    current.ip += code.position();
    traceAction(payload);

    switch (opcode) {
      case kPush: {
        Code values{payload};
        while (!values.atEnd()) {
          if (!readPushValue(values)) {
            return fail("Push: malformed value list");
          }
        }
        continue;
      }
      case kConstantPool: {
        Code pool{payload};
        std::uint16_t count = 0;
        if (!pool.u16(count)) {
          return fail("ConstantPool: truncated count");
        }
        auto& entries = frame().constant_pool;
        entries.clear();
        entries.reserve(count);
        for (std::uint16_t i = 0; i < count; ++i) {
          std::string text;
          if (!pool.cstring(text)) {
            return fail("ConstantPool: truncated string");
          }
          entries.push_back(makeString(text));
        }
        continue;
      }
      case kStoreRegister: {
        Code reader{payload};
        std::uint8_t index = 0;
        if (!reader.u8(index)) {
          return fail("StoreRegister: truncated register");
        }
        // The value stays on the stack; compilers follow StoreRegister with Pop.
        if (stack_.empty()) {
          return fail("StoreRegister: stack underflow");
        }
        const Atom value = stack_.back();
        if (index < current.registers.size()) {
          current.registers[index] = value;
          if (index >= current.register_count) {
            current.register_count = static_cast<std::uint8_t>(index + 1);
          }
        }
        continue;
      }
      case kDefineFunction:
      case kDefineFunction2: {
        Code reader{payload};
        FunctionObject::Spec spec;
        std::uint16_t param_count = 0;
        if (!reader.cstring(spec.name) || !reader.u16(param_count)) {
          return fail("DefineFunction: truncated header");
        }
        if (opcode == kDefineFunction2) {
          if (!reader.u8(spec.register_count) || !reader.u16(spec.flags)) {
            return fail("DefineFunction2: truncated header");
          }
        }
        spec.parameters.resize(param_count);
        spec.parameter_registers.assign(param_count, 0);
        for (std::uint16_t i = 0; i < param_count; ++i) {
          // DefineFunction2 prefixes every parameter with its register slot.
          if (opcode == kDefineFunction2 && !reader.u8(spec.parameter_registers[i])) {
            return fail("DefineFunction2: truncated parameter register");
          }
          if (!reader.cstring(spec.parameters[i])) {
            return fail("DefineFunction: truncated parameter name");
          }
        }
        std::uint16_t body_size = 0;
        if (!reader.u16(body_size)) {
          return fail("DefineFunction: truncated body size");
        }
        // The body follows the action rather than living inside its length
        // field, so it is read from the stream past the payload.
        const auto body = code.take(body_size);
        if (body.size() != body_size) {
          return fail("DefineFunction: body overruns the action block");
        }
        current.ip += body_size;
        spec.code.assign(body.begin(), body.end());
        spec.constant_pool = frame().constant_pool;
        const std::string function_name = spec.name;
        Atom function = FunctionObject::makeBytecode(std::move(spec), current.scope,
                                                     current.this_value);
        // A named function is defined like a variable: on the timeline's clip.
        if (!function_name.empty()) {
          runtime_.setVariable(function_name, function, scopeSpan(), current.this_value);
        }
        push(function);
        continue;
      }
      case kGotoFrame: {
        Code reader{payload};
        std::uint16_t frame_number = 0;
        if (!reader.u16(frame_number)) {
          return fail("GotoFrame: truncated frame");
        }
        if (target_ != nullptr) {
          runtime_.gotoFrame(*target_, static_cast<std::int32_t>(frame_number) + 1, false);
        }
        continue;
      }
      case kGotoFrame2: {
        Code reader{payload};
        std::uint8_t flags = 0;
        if (!reader.u8(flags)) {
          return fail("GotoFrame2: truncated flags");
        }
        if ((flags & 0x01u) != 0) {
          std::uint16_t bias = 0;
          if (!reader.u16(bias)) {
            return fail("GotoFrame2: truncated scene bias");
          }
        }
        Atom frame_value;
        if (!pop(frame_value)) {
          return fail("GotoFrame2: stack underflow");
        }
        if (target_ != nullptr) {
          if (frame_value.isNumber()) {
            runtime_.gotoFrame(*target_, frame_value.toInt32(), (flags & 0x02u) != 0);
          } else {
            runtime_.gotoFrame(*target_, toString(frame_value), (flags & 0x02u) != 0);
          }
        }
        continue;
      }
      case kGoToLabel: {
        Code reader{payload};
        std::string label;
        if (!reader.cstring(label)) {
          return fail("GoToLabel: truncated label");
        }
        if (target_ != nullptr) {
          runtime_.gotoFrame(*target_, label, true);
        }
        continue;
      }
      case kSetTarget: {
        Code reader{payload};
        std::string path;
        if (!reader.cstring(path)) {
          return fail("SetTarget: truncated path");
        }
        DisplayObject* next = runtime_.resolveTarget(path, runtime_.currentTarget());
        runtime_.pushTarget(next != nullptr ? next : runtime_.currentTarget());
        continue;
      }
      case kIf:
      case kJump: {
        Code reader{payload};
        std::uint16_t raw = 0;
        if (!reader.u16(raw)) {
          return fail("branch: truncated offset");
        }
        bool take = true;
        if (opcode == kIf) {
          Atom condition;
          if (!pop(condition)) {
            return fail("If: stack underflow");
          }
          take = toBoolean(condition);
        }
        if (!take) {
          continue;
        }
        const auto offset = static_cast<std::int16_t>(raw);
        const auto target_ip = static_cast<std::int64_t>(current.ip) + offset;
        if (target_ip < 0 || static_cast<std::size_t>(target_ip) > current.code.size()) {
          return fail("branch: offset out of range");
        }
        current.ip = static_cast<std::size_t>(target_ip);
        continue;
      }
      case kWaitForFrame:
      case kWaitForFrame2: {
        Code reader{payload};
        std::uint16_t frame_number = 0;
        std::uint8_t skip = 0;
        if (opcode == kWaitForFrame) {
          if (!reader.u16(frame_number) || !reader.u8(skip)) {
            return fail("WaitForFrame: truncated operands");
          }
        } else {
          if (!reader.u8(skip)) {
            return fail("WaitForFrame2: truncated skip count");
          }
          Atom frame_value;
          if (!pop(frame_value)) {
            return fail("WaitForFrame2: stack underflow");
          }
          frame_number =
              static_cast<std::uint16_t>(std::max<std::int32_t>(0, frame_value.toInt32()));
        }
        if (target_ != nullptr) {
          const auto* clip = dynamic_cast<const MovieClipObject*>(target_);
          const auto loaded = clip != nullptr ? clip->loadedFrames() : 0;
          if (loaded < frame_number && skip > 0) {
            Code rest{current.code.subspan(current.ip)};
            if (!skipActions(rest, skip)) {
              return fail("WaitForFrame: skipped past the end of the block");
            }
            current.ip += rest.position();
          }
        }
        continue;
      }
      case kWith: {
        // The whole payload is the block; it runs with the object as innermost scope.
        Atom object;
        if (!pop(object)) {
          return fail("With: stack underflow");
        }
        Frame with_frame;
        with_frame.code = payload;
        with_frame.stack_base = stack_.size();
        with_frame.this_value = current.this_value;
        with_frame.locals = current.locals;
        with_frame.scope = current.scope;
        with_frame.scope.push_back(object);
        with_frame.registers = current.registers;
        with_frame.register_count = current.register_count;
        frames_.push_back(std::move(with_frame));
        continue;
      }
      case kCall: {
        Atom frame_value;
        if (!pop(frame_value)) {
          return fail("Call: stack underflow");
        }
        runtime_.callFrameScript(frame_value, target_);
        continue;
      }
      case kGetURL: {
        Code reader{payload};
        std::string url;
        std::string window;
        if (!reader.cstring(url) || !reader.cstring(window)) {
          return fail("GetURL: truncated strings");
        }
        runtime_.warn("GetURL(" + url + ") is not supported yet");
        continue;
      }
      case kGetURL2: {
        // Flags: 0x01 GET, 0x40 loadMovie, 0x80 loadVariables.
        std::uint8_t flags = 0;
        if (!code.u8(flags)) {
          return fail("GetURL2: truncated flags");
        }
        current.ip += code.position() - 1;
        Atom window;
        Atom url;
        (void)pop(window);
        (void)pop(url);
        if ((flags & 0x40) != 0) {
          // loadMovie: the second operand is the target clip or level.
          DisplayObject* target = runtime_.resolveClip(window);
          if (target == nullptr) {
            target = runtime_.resolveTarget(toString(window), runtime_.currentTarget());
          }
          if (target != nullptr) {
            (void)runtime_.loadMovieInto(*target, toString(url));
          } else {
            runtime_.warn("GetURL2: unknown loadMovie target '" + toString(window) + "'");
          }
        } else if ((flags & 0x80) != 0) {
          runtime_.warn("GetURL2: loadVariables is not supported yet");
        } else {
          runtime_.warn("GetURL2(" + toString(url) + ") navigation is not supported yet");
        }
        continue;
      }
      default:
        return fail("unsupported extended action " + hexByte(opcode));
    }
  }

  Result result;
  return result;
}

}  // namespace

// --- FunctionObject --------------------------------------------------------

FunctionObject::FunctionObject(std::string name, Native native, Spec spec, std::vector<Atom> scope,
                               Atom bound_this)
    : ScriptObject(nullptr, GcKind::Closure),
      name_(std::move(name)),
      native_(std::move(native)),
      spec_(std::move(spec)),
      scope_(std::move(scope)),
      bound_this_(bound_this) {}

Atom FunctionObject::makeNative(std::string name, Native body) {
  auto* fn = defaultHeap().allocate<FunctionObject>(std::move(name), std::move(body), Spec{},
                                                   std::vector<Atom>{}, Atom::undefined());
  return Atom::makeObject(fn);
}

Atom FunctionObject::makeBytecode(Spec spec, std::vector<Atom> scope, Atom bound_this) {
  std::string name = spec.name;
  auto* fn = defaultHeap().allocate<FunctionObject>(std::move(name), Native{}, std::move(spec),
                                                   std::move(scope), bound_this);
  return Atom::makeObject(fn);
}

Atom FunctionObject::invoke(Runtime& runtime, Atom this_value, std::span<const Atom> args) {
  if (native_) {
    return native_(runtime, this_value, args);
  }
  const Atom effective_this = bound_this_.isUndefined() ? this_value : bound_this_;
  const Result result = runWithThis(runtime, spec_.code, nullptr, effective_this, scope_,
                                    spec_.register_count, args, &spec_);
  if (!result.ok()) {
    runtime.warn("function '" + name_ + "' failed: " + result.message);
  }
  return result.value;
}

void FunctionObject::traceChildren(std::vector<GCObject*>& out) const {
  ScriptObject::traceChildren(out);
  for (const auto& value : scope_) {
    if (value.isObject()) {
      out.push_back(value.asObject());
    }
  }
  if (bound_this_.isObject()) {
    out.push_back(bound_this_.asObject());
  }
}

bool isFunction(Atom value) {
  return value.isObject() && value.asObject()->kind == GcKind::Closure &&
         dynamic_cast<FunctionObject*>(value.asObject()) != nullptr;
}

FunctionObject* asFunction(Atom value) {
  return isFunction(value) ? static_cast<FunctionObject*>(value.asObject()) : nullptr;
}

Atom makeObject() {
  return Atom::makeObject(defaultHeap().allocate<avm2::ScriptObject>(nullptr, GcKind::Object));
}

Atom makeArray(std::vector<Atom> elements) {
  auto* array = defaultHeap().allocate<avm2::ArrayObject>(nullptr);
  array->elements() = std::move(elements);
  return Atom::makeObject(array);
}

StringId internName(std::string_view name) {
  return globalStrings().intern(name);
}

Atom makeString(std::string_view text) {
  return Atom::makeObject(defaultHeap().allocate<StringObject>(globalStrings().intern(text)));
}

std::string toString(Atom value) {
  if (isStringAtom(value)) {
    return stringOfAtom(value);
  }
  return avm2::atomToString(value);
}

double toNumber(Atom value) {
  return numberValue(value);
}

bool toBoolean(Atom value) {
  return value.toBoolean();
}

Result run(Runtime& runtime, std::span<const std::uint8_t> code, DisplayObject* target) {
  Atom this_value = Atom::undefined();
  if (target != nullptr) {
    this_value = runtime.clipValue(*target);
  }
  return runWithThis(runtime, code, target, this_value, {});
}

Result runWithThis(Runtime& runtime, std::span<const std::uint8_t> code, DisplayObject* target,
                   Atom this_value, std::vector<Atom> scope, std::uint8_t register_count,
                   std::span<const Atom> args, const FunctionObject::Spec* spec) {
  if (code.empty()) {
    return Result{};
  }
  Machine machine{runtime, target, this_value, std::move(scope)};
  return machine.execute(code, args, spec, register_count);
}

}  // namespace reflash::avm1
