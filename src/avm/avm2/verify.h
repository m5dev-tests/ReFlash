#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "avm/avm2/opcodes.h"
#include "swf/abc.h"
#include "swf/types.h"

namespace reflash::avm2 {

inline constexpr std::uint32_t kInvalidInsn = 0xFFFFFFFFu;

/// Exception handler with its byte offsets translated to instruction indices.
struct VerifiedException {
  std::uint32_t from{0};      // first protected instruction (inclusive)
  std::uint32_t to{0};        // one past the last protected instruction
  std::uint32_t target{0};    // handler entry instruction
  std::uint32_t exc_type{0};  // multiname index, 0 = catch-all
  std::uint32_t var_name{0};
};

/// A method body that passed verification, with its pre-decoded instruction
/// stream. Branches hold absolute instruction indices, so the interpreter never
/// walks variable-length bytecode.
struct VerifiedMethod {
  const swf::MethodBody* body{nullptr};
  std::vector<Insn> insns;
  /// Byte offset -> instruction index; kInvalidInsn mid-instruction.
  std::vector<std::uint32_t> byte_to_insn;
  /// Instruction index -> byte offset (for diagnostics).
  std::vector<std::uint32_t> insn_to_byte;
  std::vector<VerifiedException> exceptions;
  /// Flat table behind lookupswitch: [default, case0..caseN-1] per switch.
  std::vector<std::uint32_t> switch_targets;
  /// Operand stack depth on entry to each instruction (kInvalidInsn if unreachable).
  std::vector<std::uint32_t> entry_depth;
  std::uint32_t max_depth{0};
  std::uint32_t local_count{0};
};

/// Decodes and verifies one method body.
///
/// Rejects (with a Diagnostic naming the offending instruction):
///   * opcodes this build cannot decode, and truncated operands;
///   * local register references >= local_count;
///   * branch targets that are outside the code or land mid-instruction;
///   * operand stack underflow, and any path that needs more than max_stack;
///   * inconsistent stack depths at a join point, and fallthrough past the end;
///   * exception ranges whose endpoints are not instruction boundaries.
std::optional<VerifiedMethod> verifyAndDecode(const swf::AbcFile& abc, const swf::MethodBody& body,
                                             swf::Diagnostic* diagnostic = nullptr);

}  // namespace reflash::avm2
