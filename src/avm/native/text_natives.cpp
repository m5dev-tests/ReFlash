#include "avm/native/text_natives.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "avm/native/natives.h"
#include "core/name.h"

namespace reflash::avm2 {
namespace {

using native::argAt;
using native::argInt;
using native::argString;
using native::thisScriptObject;

/// Active bridge. Natives are plain function pointers, so one at a time.
TextBridge* g_text = nullptr;

TextBridge& bridge() {
  return *g_text;
}

/// Script object behind an atom, or nullptr for primitives and other objects.
ScriptObject* asScript(Atom value) {
  if (!value.isObject() || !isScriptObjectKind(value.asObject()->kind)) {
    return nullptr;
  }
  return static_cast<ScriptObject*>(value.asObject());
}

EditTextObject* thisField(MethodEnv* env) {
  if (env == nullptr) {
    return nullptr;
  }
  EditTextObject* field = bridge().fieldOf(env->this_value);
  if (field == nullptr && env->vm != nullptr) {
    throw ThrownValue{env->vm->makeString("TypeError: receiver is not a TextField")};
  }
  return field;
}

std::uint32_t argColour(int argc, Atom* argv, int index, std::uint32_t fallback) {
  return index < argc && !argv[index].isUndefined()
             ? static_cast<std::uint32_t>(argv[index].toInt32())
             : fallback;
}

bool argBool(int argc, Atom* argv, int index, bool fallback) {
  return index < argc && !argv[index].isUndefined() ? argv[index].toInt32() != 0 : fallback;
}

Rgba8 rgbaFromArgb(std::uint32_t argb) {
  return Rgba8{static_cast<std::uint8_t>((argb >> 16) & 0xFFu),
               static_cast<std::uint8_t>((argb >> 8) & 0xFFu),
               static_cast<std::uint8_t>(argb & 0xFFu),
               static_cast<std::uint8_t>((argb >> 24) & 0xFFu)};
}

std::uint32_t argbFromRgba(Rgba8 colour) {
  return (static_cast<std::uint32_t>(colour.a) << 24) |
         (static_cast<std::uint32_t>(colour.r) << 16) |
         (static_cast<std::uint32_t>(colour.g) << 8) | static_cast<std::uint32_t>(colour.b);
}

swf::TextAlign alignFromName(std::string_view name) {
  if (name == "center") {
    return swf::TextAlign::Center;
  }
  if (name == "right") {
    return swf::TextAlign::Right;
  }
  if (name == "justify") {
    return swf::TextAlign::Justify;
  }
  return swf::TextAlign::Left;
}

std::string_view alignName(swf::TextAlign align) {
  switch (align) {
    case swf::TextAlign::Center:
      return "center";
    case swf::TextAlign::Right:
      return "right";
    case swf::TextAlign::Justify:
      return "justify";
    case swf::TextAlign::Left:
      break;
  }
  return "left";
}

/// Strips `<tag ...>` runs so `htmlText` degrades to plain text.
std::string stripTags(std::string_view html) {
  std::string text;
  text.reserve(html.size());
  bool in_tag = false;
  for (const char ch : html) {
    if (ch == '<') {
      in_tag = true;
      continue;
    }
    if (ch == '>') {
      in_tag = false;
      continue;
    }
    if (!in_tag) {
      text.push_back(ch);
    }
  }
  return text;
}

void applyFormat(EditTextObject& field, const TextFormatData& format) {
  if (format.size && *format.size > 0.0) {
    field.setTextHeight(
        static_cast<std::uint16_t>(std::lround(*format.size * swf::kTwipsPerPixel)));
  }
  if (format.color) {
    field.setTextColor(rgbaFromArgb(*format.color));
  }
  if (format.align) {
    field.setAlign(alignFromName(*format.align));
  }
}

// --- TextField natives -----------------------------------------------------

Atom textfield_constructor(MethodEnv* env, int /*argc*/, Atom* /*argv*/) {
  ScriptObject* instance = thisScriptObject(env);
  bridge().createTextField(env->this_value);
  return Atom::makeObject(instance);
}

Atom textfield_get_text(MethodEnv* env, int, Atom*) {
  EditTextObject* field = thisField(env);
  return field != nullptr ? env->vm->makeString(field->text()) : Atom::null();
}

Atom textfield_set_text(MethodEnv* env, int argc, Atom* argv) {
  EditTextObject* field = thisField(env);
  if (field != nullptr) {
    field->setText(argString(argc, argv, 0));
  }
  return Atom::undefined();
}

Atom textfield_get_html_text(MethodEnv* env, int, Atom*) {
  EditTextObject* field = thisField(env);
  return field != nullptr ? env->vm->makeString(field->text()) : Atom::null();
}

Atom textfield_set_html_text(MethodEnv* env, int argc, Atom* argv) {
  EditTextObject* field = thisField(env);
  if (field != nullptr) {
    field->setText(stripTags(argString(argc, argv, 0)));
  }
  return Atom::undefined();
}

Atom textfield_get_text_color(MethodEnv* env, int, Atom*) {
  EditTextObject* field = thisField(env);
  if (field == nullptr) {
    return Atom::null();
  }
  // AS3 exposes textColor as a 24-bit RGB value.
  const swf::Rgba colour = field->definition().text_color;
  return Atom::makeInt(static_cast<std::int32_t>((static_cast<std::uint32_t>(colour.r) << 16) |
                                                (static_cast<std::uint32_t>(colour.g) << 8) |
                                                colour.b));
}

Atom textfield_set_text_color(MethodEnv* env, int argc, Atom* argv) {
  EditTextObject* field = thisField(env);
  if (field != nullptr) {
    const std::uint32_t rgb = argColour(argc, argv, 0, 0x000000u);
    field->setTextColor(rgbaFromArgb(0xFF000000u | (rgb & 0x00FFFFFFu)));
  }
  return Atom::undefined();
}

Atom textfield_get_width(MethodEnv* env, int, Atom*) {
  EditTextObject* field = thisField(env);
  if (field == nullptr) {
    return Atom::null();
  }
  return native::numberAtom(env, swf::twipsToPixels(field->definition().bounds.width()));
}

Atom textfield_set_width(MethodEnv* env, int argc, Atom* argv) {
  EditTextObject* field = thisField(env);
  if (field != nullptr) {
    const double width = native::argNumber(argc, argv, 0, 0.0);
    field->setSize(static_cast<float>(width),
                   swf::twipsToPixels(field->definition().bounds.height()));
  }
  return Atom::undefined();
}

Atom textfield_get_height(MethodEnv* env, int, Atom*) {
  EditTextObject* field = thisField(env);
  if (field == nullptr) {
    return Atom::null();
  }
  return native::numberAtom(env, swf::twipsToPixels(field->definition().bounds.height()));
}

Atom textfield_set_height(MethodEnv* env, int argc, Atom* argv) {
  EditTextObject* field = thisField(env);
  if (field != nullptr) {
    const double height = native::argNumber(argc, argv, 0, 0.0);
    field->setSize(swf::twipsToPixels(field->definition().bounds.width()),
                   static_cast<float>(height));
  }
  return Atom::undefined();
}

Atom textfield_get_word_wrap(MethodEnv* env, int, Atom*) {
  EditTextObject* field = thisField(env);
  return Atom::boolean(field != nullptr && field->definition().word_wrap);
}

Atom textfield_set_word_wrap(MethodEnv* env, int argc, Atom* argv) {
  EditTextObject* field = thisField(env);
  if (field != nullptr) {
    field->setWordWrap(argBool(argc, argv, 0, false));
  }
  return Atom::undefined();
}

Atom textfield_get_multiline(MethodEnv* env, int, Atom*) {
  EditTextObject* field = thisField(env);
  return Atom::boolean(field != nullptr && field->definition().multiline);
}

Atom textfield_set_multiline(MethodEnv* env, int argc, Atom* argv) {
  EditTextObject* field = thisField(env);
  if (field != nullptr) {
    field->setMultiline(argBool(argc, argv, 0, false));
  }
  return Atom::undefined();
}

Atom textfield_get_border(MethodEnv* env, int, Atom*) {
  EditTextObject* field = thisField(env);
  return Atom::boolean(field != nullptr && field->border());
}

Atom textfield_set_border(MethodEnv* env, int argc, Atom* argv) {
  EditTextObject* field = thisField(env);
  if (field != nullptr) {
    field->setBorder(argBool(argc, argv, 0, false));
  }
  return Atom::undefined();
}

Atom textfield_get_border_color(MethodEnv* env, int, Atom*) {
  EditTextObject* field = thisField(env);
  return field != nullptr ? Atom::makeInt(static_cast<std::int32_t>(
                                argbFromRgba(field->borderColor())))
                          : Atom::null();
}

Atom textfield_set_border_color(MethodEnv* env, int argc, Atom* argv) {
  EditTextObject* field = thisField(env);
  if (field != nullptr) {
    field->setBorderColor(rgbaFromArgb(argColour(argc, argv, 0, 0xFF000000u)));
  }
  return Atom::undefined();
}

Atom textfield_get_background(MethodEnv* env, int, Atom*) {
  EditTextObject* field = thisField(env);
  return Atom::boolean(field != nullptr && field->background());
}

Atom textfield_set_background(MethodEnv* env, int argc, Atom* argv) {
  EditTextObject* field = thisField(env);
  if (field != nullptr) {
    field->setBackground(argBool(argc, argv, 0, false));
  }
  return Atom::undefined();
}

Atom textfield_get_background_color(MethodEnv* env, int, Atom*) {
  EditTextObject* field = thisField(env);
  return field != nullptr ? Atom::makeInt(static_cast<std::int32_t>(
                                argbFromRgba(field->backgroundColor())))
                          : Atom::null();
}

Atom textfield_set_background_color(MethodEnv* env, int argc, Atom* argv) {
  EditTextObject* field = thisField(env);
  if (field != nullptr) {
    field->setBackgroundColor(rgbaFromArgb(argColour(argc, argv, 0, 0xFFFFFFFFu)));
  }
  return Atom::undefined();
}

Atom textfield_get_text_width(MethodEnv* env, int, Atom*) {
  EditTextObject* field = thisField(env);
  if (field == nullptr) {
    return Atom::null();
  }
  return native::numberAtom(env, 
      swf::twipsToPixels(field->measuredTextWidth(bridge().stage().movie().characters)));
}

Atom textfield_get_text_height(MethodEnv* env, int, Atom*) {
  EditTextObject* field = thisField(env);
  if (field == nullptr) {
    return Atom::null();
  }
  const auto& definition = field->definition();
  return native::numberAtom(env, swf::twipsToPixels(definition.font_height > 0 ? definition.font_height
                                                                       : 240));
}

Atom textfield_append_text(MethodEnv* env, int argc, Atom* argv) {
  EditTextObject* field = thisField(env);
  if (field != nullptr) {
    field->setText(field->text() + argString(argc, argv, 0));
  }
  return Atom::undefined();
}

Atom textfield_set_text_format(MethodEnv* env, int argc, Atom* argv) {
  EditTextObject* field = thisField(env);
  const TextFormatData* format = bridge().formatOf(argAt(argc, argv, 0));
  if (field != nullptr && format != nullptr) {
    applyFormat(*field, *format);
  }
  return Atom::undefined();
}

Atom textfield_get_default_text_format(MethodEnv* env, int, Atom*) {
  EditTextObject* field = thisField(env);
  if (field == nullptr) {
    return Atom::null();
  }
  const swf::EditTextDefinition& definition = field->definition();
  TextFormatData format;
  format.size = swf::twipsToPixels(definition.font_height > 0 ? definition.font_height : 240);
  const swf::Rgba colour = definition.text_color;
  format.color = argbFromRgba(Rgba8{colour.r, colour.g, colour.b, 255});
  format.align = std::string{alignName(definition.align)};
  return bridge().makeFormatObject(format);
}

Atom textfield_set_default_text_format(MethodEnv* env, int argc, Atom* argv) {
  EditTextObject* field = thisField(env);
  const TextFormatData* format = bridge().formatOf(argAt(argc, argv, 0));
  if (field != nullptr && format != nullptr) {
    applyFormat(*field, *format);
  }
  return Atom::undefined();
}

// --- TextFormat natives ----------------------------------------------------

Atom textformat_constructor(MethodEnv* env, int argc, Atom* argv) {
  ScriptObject* instance = thisScriptObject(env);
  TextFormatData* created = bridge().createFormat(env->this_value);
  if (created == nullptr) {
    return Atom::null();
  }
  TextFormatData& format = *created;
  if (argc > 0 && !argv[0].isUndefined() && !argv[0].isNull()) {
    format.font = argString(argc, argv, 0);
  }
  if (argc > 1 && !argv[1].isUndefined() && !argv[1].isNull()) {
    format.size = native::argNumber(argc, argv, 1, 12.0);
  }
  if (argc > 2 && !argv[2].isUndefined() && !argv[2].isNull()) {
    format.color = argColour(argc, argv, 2, 0x000000);
  }
  if (argc > 3 && !argv[3].isUndefined() && !argv[3].isNull()) {
    format.bold = argBool(argc, argv, 3, false);
  }
  if (argc > 4 && !argv[4].isUndefined() && !argv[4].isNull()) {
    format.italic = argBool(argc, argv, 4, false);
  }
  if (argc > 5 && !argv[5].isUndefined() && !argv[5].isNull()) {
    format.align = argString(argc, argv, 5);
  }
  return Atom::makeObject(instance);
}

TextFormatData* thisFormat(MethodEnv* env) {
  if (env == nullptr) {
    return nullptr;
  }
  return const_cast<TextFormatData*>(bridge().formatOf(env->this_value));
}

Atom textformat_get_font(MethodEnv* env, int, Atom*) {
  TextFormatData* format = thisFormat(env);
  return format != nullptr && format->font ? env->vm->makeString(*format->font) : Atom::null();
}

Atom textformat_set_font(MethodEnv* env, int argc, Atom* argv) {
  if (TextFormatData* format = thisFormat(env)) {
    format->font = argString(argc, argv, 0);
  }
  return Atom::undefined();
}

Atom textformat_get_size(MethodEnv* env, int, Atom*) {
  TextFormatData* format = thisFormat(env);
  return format != nullptr && format->size ? native::numberAtom(env, *format->size) : Atom::null();
}

Atom textformat_set_size(MethodEnv* env, int argc, Atom* argv) {
  if (TextFormatData* format = thisFormat(env)) {
    format->size = native::argNumber(argc, argv, 0, 12.0);
  }
  return Atom::undefined();
}

Atom textformat_get_color(MethodEnv* env, int, Atom*) {
  TextFormatData* format = thisFormat(env);
  return format != nullptr && format->color
             ? Atom::makeInt(static_cast<std::int32_t>(*format->color))
             : Atom::null();
}

Atom textformat_set_color(MethodEnv* env, int argc, Atom* argv) {
  if (TextFormatData* format = thisFormat(env)) {
    format->color = argColour(argc, argv, 0, 0x000000);
  }
  return Atom::undefined();
}

Atom textformat_get_bold(MethodEnv* env, int, Atom*) {
  TextFormatData* format = thisFormat(env);
  return format != nullptr && format->bold ? Atom::boolean(*format->bold) : Atom::null();
}

Atom textformat_set_bold(MethodEnv* env, int argc, Atom* argv) {
  if (TextFormatData* format = thisFormat(env)) {
    format->bold = argBool(argc, argv, 0, false);
  }
  return Atom::undefined();
}

Atom textformat_get_italic(MethodEnv* env, int, Atom*) {
  TextFormatData* format = thisFormat(env);
  return format != nullptr && format->italic ? Atom::boolean(*format->italic) : Atom::null();
}

Atom textformat_set_italic(MethodEnv* env, int argc, Atom* argv) {
  if (TextFormatData* format = thisFormat(env)) {
    format->italic = argBool(argc, argv, 0, false);
  }
  return Atom::undefined();
}

Atom textformat_get_align(MethodEnv* env, int, Atom*) {
  TextFormatData* format = thisFormat(env);
  return format != nullptr && format->align ? env->vm->makeString(*format->align)
                                            : Atom::null();
}

Atom textformat_set_align(MethodEnv* env, int argc, Atom* argv) {
  if (TextFormatData* format = thisFormat(env)) {
    format->align = argString(argc, argv, 0);
  }
  return Atom::undefined();
}

}  // namespace

TextBridge::TextBridge(Vm& vm, DisplayBridge& display, Stage& stage)
    : vm_(vm), display_(display), stage_(stage) {
  g_text = this;
}

TextBridge::~TextBridge() {
  if (g_text == this) {
    g_text = nullptr;
  }
}

void TextBridge::install() {
  ClassObject* object_class = vm_.findClass("Object");
  text_format_class_ = vm_.defineClass("TextFormat", object_class);
  text_field_class_ = vm_.defineClass("TextField", display_.displayObjectClass());

  text_format_class_->setConstructor(vm_.makeNativeMethod("TextFormat", textformat_constructor));
  text_field_class_->setConstructor(vm_.makeNativeMethod("TextField", textfield_constructor));

  Traits* format = text_format_class_->instanceTraits();
  vm_.addNativeAccessor(format, "font", textformat_get_font, textformat_set_font);
  vm_.addNativeAccessor(format, "size", textformat_get_size, textformat_set_size);
  vm_.addNativeAccessor(format, "color", textformat_get_color, textformat_set_color);
  vm_.addNativeAccessor(format, "bold", textformat_get_bold, textformat_set_bold);
  vm_.addNativeAccessor(format, "italic", textformat_get_italic, textformat_set_italic);
  vm_.addNativeAccessor(format, "align", textformat_get_align, textformat_set_align);

  Traits* field = text_field_class_->instanceTraits();
  vm_.addNativeAccessor(field, "text", textfield_get_text, textfield_set_text);
  vm_.addNativeAccessor(field, "htmlText", textfield_get_html_text, textfield_set_html_text);
  vm_.addNativeAccessor(field, "textColor", textfield_get_text_color, textfield_set_text_color);
  vm_.addNativeAccessor(field, "width", textfield_get_width, textfield_set_width);
  vm_.addNativeAccessor(field, "height", textfield_get_height, textfield_set_height);
  vm_.addNativeAccessor(field, "wordWrap", textfield_get_word_wrap, textfield_set_word_wrap);
  vm_.addNativeAccessor(field, "multiline", textfield_get_multiline, textfield_set_multiline);
  vm_.addNativeAccessor(field, "border", textfield_get_border, textfield_set_border);
  vm_.addNativeAccessor(field, "borderColor", textfield_get_border_color,
                        textfield_set_border_color);
  vm_.addNativeAccessor(field, "background", textfield_get_background, textfield_set_background);
  vm_.addNativeAccessor(field, "backgroundColor", textfield_get_background_color,
                        textfield_set_background_color);
  vm_.addNativeAccessor(field, "textWidth", textfield_get_text_width, nullptr);
  vm_.addNativeAccessor(field, "textHeight", textfield_get_text_height, nullptr);
  vm_.addNativeAccessor(field, "defaultTextFormat", textfield_get_default_text_format,
                        textfield_set_default_text_format);
  vm_.addNativeMethod(field, "setTextFormat", textfield_set_text_format);
  vm_.addNativeMethod(field, "appendText", textfield_append_text);
}

EditTextObject* TextBridge::createTextField(Atom instance) {
  const ScriptObject* key = asScript(instance);
  swf::EditTextDefinition definition;
  definition.has_text = true;
  definition.has_text_color = true;
  definition.text_color = swf::Rgba{0, 0, 0, 255};
  definition.font_height = 240;
  definition.multiline = true;
  definition.bounds = swf::Rect{0, 2000, 0, 400};  // 100 x 20 pixels
  auto object = std::make_unique<EditTextObject>(0, definition);
  auto* raw = static_cast<EditTextObject*>(staging_.addChild(std::move(object)));
  if (key != nullptr) {
    fields_[key] = raw;
    field_atoms_.push_back(instance);
  }
  display_.bindInstance(instance, raw);
  return raw;
}

TextFormatData* TextBridge::createFormat(Atom instance) {
  const ScriptObject* key = asScript(instance);
  if (key == nullptr) {
    return nullptr;
  }
  TextFormatData& data = formats_[key];
  return &data;
}

Atom TextBridge::makeFormatObject(const TextFormatData& data) {
  ScriptObject* instance = vm_.allocateObject(text_format_class_);
  if (instance == nullptr) {
    return Atom::null();
  }
  const Atom value = Atom::makeObject(instance);
  if (TextFormatData* stored = createFormat(value)) {
    *stored = data;
  }
  format_atoms_.push_back(value);
  return value;
}

EditTextObject* TextBridge::fieldOf(Atom value) const {
  const ScriptObject* key = asScript(value);
  if (key == nullptr) {
    return nullptr;
  }
  const auto found = fields_.find(key);
  return found != fields_.end() ? found->second : nullptr;
}

const TextFormatData* TextBridge::formatOf(Atom value) const {
  const ScriptObject* key = asScript(value);
  if (key == nullptr) {
    return nullptr;
  }
  const auto found = formats_.find(key);
  return found != formats_.end() ? &found->second : nullptr;
}

}  // namespace reflash::avm2
