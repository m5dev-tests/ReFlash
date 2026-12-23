#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "avm/avm2/verify.h"
#include "core/atom.h"
#include "core/name.h"
#include "swf/abc.h"

namespace reflash::avm2 {

class Vm;

/// Native function callable from ActionScript. `args` excludes the receiver.
using NativeFunction =
    std::function<Atom(std::span<const Atom> args, Atom this_value, Vm& vm)>;

enum class RunStatus {
  Void,       ///< returned without a value
  Returned,   ///< returned a value
  Threw,      ///< uncaught ActionScript exception
  Failed,     ///< verifier or VM level error; `message` says why
};

struct RunResult {
  RunStatus status{RunStatus::Void};
  Atom value{Atom::undefined()};
  std::string message;

  bool ok() const { return status == RunStatus::Void || status == RunStatus::Returned; }
};

/// Global binding produced by findpropstrict; resolved to a native on call.
struct Binding final : GCObject {
  explicit Binding(StringId name) : GCObject(GcKind::Binding), name(name) {}
  StringId name;
};

/// Renders an atom the way ActionScript's String() would, for trace output.
std::string atomToString(Atom value);

/// AVM2 interpreter over pre-decoded IR.
///
/// Scope: values, locals, arithmetic/logic, branches, exceptions and a minimal
/// global hook (`findpropstrict` + `callprop*`) that resolves to registered
/// natives. Property access on real objects, classes and ABC-defined functions
/// arrive in later milestones; unknown globals raise a catchable error.
class Vm {
 public:
  explicit Vm(const swf::AbcFile& abc);

  const swf::AbcFile& abc() const noexcept { return abc_; }

  /// Receives each line written by the built-in `trace` native.
  void setTraceSink(std::function<void(std::string_view)> sink);

  /// Registers a global function; later registrations win.
  void defineNative(std::string_view name, NativeFunction function);

  /// Runs script_info[index]'s init method.
  RunResult runScript(std::size_t script_index);

  /// Runs the body attached to method index `method_index`.
  RunResult runMethod(std::uint32_t method_index);

  /// Verifies, then runs, an arbitrary method body.
  RunResult runBody(const swf::MethodBody& body);

  /// Runs an already verified method.
  RunResult runVerified(const VerifiedMethod& method);

  /// Collects the heap using the live frame registers as roots.
  std::size_t collectGarbage();

  const std::vector<std::string>& traceLines() const noexcept { return trace_lines_; }

 private:
  struct Frame {
    std::vector<Atom> stack;
    std::vector<Atom> locals;
    std::vector<Atom> scopes;
  };

  void emitTrace(std::string_view line);
  Atom internedString(StringId id);
  Atom resolveGlobal(StringId name);
  RunResult execute(const VerifiedMethod& method);
  RunResult fail(std::string message);

  const swf::AbcFile& abc_;
  std::unordered_map<StringId, NativeFunction> natives_;
  std::function<void(std::string_view)> trace_sink_;
  std::vector<std::string> trace_lines_;
  Frame* frame_{nullptr};
};

}  // namespace reflash::avm2
