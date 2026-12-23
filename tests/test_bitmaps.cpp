#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <jpeglib.h>
#include <png.h>
#include <zlib.h>

#include "avm/avm2/interp.h"
#include "avm/avm2/opcodes.h"
#include "avm/native/bitmap_natives.h"
#include "avm/native/display_natives.h"
#include "core/name.h"
#include "render/displaylist.h"
#include "render/rasterizer.h"
#include "render/sw/backend_sw.h"
#include "swf/abc.h"
#include "swf/bitmap_tags.h"
#include "swf/reader.h"
#include "support/abc_builder.h"
#include "support/swf_builder.h"

namespace {

int g_failures = 0;

void check(bool passed, const char* expression, int line) {
  if (!passed) {
    std::fprintf(stderr, "  FAIL (line %d): %s\n", line, expression);
    ++g_failures;
  }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

using reflash::Atom;
using reflash::Rgba8;
using reflash::Surface;
using reflash::avm2::Op;
using reflash::avm2::Vm;
using reflash::test::AbcBuilder;
using reflash::test::Code;

constexpr Rgba8 kRed{255, 0, 0, 255};
constexpr Rgba8 kGreen{0, 255, 0, 255};
constexpr Rgba8 kBlue{0, 0, 255, 255};

bool near(int value, int expected, int tolerance = 2) {
  return std::abs(value - expected) <= tolerance;
}

bool sameColour(Rgba8 actual, Rgba8 expected, int tolerance = 2) {
  return near(actual.r, expected.r, tolerance) && near(actual.g, expected.g, tolerance) &&
         near(actual.b, expected.b, tolerance) && near(actual.a, expected.a, tolerance);
}

std::vector<std::uint8_t> deflate(const std::vector<std::uint8_t>& data) {
  uLongf size = compressBound(static_cast<uLong>(data.size()));
  std::vector<std::uint8_t> out(size);
  compress2(out.data(), &size, data.data(), static_cast<uLong>(data.size()), Z_BEST_COMPRESSION);
  out.resize(size);
  return out;
}

void appendLe16(std::vector<std::uint8_t>& out, std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
  out.push_back(static_cast<std::uint8_t>(value >> 8));
}

void appendLe32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  appendLe16(out, static_cast<std::uint16_t>(value & 0xFFFFu));
  appendLe16(out, static_cast<std::uint16_t>(value >> 16));
}

std::vector<std::uint8_t> encodeJpeg(const std::vector<Rgba8>& pixels, int width, int height) {
  jpeg_compress_struct info{};
  jpeg_error_mgr errors{};
  info.err = jpeg_std_error(&errors);
  jpeg_create_compress(&info);

  unsigned char* buffer = nullptr;
  unsigned long buffer_size = 0;
  jpeg_mem_dest(&info, &buffer, &buffer_size);

  info.image_width = static_cast<JDIMENSION>(width);
  info.image_height = static_cast<JDIMENSION>(height);
  info.input_components = 3;
  info.in_color_space = JCS_RGB;
  jpeg_set_defaults(&info);
  jpeg_set_quality(&info, 95, TRUE);
  info.comp_info[0].h_samp_factor = 1;  // no chroma subsampling: keep colours exact
  info.comp_info[0].v_samp_factor = 1;
  jpeg_start_compress(&info, TRUE);

  std::vector<std::uint8_t> row(static_cast<std::size_t>(width) * 3);
  while (info.next_scanline < info.image_height) {
    const auto* source = &pixels[static_cast<std::size_t>(info.next_scanline) * width];
    for (int x = 0; x < width; ++x) {
      row[static_cast<std::size_t>(x) * 3] = source[x].r;
      row[static_cast<std::size_t>(x) * 3 + 1] = source[x].g;
      row[static_cast<std::size_t>(x) * 3 + 2] = source[x].b;
    }
    JSAMPROW rows[1] = {row.data()};
    jpeg_write_scanlines(&info, rows, 1);
  }
  jpeg_finish_compress(&info);
  std::vector<std::uint8_t> out(buffer, buffer + buffer_size);
  jpeg_destroy_compress(&info);
  std::free(buffer);
  return out;
}

std::vector<std::uint8_t> encodePng(const std::vector<Rgba8>& pixels, int width, int height) {
  png_image image{};
  image.version = PNG_IMAGE_VERSION;
  image.width = static_cast<png_uint_32>(width);
  image.height = static_cast<png_uint_32>(height);
  image.format = PNG_FORMAT_RGBA;
  png_alloc_size_t size = 0;
  png_image_write_to_memory(&image, nullptr, &size, 0, pixels.data(), 0, nullptr);
  std::vector<std::uint8_t> out(size);
  png_image_write_to_memory(&image, out.data(), &size, 0, pixels.data(), 0, nullptr);
  out.resize(size);
  return out;
}

/// DefineBitsLossless(2) payload around already padded rows.
std::vector<std::uint8_t> losslessPayload(std::uint16_t character_id, std::uint8_t format,
                                          std::uint16_t width, std::uint16_t height,
                                          const std::vector<std::uint8_t>& colour_table,
                                          const std::vector<std::uint8_t>& rows) {
  std::vector<std::uint8_t> payload;
  appendLe16(payload, character_id);
  payload.push_back(format);
  appendLe16(payload, width);
  appendLe16(payload, height);
  if (format == 3) {
    payload.push_back(static_cast<std::uint8_t>(colour_table.size() / 3 - 1));
  }
  std::vector<std::uint8_t> raw = colour_table;
  raw.insert(raw.end(), rows.begin(), rows.end());
  const auto compressed = deflate(raw);
  payload.insert(payload.end(), compressed.begin(), compressed.end());
  return payload;
}

// --- lossless decoders -----------------------------------------------------

void testLosslessColormapped() {
  std::vector<std::uint8_t> table{255, 0, 0, 0, 0, 255};
  std::vector<std::uint8_t> rows{0, 1, 0, 1, 1, 0, 1, 0};
  const auto payload = losslessPayload(7, 3, 4, 2, table, rows);

  swf::Diagnostic diagnostic;
  auto bitmap = swf::parseBitmapTag(swf::TagCode::DefineBitsLossless, payload, {}, &diagnostic);
  CHECK(bitmap.has_value());
  if (!bitmap) {
    std::fprintf(stderr, "  %s\n", diagnostic.message.c_str());
    return;
  }
  CHECK(bitmap->character_id == 7);
  CHECK(bitmap->encoding == swf::BitmapEncoding::LosslessColormapped);
  CHECK(bitmap->surface.width() == 4);
  CHECK(bitmap->surface.height() == 2);
  CHECK(sameColour(bitmap->surface.getPixel(0, 0), kRed));
  CHECK(sameColour(bitmap->surface.getPixel(1, 0), kBlue));
  CHECK(sameColour(bitmap->surface.getPixel(0, 1), kBlue));
  CHECK(!bitmap->has_alpha);
}

void testLosslessRgb15() {
  // Pure red (0x7C00) then pure green (0x03E0).
  std::vector<std::uint8_t> rows{0x00, 0x7C, 0xE0, 0x03};
  const auto payload = losslessPayload(9, 4, 2, 1, {}, rows);

  swf::Diagnostic diagnostic;
  auto bitmap = swf::parseBitmapTag(swf::TagCode::DefineBitsLossless, payload, {}, &diagnostic);
  CHECK(bitmap.has_value());
  if (!bitmap) {
    std::fprintf(stderr, "  %s\n", diagnostic.message.c_str());
    return;
  }
  CHECK(bitmap->encoding == swf::BitmapEncoding::LosslessRgb);
  CHECK(sameColour(bitmap->surface.getPixel(0, 0), kRed));
  CHECK(sameColour(bitmap->surface.getPixel(1, 0), kGreen));
}

void testLosslessArgb32() {
  // Lossless2 stores premultiplied ARGB bytes: half-alpha red is (128, 128, 0, 0).
  std::vector<std::uint8_t> rows{128, 128, 0, 0, 255, 255, 255, 255};
  const auto payload = losslessPayload(11, 5, 2, 1, {}, rows);

  swf::Diagnostic diagnostic;
  auto bitmap = swf::parseBitmapTag(swf::TagCode::DefineBitsLossless2, payload, {}, &diagnostic);
  CHECK(bitmap.has_value());
  if (!bitmap) {
    std::fprintf(stderr, "  %s\n", diagnostic.message.c_str());
    return;
  }
  CHECK(bitmap->encoding == swf::BitmapEncoding::LosslessRgba);
  CHECK(bitmap->has_alpha);
  CHECK(bitmap->surface.getPremultiplied(0, 0) == 0x80000080u);
  CHECK(sameColour(bitmap->surface.getPixel(0, 0), Rgba8{255, 0, 0, 128}));
  CHECK(bitmap->surface.getPremultiplied(1, 0) == 0xFFFFFFFFu);
}

void testTruncatedLossless() {
  auto payload = losslessPayload(12, 5, 2, 1, {}, {255, 0, 0, 255});
  payload.resize(payload.size() - 4);  // cut into the zlib stream
  swf::Diagnostic diagnostic;
  CHECK(!swf::parseBitmapTag(swf::TagCode::DefineBitsLossless2, payload, {}, &diagnostic)
             .has_value());
  CHECK(!diagnostic.message.empty());
}

// --- JPEG / PNG ------------------------------------------------------------

void testJpeg2Decode() {
  const std::vector<Rgba8> pixels{kRed, kGreen, kBlue, kRed, kGreen, kBlue};
  const auto jpeg = encodeJpeg(pixels, 3, 2);

  std::vector<std::uint8_t> payload;
  appendLe16(payload, 21);
  payload.insert(payload.end(), jpeg.begin(), jpeg.end());

  swf::Diagnostic diagnostic;
  auto bitmap = swf::parseBitmapTag(swf::TagCode::DefineBitsJPEG2, payload, {}, &diagnostic);
  CHECK(bitmap.has_value());
  if (!bitmap) {
    std::fprintf(stderr, "  %s\n", diagnostic.message.c_str());
    return;
  }
  CHECK(bitmap->encoding == swf::BitmapEncoding::Jpeg);
  CHECK(bitmap->surface.width() == 3);
  CHECK(bitmap->surface.height() == 2);
  CHECK(sameColour(bitmap->surface.getPixel(0, 0), kRed, 14));
  CHECK(sameColour(bitmap->surface.getPixel(1, 0), kGreen, 14));
  CHECK(sameColour(bitmap->surface.getPixel(2, 0), kBlue, 14));
  CHECK(!bitmap->has_alpha);
}

void testJpegTablesJoin() {
  const std::vector<Rgba8> pixels{kBlue, kBlue, kBlue, kBlue};
  const auto jpeg = encodeJpeg(pixels, 2, 2);

  std::size_t sos = 0;
  for (std::size_t i = 0; i + 1 < jpeg.size(); ++i) {
    if (jpeg[i] == 0xFF && jpeg[i + 1] == 0xDA) {
      sos = i;
      break;
    }
  }
  CHECK(sos > 0);
  if (sos == 0) {
    return;
  }

  // JPEGTables keeps the stream up to SOS; DefineBits carries SOI + the scan.
  const std::vector<std::uint8_t> tables(jpeg.begin(),
                                         jpeg.begin() + static_cast<std::ptrdiff_t>(sos));
  auto parsed_tables = swf::parseJpegTables(tables);
  CHECK(parsed_tables.has_value());

  std::vector<std::uint8_t> payload;
  appendLe16(payload, 22);
  payload.push_back(0xFF);
  payload.push_back(0xD8);
  payload.insert(payload.end(), jpeg.begin() + static_cast<std::ptrdiff_t>(sos), jpeg.end());

  swf::Diagnostic diagnostic;
  const std::span<const std::uint8_t> table_span =
      parsed_tables ? std::span<const std::uint8_t>(*parsed_tables)
                    : std::span<const std::uint8_t>{};
  auto bitmap =
      swf::parseBitmapTag(swf::TagCode::DefineBits, payload, table_span, &diagnostic);
  CHECK(bitmap.has_value());
  if (!bitmap) {
    std::fprintf(stderr, "  %s\n", diagnostic.message.c_str());
    return;
  }
  CHECK(bitmap->surface.width() == 2);
  CHECK(sameColour(bitmap->surface.getPixel(1, 1), kBlue, 14));

  // Without the shared tables the fragment cannot stand alone.
  swf::Diagnostic missing;
  CHECK(!swf::parseBitmapTag(swf::TagCode::DefineBits, payload, {}, &missing).has_value());
}

void testErroneousJpegHeader() {
  const std::vector<Rgba8> pixels{kRed, kRed, kRed, kRed};
  const auto jpeg = encodeJpeg(pixels, 2, 2);

  std::vector<std::uint8_t> payload;
  appendLe16(payload, 23);
  const std::uint8_t stray[4] = {0xFF, 0xD9, 0xFF, 0xD8};
  payload.insert(payload.end(), std::begin(stray), std::end(stray));
  payload.insert(payload.end(), jpeg.begin(), jpeg.end());

  swf::Diagnostic diagnostic;
  auto bitmap = swf::parseBitmapTag(swf::TagCode::DefineBitsJPEG2, payload, {}, &diagnostic);
  CHECK(bitmap.has_value());
  if (bitmap) {
    CHECK(sameColour(bitmap->surface.getPixel(0, 0), kRed, 14));
  } else {
    std::fprintf(stderr, "  %s\n", diagnostic.message.c_str());
  }
}

void testJpegWithAlpha() {
  const std::vector<Rgba8> pixels{kRed, kRed, kRed, kRed};
  const auto jpeg = encodeJpeg(pixels, 2, 2);
  const std::vector<std::uint8_t> alpha_bytes{255, 0, 128, 64};
  const auto alpha = deflate(alpha_bytes);

  std::vector<std::uint8_t> payload;
  appendLe16(payload, 24);
  appendLe32(payload, static_cast<std::uint32_t>(jpeg.size()));
  payload.insert(payload.end(), jpeg.begin(), jpeg.end());
  payload.insert(payload.end(), alpha.begin(), alpha.end());

  swf::Diagnostic diagnostic;
  auto bitmap = swf::parseBitmapTag(swf::TagCode::DefineBitsJPEG3, payload, {}, &diagnostic);
  CHECK(bitmap.has_value());
  if (!bitmap) {
    std::fprintf(stderr, "  %s\n", diagnostic.message.c_str());
    return;
  }
  CHECK(bitmap->has_alpha);
  CHECK(bitmap->surface.width() == 2);
  const auto opaque = bitmap->surface.getPremultiplied(0, 0);
  CHECK(near(static_cast<int>(opaque >> 24), 255, 2));
  CHECK(near(static_cast<int>(opaque & 0xFFu), 255, 20));
  CHECK((bitmap->surface.getPremultiplied(1, 0) >> 24) == 0u);
  const auto half = bitmap->surface.getPremultiplied(0, 1);
  CHECK(near(static_cast<int>(half >> 24), 128, 3));
  CHECK(near(static_cast<int>(half & 0xFFu), 128, 20));
}

void testPngDecode() {
  const std::vector<Rgba8> pixels{kRed, Rgba8{0, 0, 0, 0}, kGreen, Rgba8{0, 0, 255, 128}};
  const auto png = encodePng(pixels, 2, 2);

  std::vector<std::uint8_t> payload;
  appendLe16(payload, 25);
  payload.insert(payload.end(), png.begin(), png.end());

  swf::Diagnostic diagnostic;
  auto bitmap = swf::parseBitmapTag(swf::TagCode::DefineBitsJPEG2, payload, {}, &diagnostic);
  CHECK(bitmap.has_value());
  if (!bitmap) {
    std::fprintf(stderr, "  %s\n", diagnostic.message.c_str());
    return;
  }
  CHECK(bitmap->encoding == swf::BitmapEncoding::Png);
  CHECK(bitmap->surface.width() == 2);
  CHECK(bitmap->has_alpha);
  CHECK(sameColour(bitmap->surface.getPixel(0, 0), kRed));
  CHECK(bitmap->surface.getPremultiplied(1, 0) == 0u);
  CHECK(sameColour(bitmap->surface.getPixel(0, 1), kGreen));
}

// --- bitmap fills ----------------------------------------------------------

/// A 20x20 twip square (one pixel) filled with `fill`.
swf::Shape squareShape(std::uint16_t character_id, swf::FillStyle fill) {
  swf::Shape shape;
  shape.version = swf::ShapeVersion::V2;
  shape.character_id = character_id;
  shape.bounds = swf::Rect{0, 20, 0, 20};
  shape.fill_styles.push_back(fill);

  swf::StyleChangeRecord start;
  start.has_move_to = true;
  start.has_fill1 = true;
  start.fill1 = 1;
  start.new_styles = true;
  start.fill_styles.push_back(fill);
  start.num_fill_bits = 1;
  start.num_line_bits = 0;
  shape.records.push_back(start);

  shape.records.push_back(swf::StraightEdgeRecord{20, 0});
  shape.records.push_back(swf::StraightEdgeRecord{0, 20});
  shape.records.push_back(swf::StraightEdgeRecord{-20, 0});
  shape.records.push_back(swf::StraightEdgeRecord{0, -20});
  return shape;
}

swf::FillStyle bitmapFill(swf::FillType type, std::uint16_t bitmap_id, float scale) {
  swf::FillStyle fill;
  fill.type = type;
  fill.bitmap_id = bitmap_id;
  fill.bitmap_matrix.scale_x = scale;
  fill.bitmap_matrix.scale_y = scale;
  return fill;
}

void testBitmapFillRepeat() {
  Surface bitmap(2, 2);
  bitmap.setPixel(0, 0, kRed);
  bitmap.setPixel(1, 0, kGreen);
  bitmap.setPixel(0, 1, kBlue);
  bitmap.setPixel(1, 1, kRed);

  const auto shape = squareShape(1, bitmapFill(swf::FillType::BitmapRepeatNonSmoothed, 5, 20.0f));

  reflash::RasterOptions options;
  options.antialias = false;
  options.bitmap_lookup = [&bitmap](std::uint16_t id) { return id == 5 ? &bitmap : nullptr; };
  auto raster = reflash::rasterizeShape(shape, options);
  CHECK(raster.has_value());
  if (raster) {
    CHECK(sameColour(raster->surface.getPixel(0, 0), kRed));
  }
}

void testBitmapFillClampTransparent() {
  Surface bitmap(2, 2);
  bitmap.clear(kGreen);

  // Five twips per texel: the 2x2 bitmap covers the top-left quarter only.
  const auto shape = squareShape(2, bitmapFill(swf::FillType::BitmapClampNonSmoothed, 6, 5.0f));

  reflash::RasterOptions options;
  options.antialias = false;
  options.scale = 4.0f;
  options.bitmap_lookup = [&bitmap](std::uint16_t id) { return id == 6 ? &bitmap : nullptr; };
  auto raster = reflash::rasterizeShape(shape, options);
  CHECK(raster.has_value());
  if (raster) {
    CHECK(sameColour(raster->surface.getPixel(0, 0), kGreen));
    const int far_x = raster->surface.width() - 1;
    const int far_y = raster->surface.height() - 1;
    CHECK((raster->surface.getPremultiplied(far_x, far_y) >> 24) == 0u);
  }
}

void testBitmapFillMissingIsMagenta() {
  const auto shape = squareShape(3, bitmapFill(swf::FillType::BitmapRepeat, 77, 1.0f));
  reflash::RasterOptions options;
  options.antialias = false;
  options.bitmap_lookup = [](std::uint16_t) { return static_cast<const Surface*>(nullptr); };
  auto raster = reflash::rasterizeShape(shape, options);
  CHECK(raster.has_value());
  if (raster) {
    CHECK(sameColour(raster->surface.getPixel(0, 0), Rgba8{255, 0, 255, 255}));
  }
}

// --- end to end: a bitmap on the timeline ----------------------------------

void testBitmapOnTimeline() {
  std::vector<std::uint8_t> table{255, 0, 0, 0, 255, 0};
  std::vector<std::uint8_t> rows{0, 1, 0, 0, 1, 0, 0, 0};
  const auto bitmap_payload = losslessPayload(4, 3, 2, 2, table, rows);

  std::vector<std::uint8_t> tags;
  reflash::test::appendTag(tags, swf::TagCode::DefineBitsLossless, bitmap_payload);

  reflash::test::BitWriter place;
  place.u8(0x06);  // has character, has matrix
  place.u16(1);
  place.u16(4);
  place.matrix(swf::Matrix{});
  reflash::test::appendTag(tags, swf::TagCode::PlaceObject2, place.take());
  reflash::test::appendTag(tags, swf::TagCode::ShowFrame, {});

  const auto movie_bytes = reflash::test::buildMovie(swf::Rect{0, 40, 0, 40}, 24.0f, 1, tags);
  auto reader = swf::Reader::open(std::span<const std::uint8_t>(movie_bytes));
  CHECK(reader.has_value());
  if (!reader) {
    return;
  }
  swf::Diagnostic diagnostic;
  auto movie = reflash::buildMovieDefinition(*reader, &diagnostic);
  CHECK(movie.has_value());
  if (!movie) {
    std::fprintf(stderr, "  %s\n", diagnostic.message.c_str());
    return;
  }
  CHECK(movie->characters.bitmapCount() == 1);
  CHECK(movie->skipped_characters.empty());
  for (const auto& skipped : movie->skipped_characters) {
    std::fprintf(stderr, "  skipped: %s\n", skipped.message.c_str());
  }

  reflash::Stage stage(*movie);
  CHECK(stage.root().childCount() == 1);
  CHECK(stage.root().childAt(0) != nullptr && stage.root().childAt(0)->isBitmap());

  reflash::BackendSW backend;
  stage.render(backend);
  // The 40x40 twip stage is 2x2 pixels: one stage pixel per bitmap texel.
  CHECK(stage.width() == 2 && stage.height() == 2);
  CHECK(sameColour(stage.surface().getPixel(0, 0), kRed));
  CHECK(sameColour(stage.surface().getPixel(1, 0), kGreen));
  CHECK(sameColour(stage.surface().getPixel(0, 1), kGreen));
  CHECK(sameColour(stage.surface().getPixel(1, 1), kRed));
  stage.releaseTextures(backend);
}

// --- BitmapData / Bitmap natives -------------------------------------------

struct VmHarness {
  std::optional<swf::AbcFile> abc;
  std::unique_ptr<Vm> vm;
  std::vector<std::string> trace;

  bool build(const std::vector<std::uint8_t>& bytes) {
    swf::Diagnostic diagnostic;
    abc = swf::AbcFile::parse(bytes, &diagnostic);
    if (!abc) {
      std::fprintf(stderr, "  abc parse failed: %s\n", diagnostic.message.c_str());
      return false;
    }
    vm = std::make_unique<Vm>(*abc);
    vm->setTraceSink([this](std::string_view line) { trace.emplace_back(line); });
    return true;
  }
};

/// Empty one-frame movie to back a Stage for the native tests.
std::unique_ptr<reflash::MovieDefinition> emptyMovie() {
  auto movie = std::make_unique<reflash::MovieDefinition>();
  movie->frames.emplace_back();
  movie->frame_count = 1;
  movie->frame_size = swf::Rect{0, 200, 0, 200};
  return movie;
}

/// Pushes an object literal: name/value pairs then NewObject(pair count).
void pushObject(Code& code, AbcBuilder& builder,
                std::initializer_list<std::pair<const char*, std::int32_t>> fields) {
  for (const auto& field : fields) {
    code.op(Op::PushString).u30(builder.addString(field.first)).imm(field.second);
  }
  code.op(Op::NewObject).u30(static_cast<std::uint32_t>(fields.size()));
}

void testBitmapDataNatives() {
  AbcBuilder builder;
  const auto trace_name = builder.qname("trace");
  const auto bitmap_data = builder.qname("BitmapData");
  const auto bitmap_class = builder.qname("Bitmap");
  const auto set_pixel = builder.qname("setPixel");
  const auto set_pixel32 = builder.qname("setPixel32");
  const auto get_pixel32 = builder.qname("getPixel32");
  const auto get_pixel = builder.qname("getPixel");
  const auto fill_rect = builder.qname("fillRect");
  const auto copy_pixels = builder.qname("copyPixels");
  const auto draw = builder.qname("draw");
  const auto dispose = builder.qname("dispose");
  const auto width_prop = builder.qname("width");
  const auto transparent_prop = builder.qname("transparent");
  const auto bitmap_data_prop = builder.qname("bitmapData");
  const auto add_child = builder.qname("addChild");
  const auto root_name = builder.qname("root");

  Code code;
  // var bd = new BitmapData(2, 2, true, 0xFF0000FF);
  code.getLex(bitmap_data)
      .imm(2)
      .imm(2)
      .imm(1)
      .d(builder.addDouble(4278190335.0))
      .op(Op::Construct)
      .u30(4);
  code.op(Op::SetLocal).u30(1);

  code.op(Op::FindPropStrict).u30(trace_name);
  code.op(Op::GetLocal).u30(1).getProp(width_prop);
  code.op(Op::GetLocal).u30(1).getProp(transparent_prop);
  code.callPropVoid(trace_name, 2);

  // bd.setPixel32(1, 0, 0x80FF0000); bd.setPixel(0, 0, 0x0000FF);
  code.op(Op::GetLocal).u30(1).imm(1).imm(0).d(builder.addDouble(-2130771968.0))
      .callPropVoid(set_pixel32, 3);
  code.op(Op::GetLocal).u30(1).imm(0).imm(0).d(builder.addDouble(255.0)).callPropVoid(set_pixel, 3);

  code.op(Op::FindPropStrict).u30(trace_name);
  code.op(Op::GetLocal).u30(1).imm(1).imm(0).callProp(get_pixel32, 2);
  code.op(Op::GetLocal).u30(1).imm(0).imm(0).callProp(get_pixel, 2);
  code.callPropVoid(trace_name, 2);

  // bd.fillRect({x:0, y:1, width:2, height:1}, 0xFF00FF00);
  code.op(Op::GetLocal).u30(1);
  pushObject(code, builder, {{"x", 0}, {"y", 1}, {"width", 2}, {"height", 1}});
  code.d(builder.addDouble(4278255360.0)).callPropVoid(fill_rect, 2);

  code.op(Op::FindPropStrict).u30(trace_name);
  code.op(Op::GetLocal).u30(1).imm(0).imm(1).callProp(get_pixel32, 2);
  code.callPropVoid(trace_name, 1);

  // var copy = new BitmapData(1, 1, true, 0);
  code.getLex(bitmap_data).imm(1).imm(1).imm(1).imm(0).op(Op::Construct).u30(4);
  code.op(Op::SetLocal).u30(2);

  // copy.copyPixels(bd, {x:1,y:0,width:1,height:1}, {x:0,y:0});
  code.op(Op::GetLocal).u30(2).op(Op::GetLocal).u30(1);
  pushObject(code, builder, {{"x", 1}, {"y", 0}, {"width", 1}, {"height", 1}});
  pushObject(code, builder, {{"x", 0}, {"y", 0}});
  code.callPropVoid(copy_pixels, 3);

  code.op(Op::FindPropStrict).u30(trace_name);
  code.op(Op::GetLocal).u30(2).imm(0).imm(0).callProp(get_pixel32, 2);
  code.callPropVoid(trace_name, 1);

  // var bmp = new Bitmap(bd); root.addChild(bmp);
  code.getLex(bitmap_class).op(Op::GetLocal).u30(1).op(Op::Construct).u30(1);
  code.op(Op::SetLocal).u30(3);
  code.getLex(root_name).op(Op::GetLocal).u30(3).callPropVoid(add_child, 1);

  code.op(Op::FindPropStrict).u30(trace_name);
  code.op(Op::GetLocal).u30(3).getProp(bitmap_data_prop).getProp(width_prop);
  code.callPropVoid(trace_name, 1);

  // var scratch = new BitmapData(1, 1, true, 0); scratch.draw(bd);
  code.getLex(bitmap_data).imm(1).imm(1).imm(1).imm(0).op(Op::Construct).u30(4);
  code.op(Op::SetLocal).u30(4);
  code.op(Op::GetLocal).u30(4).op(Op::GetLocal).u30(1).callPropVoid(draw, 1);
  code.op(Op::FindPropStrict).u30(trace_name);
  code.op(Op::GetLocal).u30(4).imm(0).imm(0).callProp(get_pixel32, 2);
  code.callPropVoid(trace_name, 1);
  code.op(Op::ReturnVoid);
  const auto script = builder.addScript({builder.addMethod({0, 16, 6, code.bytes, {}}), {}});

  // Second script: dispose() frees the pixels and zeroes the reported size.
  Code dispose_code;
  dispose_code.getLex(bitmap_data).imm(3).imm(2).imm(0).imm(0).op(Op::Construct).u30(4);
  dispose_code.op(Op::SetLocal).u30(1);
  dispose_code.op(Op::FindPropStrict).u30(trace_name);
  dispose_code.op(Op::GetLocal).u30(1).getProp(width_prop);
  dispose_code.op(Op::GetLocal).u30(1).getProp(transparent_prop);
  dispose_code.callPropVoid(trace_name, 2);
  dispose_code.op(Op::GetLocal).u30(1).callPropVoid(dispose, 0);
  dispose_code.op(Op::FindPropStrict).u30(trace_name);
  dispose_code.op(Op::GetLocal).u30(1).getProp(width_prop);
  dispose_code.callPropVoid(trace_name, 1);
  dispose_code.op(Op::ReturnVoid);
  const auto dispose_script =
      builder.addScript({builder.addMethod({0, 8, 2, dispose_code.bytes, {}}), {}});

  VmHarness harness;
  if (!harness.build(builder.build())) {
    return;
  }
  auto movie = emptyMovie();
  reflash::Stage stage(*movie);
  reflash::avm2::DisplayBridge display(*harness.vm, stage);
  display.install();
  reflash::avm2::BitmapBridge bitmaps(*harness.vm, display, stage);
  bitmaps.install();

  const auto result = harness.vm->runScript(script);
  CHECK(result.ok());
  if (!result.ok()) {
    std::fprintf(stderr, "  script: %s\n", result.message.c_str());
    for (const auto& line : harness.trace) {
      std::fprintf(stderr, "    traced: %s\n", line.c_str());
    }
    return;
  }

  const auto dispose_result = harness.vm->runScript(dispose_script);
  CHECK(dispose_result.ok());
  if (!dispose_result.ok()) {
    std::fprintf(stderr, "  dispose script: %s\n", dispose_result.message.c_str());
  }

  const std::vector<std::string> expected{"2 true", "-2130771968 255", "-16711936",
                                          "-2130771968", "2", "-16776961", "3 false", "0"};
  if (harness.trace != expected) {
    std::fprintf(stderr, "  traces:");
    for (const auto& line : harness.trace) {
      std::fprintf(stderr, " '%s'", line.c_str());
    }
    std::fprintf(stderr, "\n");
    CHECK(false);
  }
  CHECK(bitmaps.bitmapDataCount() == 4);
  CHECK(bitmaps.bitmapCount() == 1);
  CHECK(stage.root().childCount() == 1);
  CHECK(stage.root().childAt(0) != nullptr && stage.root().childAt(0)->isBitmap());

  // The script-created bitmap renders: its two texels land in the top-left.
  reflash::BackendSW backend;
  stage.render(backend);
  CHECK(sameColour(stage.surface().getPixel(0, 0), kBlue));
  const Rgba8 second = stage.surface().getPixel(1, 0);
  const Rgba8 backdrop = stage.surface().getPixel(5, 5);
  // Half-alpha red over the white stage: still red, green and blue pulled down.
  CHECK(near(second.r, backdrop.r, 2));
  CHECK(second.g < backdrop.g - 100 && second.b < backdrop.b - 100);
  stage.releaseTextures(backend);
}

}  // namespace

int main() {
  std::printf("bitmap tests\n");
  testLosslessColormapped();
  testLosslessRgb15();
  testLosslessArgb32();
  testTruncatedLossless();
  testJpeg2Decode();
  testJpegTablesJoin();
  testErroneousJpegHeader();
  testJpegWithAlpha();
  testPngDecode();
  testBitmapFillRepeat();
  testBitmapFillClampTransparent();
  testBitmapFillMissingIsMagenta();
  testBitmapOnTimeline();
  testBitmapDataNatives();
  if (g_failures == 0) {
    std::printf("all bitmap tests passed\n");
    return 0;
  }
  std::printf("%d bitmap test(s) failed\n", g_failures);
  return 1;
}
