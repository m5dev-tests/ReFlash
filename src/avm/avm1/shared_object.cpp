#include "avm/avm1/shared_object.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include "avm/avm1/action.h"
#include "core/gc.h"
#include "core/name.h"
#include "core/scriptobject.h"

namespace reflash::avm1 {
namespace {

std::optional<std::filesystem::path>& rootOverride() {
  static std::optional<std::filesystem::path> root;
  return root;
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

// --- JSON writing ----------------------------------------------------------

void appendEscaped(std::string& out, std::string_view text) {
  out.push_back('"');
  for (const char raw : text) {
    const auto byte = static_cast<unsigned char>(raw);
    switch (raw) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      default:
        if (byte < 0x20) {
          static constexpr char kHex[] = "0123456789abcdef";
          out += "\\u00";
          out.push_back(kHex[(byte >> 4) & 0x0F]);
          out.push_back(kHex[byte & 0x0F]);
        } else {
          out.push_back(raw);
        }
        break;
    }
  }
  out.push_back('"');
}

void appendNumber(std::string& out, double value) {
  if (!std::isfinite(value)) {
    // JSON has no NaN/Infinity; Flash writes them as 0 through JSON.stringify.
    out += "0";
    return;
  }
  if (value == std::trunc(value) && std::abs(value) < 1e15) {
    std::array<char, 32> buffer{};
    const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(),
                                      static_cast<long long>(value));
    out.append(buffer.data(), result.ptr);
    return;
  }
  std::array<char, 40> buffer{};
  const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value,
                                    std::chars_format::general);
  out.append(buffer.data(), result.ptr);
}

void writeValue(std::string& out, Atom value, int depth) {
  if (depth > 32) {
    out += "null";
    return;
  }
  if (value.isUndefined() || value.isNull()) {
    out += "null";
    return;
  }
  if (value.isBool()) {
    out += value.asBool() ? "true" : "false";
    return;
  }
  if (value.isInt()) {
    out += std::to_string(value.asInt());
    return;
  }
  if (value.isDouble()) {
    appendNumber(out, value.asDouble());
    return;
  }
  if (isStringAtom(value)) {
    appendEscaped(out, stringOfAtom(value));
    return;
  }
  if (!value.isObject()) {
    out += "null";
    return;
  }
  auto* object = value.asObject();
  if (object->kind == GcKind::Array) {
    auto* array = static_cast<avm2::ArrayObject*>(object);
    out.push_back('[');
    bool first = true;
    for (const Atom element : array->elements()) {
      if (!first) {
        out.push_back(',');
      }
      first = false;
      writeValue(out, element, depth + 1);
    }
    out.push_back(']');
    return;
  }
  if (!isScriptObjectKind(object->kind)) {
    out += "null";
    return;
  }
  auto* script_object = static_cast<avm2::ScriptObject*>(object);
  // Sorted keys keep the file stable across saves, so diffs stay readable.
  std::vector<std::pair<std::string, StringId>> keys;
  for (const StringId key : script_object->ownKeys()) {
    keys.emplace_back(globalStrings().view(key), key);
  }
  std::sort(keys.begin(), keys.end(),
            [](const auto& lhs, const auto& rhs) { return lhs.first < rhs.first; });
  out.push_back('{');
  bool first = true;
  for (const auto& [text, key] : keys) {
    Atom member;
    if (!script_object->tryGetOwnProperty(nullptr, key, member)) {
      continue;
    }
    if (!first) {
      out.push_back(',');
    }
    first = false;
    appendEscaped(out, text);
    out.push_back(':');
    writeValue(out, member, depth + 1);
  }
  out.push_back('}');
}

// --- JSON parsing ----------------------------------------------------------

class JsonParser {
 public:
  explicit JsonParser(std::string_view text) : text_(text) {}

  std::optional<Atom> parse() {
    skipSpace();
    auto value = parseValue(0);
    if (!value) {
      return std::nullopt;
    }
    skipSpace();
    if (pos_ != text_.size()) {
      return std::nullopt;
    }
    return value;
  }

 private:
  std::optional<Atom> parseValue(int depth) {
    if (depth > 32 || pos_ >= text_.size()) {
      return std::nullopt;
    }
    switch (text_[pos_]) {
      case '{':
        return parseObject(depth);
      case '[':
        return parseArray(depth);
      case '"': {
        std::string text;
        if (!parseString(text)) {
          return std::nullopt;
        }
        return makeString(text);
      }
      case 't':
        return literal("true", Atom::boolean(true));
      case 'f':
        return literal("false", Atom::boolean(false));
      case 'n':
        return literal("null", Atom::null());
      default:
        return parseNumber();
    }
  }

  std::optional<Atom> literal(std::string_view word, Atom value) {
    if (text_.compare(pos_, word.size(), word) != 0) {
      return std::nullopt;
    }
    pos_ += word.size();
    return value;
  }

  std::optional<Atom> parseNumber() {
    const std::size_t start = pos_;
    if (pos_ < text_.size() && (text_[pos_] == '-' || text_[pos_] == '+')) {
      ++pos_;
    }
    bool digits = false;
    while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
      ++pos_;
      digits = true;
    }
    if (pos_ < text_.size() && text_[pos_] == '.') {
      ++pos_;
      while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
        ++pos_;
        digits = true;
      }
    }
    if (digits && pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < text_.size() && (text_[pos_] == '-' || text_[pos_] == '+')) {
        ++pos_;
      }
      while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
        ++pos_;
      }
    }
    if (!digits) {
      return std::nullopt;
    }
    const std::string text{text_.substr(start, pos_ - start)};
    if (text.find('.') == std::string::npos && text.find('e') == std::string::npos &&
        text.find('E') == std::string::npos) {
      const auto parsed = std::strtoll(text.c_str(), nullptr, 10);
      if (parsed >= INT32_MIN && parsed <= INT32_MAX) {
        return Atom::makeInt(static_cast<std::int32_t>(parsed));
      }
    }
    return Atom::makeDouble(std::strtod(text.c_str(), nullptr));
  }

  std::optional<Atom> parseArray(int depth) {
    ++pos_;  // '['
    std::vector<Atom> elements;
    skipSpace();
    if (pos_ < text_.size() && text_[pos_] == ']') {
      ++pos_;
      return makeArray(std::move(elements));
    }
    while (true) {
      skipSpace();
      auto value = parseValue(depth + 1);
      if (!value) {
        return std::nullopt;
      }
      elements.push_back(*value);
      skipSpace();
      if (pos_ >= text_.size()) {
        return std::nullopt;
      }
      if (text_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (text_[pos_] == ']') {
        ++pos_;
        return makeArray(std::move(elements));
      }
      return std::nullopt;
    }
  }

  std::optional<Atom> parseObject(int depth) {
    ++pos_;  // '{'
    Atom object = makeObject();
    auto* script_object = static_cast<avm2::ScriptObject*>(object.asObject());
    skipSpace();
    if (pos_ < text_.size() && text_[pos_] == '}') {
      ++pos_;
      return object;
    }
    while (true) {
      skipSpace();
      std::string key;
      if (!parseString(key)) {
        return std::nullopt;
      }
      skipSpace();
      if (pos_ >= text_.size() || text_[pos_] != ':') {
        return std::nullopt;
      }
      ++pos_;
      skipSpace();
      auto value = parseValue(depth + 1);
      if (!value) {
        return std::nullopt;
      }
      script_object->setProperty(nullptr, internName(key), *value);
      skipSpace();
      if (pos_ >= text_.size()) {
        return std::nullopt;
      }
      if (text_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (text_[pos_] == '}') {
        ++pos_;
        return object;
      }
      return std::nullopt;
    }
  }

  bool parseString(std::string& out) {
    if (pos_ >= text_.size() || text_[pos_] != '"') {
      return false;
    }
    ++pos_;
    while (pos_ < text_.size()) {
      const char ch = text_[pos_++];
      if (ch == '"') {
        return true;
      }
      if (ch != '\\') {
        out.push_back(ch);
        continue;
      }
      if (pos_ >= text_.size()) {
        return false;
      }
      switch (text_[pos_++]) {
        case '"':
          out.push_back('"');
          break;
        case '\\':
          out.push_back('\\');
          break;
        case '/':
          out.push_back('/');
          break;
        case 'b':
          out.push_back('\b');
          break;
        case 'f':
          out.push_back('\f');
          break;
        case 'n':
          out.push_back('\n');
          break;
        case 'r':
          out.push_back('\r');
          break;
        case 't':
          out.push_back('\t');
          break;
        case 'u': {
          if (pos_ + 4 > text_.size()) {
            return false;
          }
          unsigned code = 0;
          for (int i = 0; i < 4; ++i) {
            const char digit = text_[pos_++];
            code <<= 4;
            if (digit >= '0' && digit <= '9') {
              code |= static_cast<unsigned>(digit - '0');
            } else if (digit >= 'a' && digit <= 'f') {
              code |= static_cast<unsigned>(digit - 'a' + 10);
            } else if (digit >= 'A' && digit <= 'F') {
              code |= static_cast<unsigned>(digit - 'A' + 10);
            } else {
              return false;
            }
          }
          appendUtf8(out, static_cast<std::uint32_t>(code));
          break;
        }
        default:
          return false;
      }
    }
    return false;
  }

  static void appendUtf8(std::string& out, std::uint32_t code) {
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
  }

  void skipSpace() {
    while (pos_ < text_.size()) {
      const char ch = text_[pos_];
      if (ch != ' ' && ch != '\t' && ch != '\n' && ch != '\r') {
        break;
      }
      ++pos_;
    }
  }

  std::string_view text_;
  std::size_t pos_{0};
};

}  // namespace

std::filesystem::path sharedObjectRoot() {
  if (auto& override_root = rootOverride(); override_root.has_value()) {
    return *override_root;
  }
  std::filesystem::path base;
  if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg != nullptr && *xdg != '\0') {
    base = xdg;
  } else if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
    base = std::filesystem::path{home} / ".local" / "share";
  } else {
    base = std::filesystem::current_path();
  }
  return base / "reflash" / "sharedobjects";
}

void setSharedObjectRootOverride(std::optional<std::filesystem::path> root) {
  rootOverride() = std::move(root);
}

std::string movieIdentityHash(std::string_view identity) {
  // FNV-1a, 64 bit: stable across runs and cheap for long paths.
  std::uint64_t hash = 0xcbf29ce484222325ULL;
  for (const char raw : identity) {
    hash ^= static_cast<unsigned char>(raw);
    hash *= 0x100000001b3ULL;
  }
  std::array<char, 17> buffer{};
  const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), hash, 16);
  return std::string{buffer.data(), result.ptr};
}

std::filesystem::path sharedObjectDirectory(std::string_view movie_hash) {
  return sharedObjectRoot() / std::string{movie_hash};
}

std::filesystem::path sharedObjectPath(std::string_view movie_hash, std::string_view name) {
  std::string file{name};
  // Keep the file inside the movie directory whatever the script passes.
  for (char& ch : file) {
    if (ch == '/' || ch == '\\' || ch == '\0') {
      ch = '_';
    }
  }
  if (file.empty()) {
    file = "default";
  }
  return sharedObjectDirectory(movie_hash) / (file + ".json");
}

std::string serializeSharedObject(Atom value) {
  std::string out;
  writeValue(out, value, 0);
  return out;
}

Atom deserializeSharedObject(std::string_view json) {
  JsonParser parser{json};
  auto value = parser.parse();
  return value.has_value() ? *value : Atom::undefined();
}

Atom loadSharedObjectFile(std::string_view movie_hash, std::string_view name) {
  const auto path = sharedObjectPath(movie_hash, name);
  std::ifstream input{path, std::ios::binary};
  if (!input) {
    return Atom::undefined();
  }
  std::ostringstream buffer;
  buffer << input.rdbuf();
  return deserializeSharedObject(buffer.str());
}

bool saveSharedObjectFile(std::string_view movie_hash, std::string_view name, Atom data) {
  const auto directory = sharedObjectDirectory(movie_hash);
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  if (error) {
    return false;
  }
  const auto path = sharedObjectPath(movie_hash, name);
  const auto temporary = path.string() + ".tmp";
  {
    std::ofstream output{temporary, std::ios::binary | std::ios::trunc};
    if (!output) {
      return false;
    }
    output << serializeSharedObject(data);
    output.flush();
    if (!output) {
      return false;
    }
  }
  // Rename is atomic on POSIX, so readers never observe a partial file.
  std::filesystem::rename(temporary, path, error);
  if (error) {
    std::filesystem::remove(temporary, error);
    return false;
  }
  return true;
}

bool removeSharedObjectFile(std::string_view movie_hash, std::string_view name) {
  std::error_code error;
  std::filesystem::remove(sharedObjectPath(movie_hash, name), error);
  return !error;
}

}  // namespace reflash::avm1
