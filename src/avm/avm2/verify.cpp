#include "avm/avm2/verify.h"

#include <algorithm>
#include <cstdio>
#include <string>

namespace reflash::avm2 {
namespace {

constexpr std::uint32_t kUnvisited = 0xFFFFFFFFu;
constexpr std::uint32_t kMaxArgCount = 0xFFFFu;

/// Opcodes whose single u30 operand is an argument count; the IR keeps that
/// count in `aux` so every call-like instruction reads it from one place.
bool countLivesInAux(std::uint16_t raw) {
  switch (static_cast<Op>(raw)) {
    case Op::Call:
    case Op::Construct:
    case Op::ConstructSuper:
    case Op::NewArray:
    case Op::NewObject:
      return true;
    default:
      return false;
  }
}

class Verifier {
 public:
  Verifier(const swf::AbcFile& abc, const swf::MethodBody& body, swf::Diagnostic* diagnostic)
      : abc_(abc), body_(body), diagnostic_(diagnostic) {}

  std::optional<VerifiedMethod> run() {
    if (body_.code.empty()) {
      fail("method body has no code", 0);
      return std::nullopt;
    }
    result_.body = &body_;
    result_.local_count = body_.local_count;
    if (!decode()) {
      return std::nullopt;
    }
    if (!checkLocalIndices()) {
      return std::nullopt;
    }
    if (!resolveBranches()) {
      return std::nullopt;
    }
    if (!resolveSwitches()) {
      return std::nullopt;
    }
    if (!convertExceptions()) {
      return std::nullopt;
    }
    if (!checkStack()) {
      return std::nullopt;
    }
    return result_;
  }

 private:
  bool fail(std::string message, std::size_t offset) {
    if (diagnostic_ != nullptr) {
      diagnostic_->message = std::move(message);
      diagnostic_->offset = offset;
    }
    return false;
  }

  bool failAtInsn(std::string message, std::uint32_t insn_index) {
    const auto offset = insn_index < result_.insn_to_byte.size()
                            ? static_cast<std::size_t>(result_.insn_to_byte[insn_index])
                            : 0;
    return fail(std::move(message), offset);
  }

  bool readU30At(std::size_t& pc, std::uint32_t& value) const {
    const auto& code = body_.code;
    std::uint32_t result = 0;
    unsigned shift = 0;
    for (;;) {
      if (pc >= code.size()) {
        return false;
      }
      const std::uint8_t byte = code[pc++];
      result |= static_cast<std::uint32_t>(byte & 0x7F) << shift;
      if ((byte & 0x80) == 0) {
        break;
      }
      shift += 7;
      if (shift > 28) {
        return false;
      }
    }
    value = result;
    return true;
  }

  bool decode() {
    const auto& code = body_.code;
    result_.byte_to_insn.assign(code.size(), kInvalidInsn);

    std::size_t pc = 0;
    while (pc < code.size()) {
      const std::size_t start = pc;
      const std::uint16_t raw = code[pc];
      const auto* info = opcodeInfo(raw);
      if (info == nullptr) {
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "unknown opcode 0x%02X", raw);
        return fail(buffer, start);
      }

      Insn insn;
      insn.op = raw;
      ++pc;

      switch (info->operand) {
        case OperandKind::None:
          break;

        case OperandKind::U8: {
          if (pc + 1 > code.size()) {
            return fail(std::string{info->name} + ": truncated operand", start);
          }
          const std::uint8_t byte = code[pc++];
          if (raw == toRaw(Op::PushByte)) {
            // avmplus sign-extends pushbyte even though the overview calls the
            // operand unsigned; compilers emit negative constants this way.
            insn.op = toRaw(Op::PushImm);
            insn.aux = 0;
            insn.operand =
                static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(byte)));
          } else {
            insn.operand = byte;
          }
          break;
        }

        case OperandKind::U30: {
          std::uint32_t value = 0;
          if (!readU30At(pc, value)) {
            return fail(std::string{info->name} + ": truncated operand", start);
          }
          switch (static_cast<Op>(raw)) {
            case Op::PushShort:
              // avmplus casts the u30 to int16.
              insn.op = toRaw(Op::PushImm);
              insn.aux = 0;
              insn.operand = static_cast<std::uint32_t>(
                  static_cast<std::int32_t>(static_cast<std::int16_t>(value & 0xFFFFu)));
              break;
            case Op::PushInt:
              if (value >= abc_.integers.size()) {
                return fail("pushint index out of range", start);
              }
              insn.op = toRaw(Op::PushImm);
              insn.aux = 0;
              insn.operand = static_cast<std::uint32_t>(abc_.integers[value]);
              break;
            case Op::PushUInt:
              if (value >= abc_.uintegers.size()) {
                return fail("pushuint index out of range", start);
              }
              insn.op = toRaw(Op::PushImm);
              insn.aux = 1;
              insn.operand = abc_.uintegers[value];
              break;
            default:
              if (countLivesInAux(raw)) {
                if (value > kMaxArgCount) {
                  return fail(std::string{info->name} + ": argument count does not fit the IR", start);
                }
                insn.aux = static_cast<std::uint16_t>(value);
                insn.operand = 0;
              } else {
                insn.operand = value;
              }
              break;
          }
          break;
        }

        case OperandKind::S24: {
          if (pc + 3 > code.size()) {
            return fail(std::string{info->name} + ": truncated branch displacement", start);
          }
          const std::uint32_t bits = static_cast<std::uint32_t>(code[pc]) |
                                     (static_cast<std::uint32_t>(code[pc + 1]) << 8) |
                                     (static_cast<std::uint32_t>(code[pc + 2]) << 16);
          pc += 3;
          const auto signed_bits = (bits & 0x800000u) != 0
                                       ? static_cast<std::int32_t>(bits | 0xFF000000u)
                                       : static_cast<std::int32_t>(bits);
          insn.operand = static_cast<std::uint32_t>(signed_bits);  // raw byte delta
          break;
        }

        case OperandKind::U30x2: {
          std::uint32_t first = 0;
          std::uint32_t second = 0;
          if (!readU30At(pc, first) || !readU30At(pc, second)) {
            return fail(std::string{info->name} + ": truncated operands", start);
          }
          if (second > kMaxArgCount) {
            return fail(std::string{info->name} + ": argument count does not fit the IR", start);
          }
          insn.operand = first;
          insn.aux = static_cast<std::uint16_t>(second);
          break;
        }

        case OperandKind::LookupSwitch: {
          if (pc + 3 > code.size()) {
            return fail("lookupswitch: truncated default offset", start);
          }
          const auto readS24At = [&code](std::size_t at) {
            const std::uint32_t bits = static_cast<std::uint32_t>(code[at]) |
                                       (static_cast<std::uint32_t>(code[at + 1]) << 8) |
                                       (static_cast<std::uint32_t>(code[at + 2]) << 16);
            return (bits & 0x800000u) != 0 ? static_cast<std::int32_t>(bits | 0xFF000000u)
                                           : static_cast<std::int32_t>(bits);
          };
          PendingSwitch pending;
          pending.insn = static_cast<std::uint32_t>(result_.insns.size());
          pending.start = static_cast<std::uint32_t>(start);
          pending.deltas.push_back(readS24At(pc));
          pc += 3;
          std::uint32_t case_count = 0;
          if (!readU30At(pc, case_count)) {
            return fail("lookupswitch: truncated case count", start);
          }
          if (case_count > kMaxArgCount) {
            return fail("lookupswitch: case count does not fit the IR", start);
          }
          if (case_count > (code.size() - pc) / 3) {
            return fail("lookupswitch: case count out of range", start);
          }
          pending.deltas.reserve(case_count + 1);
          for (std::uint32_t i = 0; i < case_count; ++i) {
            pending.deltas.push_back(readS24At(pc));
            pc += 3;
          }
          insn.aux = static_cast<std::uint16_t>(case_count);
          pending_switches_.push_back(pending);
          break;
        }

        case OperandKind::U30AndU8: {
          std::uint32_t value = 0;
          if (!readU30At(pc, value) || pc + 1 > code.size()) {
            return fail(std::string{info->name} + ": truncated operands", start);
          }
          insn.operand = value;
          insn.aux = code[pc++];
          break;
        }
      }

      result_.byte_to_insn[start] = static_cast<std::uint32_t>(result_.insns.size());
      result_.insn_to_byte.push_back(static_cast<std::uint32_t>(start));
      result_.insns.push_back(insn);
      ends_.push_back(pc);
    }
    return true;
  }

  bool checkLocalIndices() {
    for (std::uint32_t i = 0; i < result_.insns.size(); ++i) {
      const auto& insn = result_.insns[i];
      const int implicit = implicitLocalIndex(insn.op);
      const auto index = implicit >= 0 ? static_cast<std::uint32_t>(implicit) : insn.operand;
      const bool names_local = implicit >= 0 || hasLocalOperand(insn.op);
      if (!names_local) {
        continue;
      }
      if (index >= body_.local_count) {
        char buffer[128];
        std::snprintf(buffer, sizeof(buffer),
                      "%s: local %u is out of range (local_count is %u)", opName(insn.op), index,
                      body_.local_count);
        return failAtInsn(buffer, i);
      }
      if (insn.op == toRaw(Op::HasNext2) && insn.aux >= body_.local_count) {
        char buffer[128];
        std::snprintf(buffer, sizeof(buffer),
                      "hasnext2: index register %u is out of range (local_count is %u)",
                      insn.aux, body_.local_count);
        return failAtInsn(buffer, i);
      }
    }
    return true;
  }

  bool resolveBranches() {
    for (std::uint32_t i = 0; i < result_.insns.size(); ++i) {
      auto& insn = result_.insns[i];
      if (!isBranch(insn.op)) {
        continue;
      }
      const auto delta = static_cast<std::int32_t>(insn.operand);
      const auto target = static_cast<std::int64_t>(ends_[i]) + static_cast<std::int64_t>(delta);
      if (target < 0 || target > static_cast<std::int64_t>(body_.code.size())) {
        char buffer[128];
        std::snprintf(buffer, sizeof(buffer), "%s: branch target %lld is outside the code",
                      opName(insn.op), static_cast<long long>(target));
        return failAtInsn(buffer, i);
      }
      const auto target_byte = static_cast<std::uint32_t>(target);
      if (target_byte >= result_.byte_to_insn.size() ||
          result_.byte_to_insn[target_byte] == kInvalidInsn) {
        char buffer[128];
        std::snprintf(buffer, sizeof(buffer), "%s: branch target %u is not an instruction boundary",
                      opName(insn.op), target_byte);
        return failAtInsn(buffer, i);
      }
      insn.operand = result_.byte_to_insn[target_byte];
    }
    return true;
  }

  bool resolveSwitches() {
    for (const auto& pending : pending_switches_) {
      const auto base = static_cast<std::uint32_t>(result_.switch_targets.size());
      for (const auto delta : pending.deltas) {
        const auto target =
            static_cast<std::int64_t>(pending.start) + static_cast<std::int64_t>(delta);
        if (target < 0 || target >= static_cast<std::int64_t>(body_.code.size()) ||
            result_.byte_to_insn[static_cast<std::size_t>(target)] == kInvalidInsn) {
          char buffer[128];
          std::snprintf(buffer, sizeof(buffer),
                        "lookupswitch: target %lld is not an instruction boundary",
                        static_cast<long long>(target));
          return failAtInsn(buffer, pending.insn);
        }
        result_.switch_targets.push_back(
            result_.byte_to_insn[static_cast<std::size_t>(target)]);
      }
      result_.insns[pending.insn].operand = base;
    }
    return true;
  }

  bool convertExceptions() {
    for (const auto& exception : body_.exceptions) {
      if (exception.from >= result_.byte_to_insn.size() ||
          result_.byte_to_insn[exception.from] == kInvalidInsn) {
        return fail("exception: 'from' is not an instruction boundary", exception.from);
      }
      std::uint32_t to_index = static_cast<std::uint32_t>(result_.insns.size());
      if (exception.to < result_.byte_to_insn.size()) {
        if (result_.byte_to_insn[exception.to] == kInvalidInsn) {
          return fail("exception: 'to' is not an instruction boundary", exception.to);
        }
        to_index = result_.byte_to_insn[exception.to];
      } else if (exception.to != result_.byte_to_insn.size()) {
        return fail("exception: 'to' is past the end of the code", exception.to);
      }
      if (exception.target >= result_.byte_to_insn.size() ||
          result_.byte_to_insn[exception.target] == kInvalidInsn) {
        return fail("exception: 'target' is not an instruction boundary", exception.target);
      }
      VerifiedException verified;
      verified.from = result_.byte_to_insn[exception.from];
      verified.to = to_index;
      verified.target = result_.byte_to_insn[exception.target];
      verified.exc_type = exception.exc_type;
      verified.var_name = exception.var_name;
      if (verified.from > verified.to) {
        return fail("exception: 'from' comes after 'to'", exception.from);
      }
      result_.exceptions.push_back(verified);
    }
    return true;
  }

  bool checkStack() {
    std::vector<std::uint32_t> depth(result_.insns.size(), kUnvisited);
    std::vector<std::uint32_t> pending;
    pending.reserve(result_.insns.size());

    depth[0] = 0;
    pending.push_back(0);
    // Exception handlers are entered with the thrown value already pushed, and
    // may also be reached by fallthrough, so a differing depth there is not an
    // error - only an unvisited target gets seeded.
    for (const auto& exception : result_.exceptions) {
      if (exception.target < depth.size() && depth[exception.target] == kUnvisited) {
        depth[exception.target] = 1;
        pending.push_back(exception.target);
      }
    }

    result_.entry_depth = depth;
    while (!pending.empty()) {
      const std::uint32_t index = pending.back();
      pending.pop_back();
      const auto& insn = result_.insns[index];
      const std::uint32_t before = depth[index];
      const auto effect = stackEffect(insn.op, insn.aux);

      if (before < effect.pops) {
        char buffer[160];
        std::snprintf(buffer, sizeof(buffer),
                      "%s: operand stack underflow (depth %u, needs %u)", opName(insn.op), before,
                      effect.pops);
        return failAtInsn(buffer, index);
      }
      const std::uint32_t after = before - effect.pops + effect.pushes;
      if (after > body_.max_stack) {
        char buffer[160];
        std::snprintf(buffer, sizeof(buffer),
                      "%s: operand stack overflow (needs %u slots, max_stack is %u)",
                      opName(insn.op), after, body_.max_stack);
        return failAtInsn(buffer, index);
      }
      result_.max_depth = std::max(result_.max_depth, std::max(before, after));
      result_.entry_depth[index] = before;

      if (isTerminal(insn.op)) {
        continue;
      }

      const auto trySeed = [&](std::uint32_t target) -> bool {
        if (depth[target] == kUnvisited) {
          depth[target] = after;
          pending.push_back(target);
          return true;
        }
        if (depth[target] != after) {
          char buffer[176];
          std::snprintf(buffer, sizeof(buffer),
                        "%s: inconsistent stack depth at instruction %u (%u and %u)", opName(insn.op),
                        target, depth[target], after);
          return failAtInsn(buffer, index);
        }
        return true;
      };

      if (insn.op == toRaw(Op::LookupSwitch)) {
        const auto base = insn.operand;
        for (std::uint32_t i = 0; i <= static_cast<std::uint32_t>(insn.aux); ++i) {
          if (base + i >= result_.switch_targets.size()) {
            return failAtInsn("lookupswitch: missing case target", index);
          }
          if (!trySeed(result_.switch_targets[base + i])) {
            return false;
          }
        }
        continue;  // a switch never falls through
      }

      if (isBranch(insn.op)) {
        if (!trySeed(insn.operand)) {
          return false;
        }
      }
      if (!isBranch(insn.op) || isConditionalBranch(insn.op)) {
        const std::uint32_t next = index + 1;
        if (next >= result_.insns.size()) {
          return failAtInsn(std::string{opName(insn.op)} + ": control flow falls off the end", index);
        }
        if (!trySeed(next)) {
          return false;
        }
      }
    }
    return true;
  }

  const swf::AbcFile& abc_;
  const swf::MethodBody& body_;
  swf::Diagnostic* diagnostic_{nullptr};
  struct PendingSwitch {
    std::uint32_t insn{0};
    std::uint32_t start{0};  // selector base is the instruction itself
    std::vector<std::int32_t> deltas;
  };

  VerifiedMethod result_{};
  std::vector<std::size_t> ends_;
  std::vector<PendingSwitch> pending_switches_;
};

}  // namespace

std::optional<VerifiedMethod> verifyAndDecode(const swf::AbcFile& abc, const swf::MethodBody& body,
                                             swf::Diagnostic* diagnostic) {
  Verifier verifier{abc, body, diagnostic};
  return verifier.run();
}

}  // namespace reflash::avm2
