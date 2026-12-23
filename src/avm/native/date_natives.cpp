#include <chrono>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <string>

#include "avm/native/natives.h"

namespace reflash::avm2::native {
namespace {

/// Calendar fields in UTC; local time zones arrive with the host milestone.
struct Civil {
  std::int64_t year{1970};
  int month{0};  // 0-based, like AS3 getMonth()
  int day{1};
  int hour{0};
  int minute{0};
  int second{0};
  int millisecond{0};
};

constexpr double kMsPerDay = 86400000.0;

Civil civilFromMilliseconds(double ms) {
  std::int64_t total = static_cast<std::int64_t>(std::floor(ms));
  std::int64_t days = total / 86400000;
  if (total % 86400000 < 0) {
    --days;
  }
  const auto day_ms = total - days * 86400000;

  // Howard Hinnant's civil_from_days, with the epoch shifted to 0000-03-01.
  const std::int64_t z = days + 719468;
  const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const auto doe = static_cast<std::uint64_t>(z - era * 146097);
  const auto yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const std::int64_t y = static_cast<std::int64_t>(yoe) + era * 400;
  const auto doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const auto mp = (5 * doy + 2) / 153;
  const auto d = doy - (153 * mp + 2) / 5 + 1;
  const auto m = mp < 10 ? mp + 3 : mp - 9;

  Civil civil;
  civil.year = y + (m <= 2 ? 1 : 0);
  civil.month = static_cast<int>(m) - 1;
  civil.day = static_cast<int>(d);
  civil.hour = static_cast<int>(day_ms / 3600000);
  civil.minute = static_cast<int>((day_ms / 60000) % 60);
  civil.second = static_cast<int>((day_ms / 1000) % 60);
  civil.millisecond = static_cast<int>(day_ms % 1000);
  return civil;
}

double timeOf(MethodEnv* env) {
  auto* object = thisScriptObject(env);
  const Atom value = object->slotValue(0);
  return value.isUndefined() ? std::nan("") : value.toNumber();
}

std::int64_t nowMilliseconds() {
  const auto now = std::chrono::system_clock::now().time_since_epoch();
  return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

Atom date_constructor(MethodEnv* env, int argc, Atom* argv) {
  const double ms = argc > 0 ? argv[0].toNumber() : static_cast<double>(nowMilliseconds());
  if (env->this_value.isObject() && isScriptObjectKind(env->this_value.asObject()->kind)) {
    static_cast<ScriptObject*>(env->this_value.asObject())->setSlotValue(0, env->vm->makeNumber(ms));
    return env->this_value;
  }
  return numberAtom(env, ms);
}

Atom date_getTime(MethodEnv* env, int, Atom*) {
  return numberAtom(env, timeOf(env));
}
Atom date_getFullYear(MethodEnv* env, int, Atom*) {
  return Atom::makeInt(static_cast<std::int32_t>(civilFromMilliseconds(timeOf(env)).year));
}
Atom date_getMonth(MethodEnv* env, int, Atom*) {
  return Atom::makeInt(civilFromMilliseconds(timeOf(env)).month);
}
Atom date_getDate(MethodEnv* env, int, Atom*) {
  return Atom::makeInt(civilFromMilliseconds(timeOf(env)).day);
}
Atom date_getHours(MethodEnv* env, int, Atom*) {
  return Atom::makeInt(civilFromMilliseconds(timeOf(env)).hour);
}
Atom date_getMinutes(MethodEnv* env, int, Atom*) {
  return Atom::makeInt(civilFromMilliseconds(timeOf(env)).minute);
}
Atom date_getSeconds(MethodEnv* env, int, Atom*) {
  return Atom::makeInt(civilFromMilliseconds(timeOf(env)).second);
}
Atom date_getMilliseconds(MethodEnv* env, int, Atom*) {
  return Atom::makeInt(civilFromMilliseconds(timeOf(env)).millisecond);
}
Atom date_getUTCFullYear(MethodEnv* env, int argc, Atom* argv) {
  return date_getFullYear(env, argc, argv);
}
Atom date_toString(MethodEnv* env, int, Atom*) {
  const auto civil = civilFromMilliseconds(timeOf(env));
  char buffer[64];
  std::snprintf(buffer, sizeof(buffer), "%04lld-%02d-%02d %02d:%02d:%02d UTC",
                static_cast<long long>(civil.year), civil.month + 1, civil.day, civil.hour,
                civil.minute, civil.second);
  return stringAtom(env, buffer);
}

constexpr NativeEntry kDateNatives[] = {
    {"getDate", date_getDate},
    {"getFullYear", date_getFullYear},
    {"getHours", date_getHours},
    {"getMilliseconds", date_getMilliseconds},
    {"getMinutes", date_getMinutes},
    {"getMonth", date_getMonth},
    {"getSeconds", date_getSeconds},
    {"getTime", date_getTime},
    {"getUTCFullYear", date_getUTCFullYear},
    {"toString", date_toString},
};
static_assert(isSorted(kDateNatives), "Date native table must be sorted by name");

}  // namespace

void installDateNatives(Vm& vm) {
  ClassObject* klass = vm.defineClass("Date", vm.findClass("Object"));
  if (klass == nullptr) {
    return;
  }
  Traits* traits = klass->instanceTraits();
  // Slot 0 holds the epoch milliseconds for every Date instance.
  traits->addSlot(globalStrings().intern("[[time]]"), Atom::makeInt(0));
  for (const auto& entry : kDateNatives) {
    vm.addNativeMethod(traits, entry.name, entry.fn);
  }
  klass->setConstructor(vm.makeNativeMethod("Date", date_constructor));

  // Date.now() as a class static.
  klass->traits()->addMethod(globalStrings().intern("now"),
                             vm.makeNativeMethod("now", [](MethodEnv* env, int, Atom*) {
                               return numberAtom(env, static_cast<double>(nowMilliseconds()));
                             }));
}

}  // namespace reflash::avm2::native
