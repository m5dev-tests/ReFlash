#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <string>
#include <vector>

#include "avm/native/natives.h"

namespace reflash::avm2::native {
namespace {

std::int64_t clampIndex(double raw, std::int64_t length) {
  const auto value = static_cast<std::int64_t>(raw);
  if (value < 0) {
    return std::max<std::int64_t>(0, length + value);
  }
  return std::min(value, length);
}

Atom string_length_getter(MethodEnv* env, int, Atom*) {
  return Atom::makeInt(static_cast<std::int32_t>(thisString(env).size()));
}

Atom string_charAt(MethodEnv* env, int argc, Atom* argv) {
  const auto text = thisString(env);
  const auto index = argInt(argc, argv, 0, 0);
  if (index < 0 || static_cast<std::size_t>(index) >= text.size()) {
    return stringAtom(env, "");
  }
  return stringAtom(env, text.substr(static_cast<std::size_t>(index), 1));
}

Atom string_charCodeAt(MethodEnv* env, int argc, Atom* argv) {
  const auto text = thisString(env);
  const auto index = argInt(argc, argv, 0, 0);
  if (index < 0 || static_cast<std::size_t>(index) >= text.size()) {
    return Atom::makeDouble(std::nan(""));
  }
  return Atom::makeInt(static_cast<std::uint8_t>(text[static_cast<std::size_t>(index)]));
}

Atom string_indexOf(MethodEnv* env, int argc, Atom* argv) {
  const auto text = thisString(env);
  const auto needle = argString(argc, argv, 0);
  const auto from = clampIndex(argNumber(argc, argv, 1, 0.0),
                               static_cast<std::int64_t>(text.size()));
  const auto position = text.find(needle, static_cast<std::size_t>(from));
  return Atom::makeInt(position == std::string_view::npos ? -1
                                                          : static_cast<std::int32_t>(position));
}

Atom string_lastIndexOf(MethodEnv* env, int argc, Atom* argv) {
  const auto text = thisString(env);
  const auto needle = argString(argc, argv, 0);
  const auto position = text.rfind(needle);
  return Atom::makeInt(position == std::string_view::npos ? -1
                                                          : static_cast<std::int32_t>(position));
}

Atom string_substring(MethodEnv* env, int argc, Atom* argv) {
  const auto text = thisString(env);
  const auto length = static_cast<std::int64_t>(text.size());
  auto start = argNumber(argc, argv, 0, 0.0);
  auto end = argNumber(argc, argv, 1, static_cast<double>(length));
  const auto first = std::clamp<std::int64_t>(static_cast<std::int64_t>(start), 0, length);
  const auto last = std::clamp<std::int64_t>(static_cast<std::int64_t>(end), 0, length);
  if (first > last) {
    return stringAtom(env, text.substr(static_cast<std::size_t>(last),
                                       static_cast<std::size_t>(first - last)));
  }
  return stringAtom(env, text.substr(static_cast<std::size_t>(first),
                                     static_cast<std::size_t>(last - first)));
}

Atom string_substr(MethodEnv* env, int argc, Atom* argv) {
  const auto text = thisString(env);
  const auto length = static_cast<std::int64_t>(text.size());
  const auto start = clampIndex(argNumber(argc, argv, 0, 0.0), length);
  const auto count = argc > 1 && !argv[1].isUndefined()
                         ? std::max<std::int64_t>(0, argv[1].toInt32())
                         : length - start;
  return stringAtom(env,
                    text.substr(static_cast<std::size_t>(start),
                                static_cast<std::size_t>(
                                    std::min(count, length - start))));
}

Atom string_slice(MethodEnv* env, int argc, Atom* argv) {
  const auto text = thisString(env);
  const auto length = static_cast<std::int64_t>(text.size());
  const auto start = clampIndex(argNumber(argc, argv, 0, 0.0), length);
  const auto end = argc > 1 && !argv[1].isUndefined() ? clampIndex(argv[1].toNumber(), length)
                                                      : length;
  if (end <= start) {
    return stringAtom(env, "");
  }
  return stringAtom(env, text.substr(static_cast<std::size_t>(start),
                                     static_cast<std::size_t>(end - start)));
}

Atom string_split(MethodEnv* env, int argc, Atom* argv) {
  const auto text = thisString(env);
  auto* result = env->vm->allocateArray();
  if (argc == 0 || argv[0].isUndefined()) {
    result->elements().push_back(stringAtom(env, text));
    return Atom::makeObject(result);
  }
  const std::string separator = atomToString(argv[0]);
  if (separator.empty()) {
    for (const char c : text) {
      result->elements().push_back(stringAtom(env, std::string(1, c)));
    }
    return Atom::makeObject(result);
  }
  std::size_t position = 0;
  while (true) {
    const auto found = text.find(separator, position);
    if (found == std::string_view::npos) {
      result->elements().push_back(stringAtom(env, text.substr(position)));
      break;
    }
    result->elements().push_back(stringAtom(env, text.substr(position, found - position)));
    position = found + separator.size();
  }
  return Atom::makeObject(result);
}

Atom string_toLowerCase(MethodEnv* env, int, Atom*) {
  std::string text{thisString(env)};
  for (auto& c : text) {
    if (c >= 'A' && c <= 'Z') {
      c = static_cast<char>(c - 'A' + 'a');
    }
  }
  return stringAtom(env, text);
}

Atom string_toUpperCase(MethodEnv* env, int, Atom*) {
  std::string text{thisString(env)};
  for (auto& c : text) {
    if (c >= 'a' && c <= 'z') {
      c = static_cast<char>(c - 'a' + 'A');
    }
  }
  return stringAtom(env, text);
}

Atom string_trim(MethodEnv* env, int, Atom*) {
  const auto text = thisString(env);
  std::size_t begin = 0;
  std::size_t end = text.size();
  while (begin < end && (text[begin] == ' ' || text[begin] == '\t' || text[begin] == '\n' ||
                         text[begin] == '\r')) {
    ++begin;
  }
  while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\n' ||
                         text[end - 1] == '\r')) {
    --end;
  }
  return stringAtom(env, text.substr(begin, end - begin));
}

Atom string_toString(MethodEnv* env, int, Atom*) {
  return stringAtom(env, thisString(env));
}

Atom string_fromCharCode(MethodEnv* env, int argc, Atom* argv) {
  std::string text;
  for (int i = 0; i < argc; ++i) {
    text += utf8FromCodeUnit(static_cast<std::uint32_t>(argv[i].toInt32()) & 0xFFFFu);
  }
  return stringAtom(env, text);
}

Atom string_constructor(MethodEnv* env, int argc, Atom* argv) {
  return stringAtom(env, argc > 0 ? atomToString(argv[0]) : std::string{});
}

constexpr NativeEntry kStringNatives[] = {
    {"charAt", string_charAt},
    {"charCodeAt", string_charCodeAt},
    {"indexOf", string_indexOf},
    {"lastIndexOf", string_lastIndexOf},
    {"slice", string_slice},
    {"split", string_split},
    {"substr", string_substr},
    {"substring", string_substring},
    {"toLowerCase", string_toLowerCase},
    {"toString", string_toString},
    {"toUpperCase", string_toUpperCase},
    {"trim", string_trim},
};
static_assert(isSorted(kStringNatives), "String native table must be sorted by name");

}  // namespace

void installStringNatives(Vm& vm) {
  ClassObject* klass = vm.defineClass("String", vm.findClass("Object"));
  if (klass == nullptr) {
    return;
  }
  Traits* traits = klass->instanceTraits();
  for (const auto& entry : kStringNatives) {
    vm.addNativeMethod(traits, entry.name, entry.fn);
  }
  vm.addNativeAccessor(traits, "length", string_length_getter, nullptr);
  vm.addNativeMethod(klass->traits(), "fromCharCode", string_fromCharCode);
  klass->setConstructor(vm.makeNativeMethod("String", string_constructor));
}

}  // namespace reflash::avm2::native
