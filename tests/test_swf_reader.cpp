#include <lzma.h>
#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "swf/reader.h"
#include "swf/shape.h"
#include "swf/stream.h"
#include "swf/tags.h"
#include "swf/types.h"

namespace {

int g_failures = 0;

void check(bool passed, const char* expression, int line) {
  if (!passed) {
    std::fprintf(stderr, "  FAIL (line %d): %s\n", line, expression);
    ++g_failures;
  }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

/// Minimal MSB-first bit writer used to synthesise SWF structures.
class BitWriter {
 public:
  void ub(unsigned count, std::uint32_t value) {
    for (unsigned i = 0; i < count; ++i) {
      if (bit_ % 8 == 0) {
        data_.push_back(0);
      }
      if ((value >> (count - 1 - i)) & 1u) {
        data_.back() |= static_cast<std::uint8_t>(0x80u >> (bit_ % 8));
      }
      ++bit_;
    }
  }

  void sb(unsigned count, std::int32_t value) {
    if (count == 0) {
      return;
    }
    const std::uint32_t mask = count >= 32 ? 0xFFFFFFFFu : ((std::uint32_t{1} << count) - 1);
    ub(count, static_cast<std::uint32_t>(value) & mask);
  }

  void u8(std::uint8_t value) {
    align();
    data_.push_back(value);
    bit_ = data_.size() * 8;
  }

  void u16(std::uint16_t value) {
    u8(static_cast<std::uint8_t>(value & 0xFFu));
    u8(static_cast<std::uint8_t>(value >> 8));
  }

  void u32(std::uint32_t value) {
    u16(static_cast<std::uint16_t>(value & 0xFFFFu));
    u16(static_cast<std::uint16_t>(value >> 16));
  }

  void append(std::span<const std::uint8_t> bytes) {
    align();
    data_.insert(data_.end(), bytes.begin(), bytes.end());
    bit_ = data_.size() * 8;
  }

  void rgba(swf::Rgba color) {
    u8(color.r);
    u8(color.g);
    u8(color.b);
    u8(color.a);
  }

  /// Writes a RECT using the smallest field width all four values fit in.
  void rect(const swf::Rect& rect) {
    const unsigned nbits = std::max({requiredBits(rect.xmin), requiredBits(rect.xmax),
                                     requiredBits(rect.ymin), requiredBits(rect.ymax), 1u});
    ub(5, nbits);
    sb(nbits, rect.xmin);
    sb(nbits, rect.xmax);
    sb(nbits, rect.ymin);
    sb(nbits, rect.ymax);
    align();
  }

  void align() {
    if (bit_ % 8 != 0) {
      bit_ = ((bit_ + 7) / 8) * 8;
    }
  }

  const std::vector<std::uint8_t>& data() const { return data_; }

 private:
  static unsigned requiredBits(std::int32_t value) {
    for (unsigned bits = 1; bits < 32; ++bits) {
      const auto limit = std::int64_t{1} << (bits - 1);
      if (value >= -limit && value <= limit - 1) {
        return bits;
      }
    }
    return 32;
  }

  std::vector<std::uint8_t> data_;
  std::size_t bit_{0};
};

void appendLe32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFu));
}

void appendTag(std::vector<std::uint8_t>& out, swf::TagCode code,
               std::span<const std::uint8_t> payload) {
  const auto id = static_cast<std::uint16_t>(static_cast<std::uint16_t>(code) << 6);
  if (payload.size() < 0x3F) {
    out.push_back(static_cast<std::uint8_t>(id | static_cast<std::uint16_t>(payload.size())));
    out.push_back(static_cast<std::uint8_t>(id >> 8));
  } else {
    out.push_back(static_cast<std::uint8_t>(id | 0x3F));
    out.push_back(static_cast<std::uint8_t>(id >> 8));
    appendLe32(out, static_cast<std::uint32_t>(payload.size()));
  }
  out.insert(out.end(), payload.begin(), payload.end());
}

std::vector<std::uint8_t> buildBody(const swf::Rect& stage, float frame_rate,
                                    std::uint16_t frame_count,
                                    const std::vector<std::uint8_t>& tags) {
  BitWriter writer;
  writer.rect(stage);
  writer.u16(static_cast<std::uint16_t>(std::lround(frame_rate * 256.0f)));
  writer.u16(frame_count);
  writer.append(tags);
  return writer.data();
}

std::vector<std::uint8_t> wrapFws(const std::vector<std::uint8_t>& body, std::uint8_t version) {
  std::vector<std::uint8_t> out{'F', 'W', 'S', version};
  appendLe32(out, static_cast<std::uint32_t>(body.size() + 8));
  out.insert(out.end(), body.begin(), body.end());
  return out;
}

std::vector<std::uint8_t> wrapCws(const std::vector<std::uint8_t>& body, std::uint8_t version) {
  uLongf bound = compressBound(static_cast<uLong>(body.size()));
  std::vector<std::uint8_t> compressed(bound);
  const int status = compress2(compressed.data(), &bound, body.data(),
                               static_cast<uLong>(body.size()), 9);
  CHECK(status == Z_OK);
  compressed.resize(bound);

  std::vector<std::uint8_t> out{'C', 'W', 'S', version};
  appendLe32(out, static_cast<std::uint32_t>(body.size() + 8));
  out.insert(out.end(), compressed.begin(), compressed.end());
  return out;
}

std::vector<std::uint8_t> wrapZws(const std::vector<std::uint8_t>& body, std::uint8_t version) {
  lzma_options_lzma options{};
  CHECK(!lzma_lzma_preset(&options, 6));
  options.lc = 3;
  options.lp = 0;
  options.pb = 2;
  options.dict_size = 1u << 16;

  lzma_filter filters[2] = {
      {LZMA_FILTER_LZMA1, &options},
      {LZMA_VLI_UNKNOWN, nullptr},
  };

  lzma_stream stream = LZMA_STREAM_INIT;
  CHECK(lzma_raw_encoder(&stream, filters) == LZMA_OK);

  std::vector<std::uint8_t> compressed(body.size() + body.size() / 2 + 1024);
  stream.next_in = body.data();
  stream.avail_in = body.size();
  stream.next_out = compressed.data();
  stream.avail_out = compressed.size();
  CHECK(lzma_code(&stream, LZMA_FINISH) == LZMA_STREAM_END);
  compressed.resize(compressed.size() - stream.avail_out);
  lzma_end(&stream);

  std::vector<std::uint8_t> out{'Z', 'W', 'S', version};
  appendLe32(out, static_cast<std::uint32_t>(body.size() + 8));
  appendLe32(out, static_cast<std::uint32_t>(compressed.size()));

  const std::uint8_t properties[5] = {
      static_cast<std::uint8_t>((options.pb * 5 + options.lp) * 9 + options.lc),
      static_cast<std::uint8_t>(options.dict_size & 0xFFu),
      static_cast<std::uint8_t>((options.dict_size >> 8) & 0xFFu),
      static_cast<std::uint8_t>((options.dict_size >> 16) & 0xFFu),
      static_cast<std::uint8_t>((options.dict_size >> 24) & 0xFFu),
  };
  out.insert(out.end(), std::begin(properties), std::end(properties));
  out.insert(out.end(), compressed.begin(), compressed.end());
  return out;
}

/// DefineShape3 with one solid fill, one line style, a straight and a curved edge.
std::vector<std::uint8_t> buildShape3() {
  BitWriter writer;
  writer.u16(7);
  writer.rect(swf::Rect{0, 11000, 0, 8000});

  writer.u8(1);  // FillStyleCount
  writer.u8(static_cast<std::uint8_t>(swf::FillType::Solid));
  writer.rgba(swf::Rgba{0xFF, 0x00, 0x00, 0xFF});

  writer.u8(1);  // LineStyleCount
  writer.u16(20);
  writer.rgba(swf::Rgba{0x00, 0x00, 0xFF, 0xFF});

  writer.ub(4, 1);  // NumFillBits
  writer.ub(4, 1);  // NumLineBits

  // StyleChangeRecord: move to (1000, 500), FillStyle0 = 1, LineStyle = 1.
  writer.ub(1, 0);   // TypeFlag
  writer.ub(1, 0);   // StateNewStyles
  writer.ub(1, 1);   // StateLineStyle
  writer.ub(1, 0);   // StateFillStyle1
  writer.ub(1, 1);   // StateFillStyle0
  writer.ub(1, 1);   // StateMoveTo
  writer.ub(5, 12);  // MoveBits
  writer.sb(12, 1000);
  writer.sb(12, 500);
  writer.ub(1, 1);  // FillStyle0
  writer.ub(1, 1);  // LineStyle

  // Straight edge, general line: (200, -100).
  writer.ub(1, 1);   // TypeFlag
  writer.ub(1, 1);  // StraightFlag
  writer.ub(4, 8);  // NumBits field (nbits - 2, so 10 bits per delta)
  writer.ub(1, 1);  // GeneralLineFlag
  writer.sb(10, 200);
  writer.sb(10, -100);

  // Curved edge: control (50, 25), anchor (-10, 40).
  writer.ub(1, 1);  // TypeFlag
  writer.ub(1, 0);  // StraightFlag
  writer.ub(4, 6);  // NumBits field (8 - 2)
  writer.sb(8, 50);
  writer.sb(8, 25);
  writer.sb(8, -10);
  writer.sb(8, 40);

  writer.ub(1, 0);  // EndShapeRecord
  writer.ub(5, 0);
  writer.align();
  return writer.data();
}

/// DefineShape4 with edge bounds and a LineStyle2 carrying a fill.
std::vector<std::uint8_t> buildShape4() {
  BitWriter writer;
  writer.u16(9);
  writer.rect(swf::Rect{0, 2000, 0, 1000});
  writer.rect(swf::Rect{10, 1990, 10, 990});
  writer.ub(5, 0);  // reserved
  writer.ub(1, 1);  // UsesFillWindingRule
  writer.ub(1, 0);  // UsesNonScalingStrokes
  writer.ub(1, 1);  // UsesScalingStrokes

  writer.u8(1);  // FillStyleCount
  writer.u8(static_cast<std::uint8_t>(swf::FillType::Solid));
  writer.rgba(swf::Rgba{10, 20, 30, 255});

  writer.u8(1);  // LineStyleCount
  writer.u16(40);
  writer.ub(2, 1);  // StartCapStyle = NoCap
  writer.ub(2, 2);  // JoinStyle = Miter
  writer.ub(1, 1);  // HasFillFlag
  writer.ub(1, 0);  // NoHScaleFlag
  writer.ub(1, 0);  // NoVScaleFlag
  writer.ub(1, 1);  // PixelHintingFlag
  writer.ub(5, 0);  // reserved
  writer.ub(1, 0);  // NoClose
  writer.ub(2, 2);  // EndCapStyle = Square
  writer.u16(512);  // MiterLimitFactor = 2.0
  writer.u8(static_cast<std::uint8_t>(swf::FillType::Solid));
  writer.rgba(swf::Rgba{1, 2, 3, 255});

  writer.ub(4, 1);  // NumFillBits
  writer.ub(4, 1);  // NumLineBits

  writer.ub(1, 0);
  writer.ub(1, 0);
  writer.ub(1, 1);
  writer.ub(1, 0);
  writer.ub(1, 1);
  writer.ub(1, 1);
  writer.ub(5, 1);  // MoveBits
  writer.sb(1, 0);
  writer.sb(1, 0);
  writer.ub(1, 1);  // FillStyle0
  writer.ub(1, 1);  // LineStyle

  // Horizontal straight edge, delta x = 100.
  writer.ub(1, 1);
  writer.ub(1, 1);
  writer.ub(4, 6);  // NumBits = 8
  writer.ub(1, 0);  // GeneralLineFlag
  writer.ub(1, 0);  // VertLineFlag
  writer.sb(8, 100);

  writer.ub(1, 0);
  writer.ub(5, 0);
  writer.align();
  return writer.data();
}

// --- Tests -----------------------------------------------------------------

void testByteReader() {
  const std::vector<std::uint8_t> data{0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
  swf::ByteReader reader{data};

  CHECK(reader.size() == 8);
  CHECK(reader.remaining() == 8);
  CHECK(reader.u8() == 0x01);
  CHECK(reader.u16() == 0x0302);
  CHECK(reader.i16() == 0x0504);
  CHECK(reader.remaining() == 3);
  CHECK(reader.u32() == std::nullopt);
  CHECK(reader.remaining() == 3);

  const auto tail = reader.subspan(3);
  CHECK(tail.has_value());
  CHECK(tail->size() == 3);
  CHECK(reader.eof());
  CHECK(reader.u8() == std::nullopt);

  CHECK(reader.seek(3));
  CHECK(!reader.seek(9));
  CHECK(reader.position() == 3);

  const std::vector<std::uint8_t> fixed16_data{0x00, 0x00, 0x80, 0x00};
  swf::ByteReader fixed16_reader{fixed16_data};
  const auto fixed16 = fixed16_reader.fixed16();
  CHECK(fixed16.has_value());
  CHECK(*fixed16 == 128.0f);

  const std::vector<std::uint8_t> fixed8_data{0x80, 0x01};
  swf::ByteReader fixed8_reader{fixed8_data};
  const auto fixed8 = fixed8_reader.fixed8();
  CHECK(fixed8.has_value());
  CHECK(*fixed8 == 1.5f);

  const std::vector<std::uint8_t> text{'a', 'b', '\0', 'c'};
  swf::ByteReader text_reader{text};
  const auto word = text_reader.cstring();
  CHECK(word.has_value());
  CHECK(*word == "ab");
  CHECK(text_reader.u8() == 'c');

  const std::vector<std::uint8_t> unterminated{'x', 'y'};
  swf::ByteReader unterminated_reader{unterminated};
  CHECK(unterminated_reader.cstring() == std::nullopt);
  CHECK(unterminated_reader.position() == 0);
}

void testBitReader() {
  {
    // RECT with negative values must sign-extend.
    BitWriter writer;
    writer.rect(swf::Rect{-20, 40, -60, 0});
    const auto bytes = writer.data();

    swf::BitReader reader{bytes};
    const auto rect = reader.readRect();
    CHECK(rect.has_value());
    CHECK(rect->xmin == -20);
    CHECK(rect->xmax == 40);
    CHECK(rect->ymin == -60);
    CHECK(rect->ymax == 0);
    CHECK(rect->width() == 60);
    CHECK(rect->heightPx() == 3.0f);
  }

  {
    // NBits == 0 is a fully zeroed RECT.
    const std::vector<std::uint8_t> bytes{0x00};
    swf::BitReader reader{bytes};
    const auto rect = reader.readRect();
    CHECK(rect.has_value());
    CHECK(rect->xmin == 0 && rect->xmax == 0 && rect->ymin == 0 && rect->ymax == 0);
  }

  {
    // Hand-written bits: 0b101 0b011 = 5-bit width, then 5-bit signed 3.
    const std::vector<std::uint8_t> bytes{0b10100011};
    swf::BitReader reader{bytes};
    CHECK(reader.readUnsignedBits(3) == 5u);
    CHECK(reader.readSignedBits(5) == 3);
  }

  {
    const std::vector<std::uint8_t> bytes{0xFF};
    swf::BitReader reader{bytes};
    CHECK(reader.readSignedBits(8) == -1);
    CHECK(reader.remainingBits() == 0);
    CHECK(reader.readUnsignedBits(1) == std::nullopt);
    CHECK(reader.readUnsignedBits(33) == std::nullopt);
    CHECK(reader.readUnsignedBits(0) == 0u);
  }

  {
    // alignToByte then little-endian reads.
    const std::vector<std::uint8_t> bytes{0xFF, 0x34, 0x12};
    swf::BitReader reader{bytes};
    CHECK(reader.readUnsignedBits(3) == 7u);
    CHECK(!reader.byteAligned());
    CHECK(reader.readAlignedU16() == 0x1234);
    CHECK(reader.byteAligned());
    CHECK(reader.bytePosition() == 3);
  }
}

void testTagHeaders() {
  std::vector<std::uint8_t> stream;
  const std::vector<std::uint8_t> small{1, 2, 3, 4};
  const std::vector<std::uint8_t> large(70, 0xAB);
  appendTag(stream, swf::TagCode::FileAttributes, small);
  appendTag(stream, swf::TagCode::DefineBinaryData, large);
  appendTag(stream, swf::TagCode::ShowFrame, {});
  appendTag(stream, swf::TagCode::End, {});

  swf::TagWalker walker{stream};
  const auto first = walker.next();
  CHECK(first.has_value());
  CHECK(first->code == swf::TagCode::FileAttributes);
  CHECK(first->length == 4);
  CHECK(first->offset == 0);
  CHECK(first->data_offset == 2);
  CHECK(walker.payload(*first).size() == 4);

  const auto second = walker.next();
  CHECK(second.has_value());
  CHECK(second->code == swf::TagCode::DefineBinaryData);
  CHECK(second->length == 70);
  CHECK(second->data_offset == first->length + 2 + 6);
  CHECK(walker.payload(*second).size() == 70);

  const auto third = walker.next();
  CHECK(third.has_value());
  CHECK(third->code == swf::TagCode::ShowFrame);
  CHECK(third->length == 0);

  const auto end = walker.next();
  CHECK(end.has_value());
  CHECK(end->code == swf::TagCode::End);
  CHECK(walker.finished());
  CHECK(!walker.failed());
  CHECK(walker.next() == std::nullopt);

  swf::Diagnostic diagnostic;
  const auto tags = swf::collectTags(stream, &diagnostic);
  CHECK(tags.has_value());
  CHECK(tags->size() == 4);
  CHECK(swf::tagName(swf::TagCode::DefineShape3) == "DefineShape3");
  CHECK(swf::tagName(static_cast<swf::TagCode>(999)) == "Unknown");
}

void testMalformedBuffers() {
  const std::vector<std::uint8_t> empty;
  CHECK(swf::Reader::open(empty) == std::nullopt);

  const std::vector<std::uint8_t> short_header{'F', 'W', 'S', 9, 0, 0};
  CHECK(swf::Reader::open(short_header) == std::nullopt);

  std::vector<std::uint8_t> bad_magic{'X', 'W', 'S', 9, 8, 0, 0, 0};
  CHECK(swf::Reader::open(bad_magic) == std::nullopt);

  // FileLength smaller than the header itself.
  std::vector<std::uint8_t> zero_length{'F', 'W', 'S', 9, 0, 0, 0, 0};
  CHECK(swf::Reader::open(zero_length) == std::nullopt);

  // Tag payload longer than the remaining bytes.
  std::vector<std::uint8_t> oversized;
  oversized.push_back(static_cast<std::uint8_t>(
      (static_cast<std::uint16_t>(swf::TagCode::DefineBinaryData) << 6) | 0x3F));
  oversized.push_back(static_cast<std::uint8_t>(
      (static_cast<std::uint16_t>(swf::TagCode::DefineBinaryData) << 6) >> 8));
  appendLe32(oversized, 100);
  oversized.insert(oversized.end(), 10, 0x00);

  swf::TagWalker walker{oversized};
  CHECK(walker.next() == std::nullopt);
  CHECK(walker.failed());
  CHECK(!walker.diagnostic().message.empty());

  // A lone trailing byte cannot encode a header.
  const std::vector<std::uint8_t> lone_byte{0x00};
  swf::TagWalker trailing{lone_byte};
  CHECK(trailing.next() == std::nullopt);
  CHECK(trailing.failed());

  // End tag with a payload is malformed.
  const std::vector<std::uint8_t> end_with_payload{0x01, 0x00};
  swf::TagWalker bad_end{end_with_payload};
  CHECK(bad_end.next() == std::nullopt);
  CHECK(bad_end.failed());

  // Truncated zlib payload.
  const auto body = buildBody(swf::Rect{0, 2000, 0, 1000}, 12.0f, 2, {0x00, 0x00});
  auto cws = wrapCws(body, 10);
  cws.resize(cws.size() - 6);
  swf::Diagnostic diagnostic;
  CHECK(swf::Reader::open(cws, &diagnostic) == std::nullopt);
  CHECK(!diagnostic.message.empty());

  // Corrupt zlib bytes inside an intact container.
  auto corrupt = wrapCws(body, 10);
  for (std::size_t i = 10; i < corrupt.size(); ++i) {
    corrupt[i] = 0xFF;
  }
  CHECK(swf::Reader::open(corrupt) == std::nullopt);

  // Truncated LZMA payload: keep the header plus a few bytes of real stream.
  auto zws = wrapZws(body, 13);
  zws.resize(22);
  CHECK(swf::Reader::open(zws) == std::nullopt);

  // ZWS header shorter than 17 bytes.
  std::vector<std::uint8_t> stub_zws{'Z', 'W', 'S', 13, 20, 0, 0, 0, 4, 0, 0, 0};
  CHECK(swf::Reader::open(stub_zws) == std::nullopt);

  // Truncated FWS body: the header parses, the tag stream does not.
  auto fws = wrapFws(body, 10);
  fws.resize(14);
  swf::Diagnostic truncated_diag;
  const auto truncated = swf::Reader::open(fws, &truncated_diag);
  if (truncated) {
    const auto tags = swf::collectTags(truncated->tagStream(), &truncated_diag);
    CHECK(tags == std::nullopt);
  } else {
    CHECK(!truncated_diag.message.empty());
  }

  // Shape payload cut in half must fail, not crash.
  auto shape = buildShape3();
  shape.resize(shape.size() / 3);
  swf::Diagnostic shape_diag;
  CHECK(swf::parseShape(shape, swf::TagCode::DefineShape3, &shape_diag) == std::nullopt);
  CHECK(!shape_diag.message.empty());

  // Non-shape tags are rejected.
  CHECK(swf::parseShape(shape, swf::TagCode::ShowFrame) == std::nullopt);
}

void checkCommonHeader(const swf::Reader& reader, swf::Compression compression) {
  const auto& header = reader.header();
  CHECK(header.compression == compression);
  CHECK(header.version == 10);
  CHECK(header.frame_size == (swf::Rect{0, 11000, 0, 8000}));
  CHECK(header.frame_size.widthPx() == 550.0f);
  CHECK(header.frame_size.heightPx() == 400.0f);
  CHECK(header.frame_rate == 24.0f);
  CHECK(header.frame_count == 3);
  CHECK(header.declared_file_length == header.body_size + 8);
}

void testContainers() {
  std::vector<std::uint8_t> tags;
  const auto shape3 = buildShape3();
  const std::vector<std::uint8_t> background{0x10, 0x20, 0x30};
  const std::vector<std::uint8_t> binary(70, 0x5A);

  appendTag(tags, swf::TagCode::SetBackgroundColor, background);
  appendTag(tags, swf::TagCode::DefineShape3, shape3);
  appendTag(tags, swf::TagCode::DefineBinaryData, binary);
  appendTag(tags, swf::TagCode::ShowFrame, {});
  appendTag(tags, swf::TagCode::End, {});

  const auto body = buildBody(swf::Rect{0, 11000, 0, 8000}, 24.0f, 3, tags);

  struct Case {
    const char* name;
    std::vector<std::uint8_t> bytes;
    swf::Compression compression;
  };
  const std::vector<Case> cases{
      {"FWS", wrapFws(body, 10), swf::Compression::None},
      {"CWS", wrapCws(body, 10), swf::Compression::Zlib},
      {"ZWS", wrapZws(body, 10), swf::Compression::Lzma},
  };

  for (const auto& test : cases) {
    std::printf("  container %s\n", test.name);
    swf::Diagnostic diagnostic;
    const auto reader = swf::Reader::open(test.bytes, &diagnostic);
    CHECK(reader.has_value());
    if (!reader) {
      std::fprintf(stderr, "    %s\n", diagnostic.message.c_str());
      continue;
    }
    checkCommonHeader(*reader, test.compression);

    const auto tags_read = swf::collectTags(reader->tagStream(), &diagnostic);
    CHECK(tags_read.has_value());
    if (!tags_read) {
      continue;
    }
    CHECK(tags_read->size() == 5);
    CHECK((*tags_read)[1].code == swf::TagCode::DefineShape3);
    CHECK((*tags_read)[2].length == 70);

    swf::TagWalker walker{reader->tagStream()};
    const auto shape_tag = [&]() -> std::optional<swf::TagHeader> {
      while (const auto tag = walker.next()) {
        if (tag->code == swf::TagCode::DefineShape3) {
          return tag;
        }
      }
      return std::nullopt;
    }();
    CHECK(shape_tag.has_value());
    if (!shape_tag) {
      continue;
    }
    const auto shape = swf::parseShape(walker.payload(*shape_tag), shape_tag->code, &diagnostic);
    CHECK(shape.has_value());
    if (shape) {
      CHECK(shape->character_id == 7);
      CHECK(shape->fill_styles.size() == 1);
      CHECK(shape->line_styles.size() == 1);
      CHECK(shape->edgeCount() == 2);
    }
  }
}

/// DefineShape3 whose radial-gradient MATRIX ends mid-byte (74 bits). MATRIX
/// records are byte aligned, so the gradient header starts on the next byte.
std::vector<std::uint8_t> buildGradientShape() {
  BitWriter writer;
  writer.u16(11);
  writer.rect(swf::Rect{0, 2000, 0, 2000});

  writer.u8(1);  // FillStyleCount
  writer.u8(static_cast<std::uint8_t>(swf::FillType::RadialGradient));
  writer.ub(1, 1);     // HasScale
  writer.ub(5, 17);    // ScaleBits
  writer.sb(17, 32768);  // 0.5
  writer.sb(17, 32768);  // 0.5
  writer.ub(1, 0);     // HasRotate
  writer.ub(5, 14);    // TranslateBits
  writer.sb(14, 5560);
  writer.sb(14, 992);
  writer.align();      // 6 bits of padding: the reader has to skip them

  writer.ub(2, 0);  // GradientSpread::Pad
  writer.ub(2, 0);  // GradientInterpolation::Rgb
  writer.ub(4, 2);  // GradientRecordCount
  writer.u8(0);
  writer.rgba(swf::Rgba{0x00, 0x00, 0xFF, 0xFF});
  writer.u8(255);
  writer.rgba(swf::Rgba{0xFF, 0xFF, 0xFF, 0xFF});

  writer.u8(0);     // LineStyleCount
  writer.ub(4, 1);  // NumFillBits
  writer.ub(4, 0);  // NumLineBits

  // StyleChangeRecord: move to the origin with FillStyle0 = 1.
  writer.ub(1, 0);   // TypeFlag
  writer.ub(1, 0);   // StateNewStyles
  writer.ub(1, 0);   // StateLineStyle
  writer.ub(1, 0);   // StateFillStyle1
  writer.ub(1, 1);   // StateFillStyle0
  writer.ub(1, 1);   // StateMoveTo
  writer.ub(5, 12);
  writer.sb(12, 0);
  writer.sb(12, 0);
  writer.ub(1, 1);   // FillStyle0

  const auto edge = [&writer](std::int32_t dx, std::int32_t dy) {
    writer.ub(1, 1);   // TypeFlag
    writer.ub(1, 1);   // StraightFlag
    writer.ub(4, 8);   // NumBits field
    writer.ub(1, 1);   // GeneralLineFlag
    writer.sb(10, dx);
    writer.sb(10, dy);
  };
  edge(2000, 0);
  edge(0, 2000);
  edge(-2000, 0);

  writer.ub(1, 0);  // EndShapeRecord
  writer.ub(5, 0);
  writer.align();
  return writer.data();
}

/// DefineMorphShape with one solid morph fill and a square start/end outline.
///
/// The `Offset` field counts from the end of the header to the end shape's bit
/// counts, which is where the start shape's styles begin.
std::vector<std::uint8_t> buildMorphShape() {
  const swf::Rect start{0, 2000, 0, 2000};
  const swf::Rect end{0, 4000, 0, 4000};

  const auto square = [](BitWriter& writer, const swf::Rect& bounds, bool style_change) {
    if (style_change) {
      writer.ub(1, 0);  // TypeFlag
      writer.ub(1, 0);  // StateNewStyles
      writer.ub(1, 0);  // StateLineStyle
      writer.ub(1, 0);  // StateFillStyle1
      writer.ub(1, 1);  // StateFillStyle0
      writer.ub(1, 1);  // StateMoveTo
      writer.ub(5, 12);
      writer.sb(12, bounds.xmin);
      writer.sb(12, bounds.ymin);
      writer.ub(1, 1);  // FillStyle0 = 1
    }
    const auto edge = [&writer](std::int32_t dx, std::int32_t dy) {
      writer.ub(1, 1);   // TypeFlag
      writer.ub(1, 1);   // StraightFlag
      writer.ub(4, 8);   // NumBits field (10 bits per delta)
      writer.ub(1, 1);   // GeneralLineFlag
      writer.sb(10, dx);
      writer.sb(10, dy);
    };
    edge(bounds.width(), 0);
    edge(0, bounds.height());
    edge(-bounds.width(), 0);
    edge(0, -bounds.height());
    writer.ub(1, 0);  // EndShapeRecord
    writer.ub(5, 0);
  };

  BitWriter body;
  body.u8(1);  // FillStyleCount
  body.u8(static_cast<std::uint8_t>(swf::FillType::Solid));
  body.rgba(swf::Rgba{0xFF, 0x00, 0x00, 0xFF});
  body.rgba(swf::Rgba{0x00, 0x00, 0xFF, 0xFF});
  body.u8(0);     // LineStyleCount
  body.ub(4, 1);  // NumFillBits
  body.ub(4, 0);  // NumLineBits
  square(body, start, true);
  body.align();
  const auto start_bytes = body.data();

  BitWriter tail;
  tail.ub(4, 1);  // End NumFillBits
  tail.ub(4, 0);  // End NumLineBits
  square(tail, end, false);
  tail.align();
  const auto end_bytes = tail.data();

  BitWriter writer;
  writer.u16(9);
  writer.rect(start);
  writer.rect(end);
  writer.u32(static_cast<std::uint32_t>(start_bytes.size()));
  writer.append(start_bytes);
  writer.append(end_bytes);
  return writer.data();
}

void testShape3() {
  const auto payload = buildShape3();
  swf::Diagnostic diagnostic;
  const auto shape = swf::parseShape(payload, swf::TagCode::DefineShape3, &diagnostic);
  CHECK(shape.has_value());
  if (!shape) {
    std::fprintf(stderr, "  %s\n", diagnostic.message.c_str());
    return;
  }

  CHECK(shape->version == swf::ShapeVersion::V3);
  CHECK(shape->character_id == 7);
  CHECK(shape->bounds == (swf::Rect{0, 11000, 0, 8000}));
  CHECK(!shape->edge_bounds.has_value());

  CHECK(shape->fill_styles.size() == 1);
  CHECK(shape->fill_styles[0].type == swf::FillType::Solid);
  CHECK(shape->fill_styles[0].color == (swf::Rgba{0xFF, 0x00, 0x00, 0xFF}));

  CHECK(shape->line_styles.size() == 1);
  CHECK(shape->line_styles[0].width == 20);
  CHECK(shape->line_styles[0].color == (swf::Rgba{0x00, 0x00, 0xFF, 0xFF}));
  CHECK(!shape->line_styles[0].is_line_style2);

  CHECK(shape->records.size() == 3);
  CHECK(shape->straightEdgeCount() == 1);
  CHECK(shape->curvedEdgeCount() == 1);

  const auto* change = std::get_if<swf::StyleChangeRecord>(&shape->records[0]);
  CHECK(change != nullptr);
  if (change != nullptr) {
    CHECK(change->has_move_to);
    CHECK(change->move_x == 1000);
    CHECK(change->move_y == 500);
    CHECK(change->has_fill0);
    CHECK(change->fill0 == 1);
    CHECK(change->has_line);
    CHECK(change->line == 1);
    CHECK(!change->new_styles);
  }

  const auto* straight = std::get_if<swf::StraightEdgeRecord>(&shape->records[1]);
  CHECK(straight != nullptr);
  if (straight != nullptr) {
    CHECK(straight->dx == 200);
    CHECK(straight->dy == -100);
  }

  const auto* curved = std::get_if<swf::CurvedEdgeRecord>(&shape->records[2]);
  CHECK(curved != nullptr);
  if (curved != nullptr) {
    CHECK(curved->control_dx == 50);
    CHECK(curved->control_dy == 25);
    CHECK(curved->anchor_dx == -10);
    CHECK(curved->anchor_dy == 40);
  }
}

void testGradientShapeMatrixAlignment() {
  const auto payload = buildGradientShape();
  swf::Diagnostic diagnostic;
  const auto shape = swf::parseShape(payload, swf::TagCode::DefineShape3, &diagnostic);
  CHECK(shape.has_value());
  if (!shape) {
    std::fprintf(stderr, "  %s\n", diagnostic.message.c_str());
    return;
  }

  CHECK(shape->fill_styles.size() == 1);
  const auto& fill = shape->fill_styles[0];
  CHECK(fill.type == swf::FillType::RadialGradient);
  CHECK(fill.gradient_matrix.scale_x == 0.5f);
  CHECK(fill.gradient_matrix.scale_y == 0.5f);
  CHECK(fill.gradient_matrix.translate_x == 5560);
  CHECK(fill.gradient_matrix.translate_y == 992);

  // The gradient header only lines up if the 74-bit matrix was padded.
  CHECK(fill.gradient.records.size() == 2);
  if (fill.gradient.records.size() == 2) {
    CHECK(fill.gradient.records[0].ratio == 0);
    CHECK(fill.gradient.records[0].color == (swf::Rgba{0x00, 0x00, 0xFF, 0xFF}));
    CHECK(fill.gradient.records[1].ratio == 255);
    CHECK(fill.gradient.records[1].color == (swf::Rgba{0xFF, 0xFF, 0xFF, 0xFF}));
  }
  CHECK(shape->line_styles.empty());

  CHECK(shape->records.size() == 4);
  CHECK(shape->straightEdgeCount() == 3);
}

void testMorphShape() {
  const auto payload = buildMorphShape();
  swf::Diagnostic diagnostic;
  const auto morph = swf::parseMorphShape(payload, swf::TagCode::DefineMorphShape, &diagnostic);
  CHECK(morph.has_value());
  if (!morph) {
    std::fprintf(stderr, "  %s\n", diagnostic.message.c_str());
    return;
  }

  CHECK(morph->character_id == 9);
  CHECK(morph->bounds == (swf::Rect{0, 2000, 0, 2000}));
  CHECK(morph->end_bounds == (swf::Rect{0, 4000, 0, 4000}));

  CHECK(morph->start.fill_styles.size() == 1);
  CHECK(morph->start.fill_styles[0].type == swf::FillType::Solid);
  CHECK(morph->start.fill_styles[0].color == (swf::Rgba{0xFF, 0x00, 0x00, 0xFF}));
  CHECK(morph->start.line_styles.empty());

  CHECK(morph->start.records.size() == 5);
  CHECK(morph->start.straightEdgeCount() == 4);
  CHECK(morph->end.records.size() == 4);
  CHECK(morph->end.straightEdgeCount() == 4);
  // The end half inherits the start style arrays.
  CHECK(morph->end.fill_styles.size() == 1);

  const auto mid = swf::interpolateMorph(*morph, 0.5f);
  CHECK(mid.bounds == (swf::Rect{0, 3000, 0, 3000}));
  CHECK(mid.straightEdgeCount() == 4);
}

void testShape4() {
  const auto payload = buildShape4();
  swf::Diagnostic diagnostic;
  const auto shape = swf::parseShape(payload, swf::TagCode::DefineShape4, &diagnostic);
  CHECK(shape.has_value());
  if (!shape) {
    std::fprintf(stderr, "  %s\n", diagnostic.message.c_str());
    return;
  }

  CHECK(shape->version == swf::ShapeVersion::V4);
  CHECK(shape->character_id == 9);
  CHECK(shape->bounds == (swf::Rect{0, 2000, 0, 1000}));
  CHECK(shape->edge_bounds == (swf::Rect{10, 1990, 10, 990}));

  CHECK(shape->fill_styles.size() == 1);
  CHECK(shape->fill_styles[0].color == (swf::Rgba{10, 20, 30, 255}));

  CHECK(shape->line_styles.size() == 1);
  const auto& line = shape->line_styles[0];
  CHECK(line.is_line_style2);
  CHECK(line.width == 40);
  CHECK(line.start_cap == swf::LineCapStyle::NoCap);
  CHECK(line.join == swf::LineJoinStyle::Miter);
  CHECK(line.end_cap == swf::LineCapStyle::Square);
  CHECK(line.miter_limit == 2.0f);
  CHECK(line.pixel_hinting);
  CHECK(line.fill.has_value());
  if (line.fill) {
    CHECK(line.fill->type == swf::FillType::Solid);
    CHECK(line.fill->color == (swf::Rgba{1, 2, 3, 255}));
  }

  CHECK(shape->straightEdgeCount() == 1);
  CHECK(shape->curvedEdgeCount() == 0);
  const auto* straight = std::get_if<swf::StraightEdgeRecord>(&shape->records.back());
  CHECK(straight != nullptr);
  if (straight != nullptr) {
    CHECK(straight->dx == 100);
    CHECK(straight->dy == 0);
  }
}

}  // namespace

int main() {
  std::printf("swf reader tests\n");

  testByteReader();
  testBitReader();
  testTagHeaders();
  testMalformedBuffers();
  testContainers();
  testShape3();
  testShape4();
  testGradientShapeMatrixAlignment();
  testMorphShape();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d check(s) failed\n", g_failures);
    return 1;
  }
  std::printf("all checks passed\n");
  return 0;
}
