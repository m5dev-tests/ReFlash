#include "avm/native/natives.h"

namespace reflash::avm2::native {

std::string utf8FromCodeUnit(std::uint32_t code) {
  std::string out;
  if (code < 0x80) {
    out.push_back(static_cast<char>(code));
  } else if (code < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (code >> 6)));
    out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xE0 | (code >> 12)));
    out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
  }
  return out;
}

}  // namespace reflash::avm2::native

namespace reflash::avm2 {

void installCoreNatives(Vm& vm) {
  native::installObjectNatives(vm);
  native::installArrayNatives(vm);
  native::installStringNatives(vm);
  native::installMathNatives(vm);
  native::installDateNatives(vm);
}

}  // namespace reflash::avm2
