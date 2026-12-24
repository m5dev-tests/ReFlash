#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/atom.h"
#include "core/name.h"
#include "core/scriptobject.h"
#include "swf/action_types.h"

namespace reflash {

class DisplayObject;

namespace avm1 {

class Runtime;

/// A callable ActionScript 1/2 value: either a native method the runtime
/// provides (`play`, `gotoAndStop`, ...) or a block of AVM1 bytecode captured by
/// DefineFunction/DefineFunction2 together with the scope it closes over.
///
/// Both cases are ScriptObjects, so functions can carry properties and travel
/// through the ordinary property table like any other value.
class FunctionObject final : public avm2::ScriptObject {
 public:
  using Native = std::function<Atom(Runtime&, Atom this_value, std::span<const Atom> args)>;

  /// Everything DefineFunction/DefineFunction2 carries besides the scope.
  struct Spec {
    std::string name;
    swf::ActionCode code;
    std::vector<std::string> parameters;
    /// Register per parameter; 0 means "bind as a named local" (DefineFunction).
    std::vector<std::uint8_t> parameter_registers;
    /// DefineFunction2 flag word (preload/suppress this, arguments, super, ...).
    std::uint16_t flags{0};
    std::uint8_t register_count{0};
    /// Constant pool in scope where the function was defined; pooled string
    /// pushes inside the body resolve against it.
    std::vector<Atom> constant_pool;
  };

  FunctionObject(std::string name, Native native, Spec spec, std::vector<Atom> scope,
                 Atom bound_this);

  /// Wraps a C++ lambda as an AVM1 function value.
  static Atom makeNative(std::string name, Native body);

  /// Captures a bytecode block plus the scope chain it was defined in.
  static Atom makeBytecode(Spec spec, std::vector<Atom> scope, Atom bound_this);

  const Spec& spec() const noexcept { return spec_; }

  const std::string& name() const noexcept { return name_; }
  bool isNative() const noexcept { return static_cast<bool>(native_); }
  const swf::ActionCode& code() const noexcept { return spec_.code; }
  const std::vector<Atom>& scope() const noexcept { return scope_; }
  std::uint8_t registerCount() const noexcept { return spec_.register_count; }
  /// `this` captured at definition time (Flash binds it then, not at call time).
  Atom boundThis() const noexcept { return bound_this_; }

  /// Calls the function. `this_value` is ignored by bytecode functions, which
  /// capture their own `this` at definition time.
  Atom invoke(Runtime& runtime, Atom this_value, std::span<const Atom> args);

  void traceChildren(std::vector<GCObject*>& out) const override;

 private:
  std::string name_;
  Native native_;
  Spec spec_;
  std::vector<Atom> scope_;
  Atom bound_this_;
};

/// True when `value` is a callable AVM1 function.
bool isFunction(Atom value);

/// Extracts the function from `value`, or nullptr.
FunctionObject* asFunction(Atom value);

/// Creates a plain dynamic object (traits-less ScriptObject).
Atom makeObject();

/// Creates an array holding `elements`.
Atom makeArray(std::vector<Atom> elements);

/// Interning helper for property names.
StringId internName(std::string_view name);

/// ActionScript string value for `text`.
Atom makeString(std::string_view text);

/// Text for `value` following ECMA-262 ToString, as AVM1 does.
std::string toString(Atom value);

/// Numeric value following ECMA-262 ToNumber (strings parse, null is 0).
double toNumber(Atom value);

/// ECMA-262 ToBoolean.
bool toBoolean(Atom value);

/// Outcome of running an action block.
enum class Status {
  Ok,        ///< ran to the end (or hit ActionEnd)
  Returned,  ///< hit ActionReturn; `value` holds the result
  Failed,    ///< malformed bytecode or an unsupported construct
};

struct Result {
  Status status{Status::Ok};
  Atom value{Atom::undefined()};
  std::string message;

  bool ok() const noexcept { return status != Status::Failed; }
};

/// Runs an AVM1 action block. `target` is the clip whose timeline (or button)
/// owns the code: `this` starts out as that clip and unqualified variable
/// lookups start from it.
Result run(Runtime& runtime, std::span<const std::uint8_t> code, DisplayObject* target);

/// Runs an action block with an explicit `this` value (used for functions and
/// clip event handlers).
Result runWithThis(Runtime& runtime, std::span<const std::uint8_t> code, DisplayObject* target,
                   Atom this_value, std::vector<Atom> scope, std::uint8_t register_count = 0,
                   std::span<const Atom> args = {}, const FunctionObject::Spec* spec = nullptr);

}  // namespace avm1
}  // namespace reflash
