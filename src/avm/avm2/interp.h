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
#include "core/scriptobject.h"
#include "core/traits.h"
#include "swf/abc.h"

namespace reflash::avm2 {

class Vm;

enum class RunStatus {
  Void,      ///< returned without a value
  Returned,  ///< returned a value
  Threw,     ///< uncaught ActionScript exception
  Failed,    ///< verifier or VM level error; `message` says why
};

struct RunResult {
  RunStatus status{RunStatus::Void};
  Atom value{Atom::undefined()};
  std::string message;

  bool ok() const { return status == RunStatus::Void || status == RunStatus::Returned; }
};

/// Carries an ActionScript exception through C++ frames to the nearest script
/// handler. Using C++ unwinding keeps nested calls (accessors, natives calling
/// back into abc code) correct without threading error returns everywhere.
struct ThrownValue {
  Atom value{Atom::undefined()};
};

/// A VM-level failure: verifier rejection, unsupported opcode, bad operand.
struct VmError {
  std::string message;
};

/// Renders an atom the way ActionScript's String() would.
std::string atomToString(Atom value);
/// ActionScript strict equality (===).
bool atomStrictEquals(Atom a, Atom b);

/// Core runtime: owns the traits/method arenas, the global object, the class
/// registry and the interpreter.
class Vm {
 public:
  explicit Vm(const swf::AbcFile& abc);

  const swf::AbcFile& abc() const noexcept { return abc_; }

  void setTraceSink(std::function<void(std::string_view)> sink);
  const std::vector<std::string>& traceLines() const noexcept { return trace_lines_; }

  // --- globals, classes, natives ---------------------------------------
  void defineNative(std::string_view name, NativeFn fn);
  void defineGlobal(std::string_view name, Atom value);
  void defineGlobal(StringId name, Atom value);
  ScriptObject* globalObject() const noexcept { return global_; }
  /// Records which core class plays a built-in role (Array, String, Number...).
  void setCoreClass(StringId name, ClassObject* klass);
  ClassObject* findClass(StringId name) const;
  ClassObject* findClass(std::string_view name) const;
  /// Creates a class (instance traits + prototype) and publishes it globally.
  ClassObject* defineClass(std::string_view name, ClassObject* base = nullptr);
  Method* addNativeMethod(Traits* traits, std::string_view name, NativeFn fn,
                          std::uint32_t param_count = 0);
  /// Adds a getter/setter pair to `traits` under one name.
  void addNativeAccessor(Traits* traits, std::string_view name, NativeFn getter, NativeFn setter);
  Method* makeNativeMethod(std::string_view name, NativeFn fn, std::uint32_t param_count = 0);

  // --- allocation -------------------------------------------------------
  Atom makeString(std::string_view text);
  Atom makeStringId(StringId id);
  Atom makeNumber(double value);
  ScriptObject* allocateObject(ClassObject* klass);
  ArrayObject* allocateArray(std::size_t reserve = 0);
  MethodClosure* makeClosure(Method* method, Atom bound_this, const std::vector<Atom>& scope);
  /// MethodEnv a native can pass back into object-model helpers.
  MethodEnv makeEnv(Atom this_value) const;

  // --- property access (receiver may be a primitive) --------------------
  bool tryGetProperty(Atom receiver, StringId name, Atom& out);
  Atom getProperty(Atom receiver, StringId name);
  bool setProperty(Atom receiver, StringId name, Atom value);
  bool deleteProperty(Atom receiver, StringId name);
  bool hasProperty(Atom receiver, StringId name);
  /// Class that owns `name` for a primitive receiver (String/Number/int/uint).
  ClassObject* primitiveClass(Atom value) const;

  // --- calls ------------------------------------------------------------
  Atom callMethod(Method* method, Atom this_value, int argc, Atom* argv);
  Atom callValue(Atom callee, Atom this_value, int argc, Atom* argv);
  Atom callProperty(Atom receiver, StringId name, std::span<const Atom> args);
  Atom constructValue(Atom callee, int argc, Atom* argv);

  // --- execution --------------------------------------------------------
  RunResult runScript(std::size_t script_index);
  RunResult runMethod(std::uint32_t method_index);
  RunResult runBody(const swf::MethodBody& body);
  RunResult runVerified(const VerifiedMethod& method);

  std::size_t collectGarbage();

  /// Registers a callback that appends extra GC roots. Hosts use it to keep
  /// objects alive that live outside the interpreter (e.g. display wrappers).
  void addRootProvider(std::function<void(std::vector<std::uintptr_t>&)> provider);

  // --- introspection (tests/diagnostics) --------------------------------
  const Traits* objectTraits() const noexcept { return object_traits_; }
  const std::vector<ClassObject*>& abcClasses() const noexcept { return abc_classes_; }
  Traits* traitsOf(Atom value) const;

 private:
  struct Frame {
    const VerifiedMethod* method{nullptr};
    std::vector<Atom> stack;
    std::vector<Atom> locals;
    std::vector<Atom> scopes;
  };

  struct FrameResult {
    bool returned{false};
    Atom value{Atom::undefined()};
  };

  void installGlobals();
  void buildAbcClasses();
  void buildClassMembers(std::size_t class_index);
  const VerifiedMethod* verifiedFor(const swf::MethodBody& body);
  FrameResult executeFrame(const VerifiedMethod& method, Atom this_value, int argc, Atom* argv,
                           const std::vector<Atom>& scope);
  void runClassInitializer(ClassObject* klass);
  void emitTrace(std::string_view line);
  StringId nameOfMultiname(std::uint32_t multiname_index) const;
  Atom findPropertyObject(StringId name, bool strict);
  bool isInstanceOf(Atom value, ClassObject* klass) const;
  Atom findMethodForReceiver(Atom receiver, std::uint32_t disp_id);
  Method* abcMethod(std::uint32_t method_index, std::uint32_t param_count = 0,
                    std::uint32_t disp_id = 0);
  Atom defaultSlotValue(const swf::TraitInfo& trait);

  const swf::AbcFile& abc_;
  TraitsArena traits_;
  MethodArena methods_;

  Traits* object_traits_{nullptr};
  Traits* function_traits_{nullptr};
  ScriptObject* global_{nullptr};
  ScriptObject* object_prototype_{nullptr};

  ClassObject* object_class_{nullptr};
  ClassObject* function_class_{nullptr};
  ClassObject* array_class_{nullptr};
  ClassObject* string_class_{nullptr};
  ClassObject* number_class_{nullptr};
  ClassObject* int_class_{nullptr};
  ClassObject* uint_class_{nullptr};
  ClassObject* math_class_{nullptr};
  ClassObject* date_class_{nullptr};
  ClassObject* boolean_class_{nullptr};

  std::unordered_map<std::uint32_t, Method*> abc_methods_;
  std::unordered_map<const Traits*, ClassObject*> class_by_traits_;
  std::vector<ClassObject*> abc_classes_;
  std::unordered_map<StringId, ClassObject*> classes_;
  std::unordered_map<const swf::MethodBody*, std::unique_ptr<VerifiedMethod>> verified_cache_;

  std::vector<std::function<void(std::vector<std::uintptr_t>&)>> root_providers_;
  std::function<void(std::string_view)> trace_sink_;
  std::vector<std::string> trace_lines_;
  Frame* frame_{nullptr};
};

/// Registers the AS3 core classes (Object, Array, String, Math, Date, ...).
void installCoreNatives(Vm& vm);

}  // namespace reflash::avm2
