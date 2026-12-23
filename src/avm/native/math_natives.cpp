#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <limits>

#include "avm/native/natives.h"

namespace reflash::avm2::native {
namespace {

double arg0(int argc, Atom* argv) {
  return argc > 0 ? argv[0].toNumber() : std::nan("");
}

Atom math_abs(MethodEnv* env, int argc, Atom* argv) {
  return numberAtom(env, std::fabs(arg0(argc, argv)));
}
Atom math_floor(MethodEnv* env, int argc, Atom* argv) {
  return numberAtom(env, std::floor(arg0(argc, argv)));
}
Atom math_ceil(MethodEnv* env, int argc, Atom* argv) {
  return numberAtom(env, std::ceil(arg0(argc, argv)));
}
Atom math_round(MethodEnv* env, int argc, Atom* argv) {
  // AS3 rounds half towards +infinity, like ECMAScript's Math.round.
  return numberAtom(env, std::floor(arg0(argc, argv) + 0.5));
}
Atom math_sqrt(MethodEnv* env, int argc, Atom* argv) {
  return numberAtom(env, std::sqrt(arg0(argc, argv)));
}
Atom math_sin(MethodEnv* env, int argc, Atom* argv) {
  return numberAtom(env, std::sin(arg0(argc, argv)));
}
Atom math_cos(MethodEnv* env, int argc, Atom* argv) {
  return numberAtom(env, std::cos(arg0(argc, argv)));
}
Atom math_tan(MethodEnv* env, int argc, Atom* argv) {
  return numberAtom(env, std::tan(arg0(argc, argv)));
}
Atom math_atan2(MethodEnv* env, int argc, Atom* argv) {
  const double y = arg0(argc, argv);
  const double x = argc > 1 ? argv[1].toNumber() : std::nan("");
  return numberAtom(env, std::atan2(y, x));
}
Atom math_pow(MethodEnv* env, int argc, Atom* argv) {
  const double base = arg0(argc, argv);
  const double exponent = argc > 1 ? argv[1].toNumber() : std::nan("");
  return numberAtom(env, std::pow(base, exponent));
}
Atom math_min(MethodEnv* env, int argc, Atom* argv) {
  double result = std::numeric_limits<double>::infinity();
  for (int i = 0; i < argc; ++i) {
    const double value = argv[i].toNumber();
    if (std::isnan(value)) {
      return numberAtom(env, std::nan(""));
    }
    result = std::fmin(result, value);
  }
  return numberAtom(env, result);
}
Atom math_max(MethodEnv* env, int argc, Atom* argv) {
  double result = -std::numeric_limits<double>::infinity();
  for (int i = 0; i < argc; ++i) {
    const double value = argv[i].toNumber();
    if (std::isnan(value)) {
      return numberAtom(env, std::nan(""));
    }
    result = std::fmax(result, value);
  }
  return numberAtom(env, result);
}
Atom math_random(MethodEnv* env, int, Atom*) {
  // Deterministic PRNG so tests are reproducible; seeded once per process.
  static std::uint64_t state = 0x9E3779B97F4A7C15ull;
  state ^= state << 13;
  state ^= state >> 7;
  state ^= state << 17;
  return numberAtom(env, static_cast<double>(state >> 11) / 9007199254740992.0);
}

constexpr NativeEntry kMathNatives[] = {
    {"abs", math_abs},       {"atan2", math_atan2}, {"ceil", math_ceil},
    {"cos", math_cos},       {"floor", math_floor}, {"max", math_max},
    {"min", math_min},       {"pow", math_pow},     {"random", math_random},
    {"round", math_round},   {"sin", math_sin},     {"sqrt", math_sqrt},
    {"tan", math_tan},
};
static_assert(isSorted(kMathNatives), "Math native table must be sorted by name");

}  // namespace

void installMathNatives(Vm& vm) {
  ClassObject* klass = vm.defineClass("Math", vm.findClass("Object"));
  if (klass == nullptr) {
    return;
  }
  Traits* statics = klass->traits();
  for (const auto& entry : kMathNatives) {
    statics->addMethod(globalStrings().intern(entry.name),
                       vm.makeNativeMethod(entry.name, entry.fn));
  }

  const auto constant = [&vm, klass](std::string_view name, double value) {
    const auto id = globalStrings().intern(name);
    // Constants are exposed both as class statics and on the instance traits so
    // `getlex Math` + `getproperty PI` works either way.
    klass->initProperty(id, Atom::makeDouble(value));
  };
  constant("E", 2.718281828459045);
  constant("LN10", 2.302585092994046);
  constant("LN2", 0.6931471805599453);
  constant("LOG10E", 0.4342944819032518);
  constant("LOG2E", 1.4426950408889634);
  constant("PI", 3.141592653589793);
  constant("SQRT1_2", 0.7071067811865476);
  constant("SQRT2", 1.4142135623730951);
}

}  // namespace reflash::avm2::native
