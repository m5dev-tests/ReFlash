#include "swf/reader.h"

#include <lzma.h>
#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <string>

#include "swf/stream.h"

namespace swf {
namespace {

std::uint32_t readLe32(const std::uint8_t* bytes) {
  return static_cast<std::uint32_t>(bytes[0]) | (static_cast<std::uint32_t>(bytes[1]) << 8) |
         (static_cast<std::uint32_t>(bytes[2]) << 16) | (static_cast<std::uint32_t>(bytes[3]) << 24);
}

std::optional<std::vector<std::uint8_t>> inflateZlib(std::span<const std::uint8_t> input,
                                                     std::size_t hint, std::string& error) {
  z_stream stream{};
  if (inflateInit(&stream) != Z_OK) {
    error = "zlib initialisation failed";
    return std::nullopt;
  }

  // Never allocate below one byte so the growth step always makes progress.
  std::vector<std::uint8_t> out(std::max<std::size_t>(hint, 64));
  stream.next_in = const_cast<Bytef*>(input.data());
  stream.avail_in = static_cast<uInt>(input.size());

  int status = Z_OK;
  while (status == Z_OK) {
    if (stream.total_out == out.size()) {
      out.resize(out.size() * 2);
    }
    stream.next_out = out.data() + stream.total_out;
    stream.avail_out = static_cast<uInt>(out.size() - stream.total_out);
    status = inflate(&stream, Z_NO_FLUSH);
    if (status == Z_NEED_DICT || status == Z_DATA_ERROR || status == Z_MEM_ERROR) {
      break;
    }
  }

  const auto produced = stream.total_out;
  inflateEnd(&stream);

  if (status != Z_STREAM_END) {
    error = status == Z_BUF_ERROR ? "truncated zlib stream" : "corrupt zlib stream";
    return std::nullopt;
  }
  out.resize(produced);
  return out;
}

std::optional<std::vector<std::uint8_t>> inflateLzma(std::span<const std::uint8_t> input,
                                                    const std::uint8_t (&properties)[5],
                                                    std::size_t expected, std::string& error) {
  lzma_options_lzma options{};
  if (lzma_lzma_preset(&options, 6)) {
    error = "LZMA preset unavailable";
    return std::nullopt;
  }
  options.lc = properties[0] % 9;
  const auto rest = static_cast<std::uint8_t>(properties[0] / 9);
  options.lp = rest % 5;
  options.pb = rest / 5;
  options.dict_size = std::max<std::uint32_t>(readLe32(properties + 1), 4096);

  lzma_filter filters[2] = {
      {LZMA_FILTER_LZMA1, &options},
      {LZMA_VLI_UNKNOWN, nullptr},
  };

  lzma_stream stream = LZMA_STREAM_INIT;
  if (lzma_raw_decoder(&stream, filters) != LZMA_OK) {
    error = "LZMA decoder initialisation failed";
    return std::nullopt;
  }

  std::vector<std::uint8_t> out(expected);
  stream.next_in = input.data();
  stream.avail_in = input.size();
  stream.next_out = out.data();
  stream.avail_out = out.size();

  // SWF LZMA payloads carry no end marker, so filling the expected output is
  // a successful decode; anything less means the stream or FileLength is wrong.
  const lzma_ret status = lzma_code(&stream, LZMA_FINISH);
  const auto produced = out.size() - stream.avail_out;
  const bool output_full = stream.avail_out == 0;
  lzma_end(&stream);

  const bool complete = status == LZMA_STREAM_END || (status == LZMA_OK && output_full);
  if (!complete || produced != expected) {
    error = "LZMA payload does not decode to the declared size";
    return std::nullopt;
  }
  return out;
}

std::optional<std::vector<std::uint8_t>> readWholeFile(const std::filesystem::path& path,
                                                       std::string& error) {
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file) {
    error = "cannot open '" + path.string() + "'";
    return std::nullopt;
  }
  const auto size = file.tellg();
  if (size < 0) {
    error = "cannot determine the size of '" + path.string() + "'";
    return std::nullopt;
  }
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
  file.seekg(0);
  if (!bytes.empty() && !file.read(reinterpret_cast<char*>(bytes.data()), size)) {
    error = "cannot read '" + path.string() + "'";
    return std::nullopt;
  }
  return bytes;
}

}  // namespace

std::string_view compressionName(Compression compression) noexcept {
  switch (compression) {
    case Compression::None:
      return "FWS (uncompressed)";
    case Compression::Zlib:
      return "CWS (zlib)";
    case Compression::Lzma:
      return "ZWS (lzma)";
  }
  return "unknown";
}

std::optional<Reader> Reader::open(std::span<const std::uint8_t> bytes, Diagnostic* diagnostic) {
  const auto report = [diagnostic](std::string message, std::size_t offset) -> std::optional<Reader> {
    if (diagnostic != nullptr) {
      *diagnostic = Diagnostic{std::move(message), offset};
    }
    return std::nullopt;
  };

  if (bytes.size() < 8) {
    return report("file is shorter than the 8-byte SWF header", bytes.size());
  }

  Reader reader;
  Header& header = reader.header_;

  const std::string_view magic{reinterpret_cast<const char*>(bytes.data()), 3};
  if (magic == "FWS") {
    header.compression = Compression::None;
  } else if (magic == "CWS") {
    header.compression = Compression::Zlib;
  } else if (magic == "ZWS") {
    header.compression = Compression::Lzma;
  } else {
    return report("unknown SWF signature (expected FWS, CWS or ZWS)", 0);
  }

  header.version = bytes[3];
  header.declared_file_length = readLe32(bytes.data() + 4);
  if (header.declared_file_length < 8) {
    return report("FileLength is smaller than the SWF header", 4);
  }
  const auto expected_body = static_cast<std::size_t>(header.declared_file_length) - 8;

  std::string error;
  switch (header.compression) {
    case Compression::None: {
      const auto payload = bytes.subspan(8);
      reader.body_.assign(payload.begin(), payload.end());
      break;
    }
    case Compression::Zlib: {
      auto body = inflateZlib(bytes.subspan(8), expected_body, error);
      if (!body) {
        return report(std::move(error), 8);
      }
      reader.body_ = std::move(*body);
      break;
    }
    case Compression::Lzma: {
      if (bytes.size() < 17) {
        return report("ZWS file is shorter than its 17-byte header", bytes.size());
      }
      if (expected_body == 0) {
        return report("ZWS FileLength declares an empty body", 4);
      }
      std::uint8_t properties[5]{};
      std::copy_n(bytes.data() + 12, 5, properties);

      const auto declared_compressed = static_cast<std::size_t>(readLe32(bytes.data() + 8));
      const auto available = bytes.size() - 17;
      // Some writers include the 5 property bytes in CompressedLength, so clamp
      // rather than reject.
      const auto compressed = std::min(declared_compressed, available);
      auto body = inflateLzma(bytes.subspan(17, compressed), properties, expected_body, error);
      if (!body) {
        return report(std::move(error), 17);
      }
      reader.body_ = std::move(*body);
      break;
    }
  }

  header.body_size = static_cast<std::uint32_t>(reader.body_.size());

  BitReader bits{reader.body_};
  const auto frame_size = bits.readRect();
  if (!frame_size) {
    return report("truncated or malformed Stage RECT", 8);
  }
  const auto frame_rate = bits.readAlignedU16();
  const auto frame_count = bits.readAlignedU16();
  if (!frame_rate || !frame_count) {
    return report("truncated frame rate or frame count", 8);
  }

  header.frame_size = *frame_size;
  header.frame_rate = static_cast<float>(*frame_rate) / 256.0f;
  header.frame_count = *frame_count;
  reader.tag_offset_ = bits.bytePosition();

  return reader;
}

std::optional<Reader> Reader::openFile(const std::filesystem::path& path, Diagnostic* diagnostic) {
  std::string error;
  auto bytes = readWholeFile(path, error);
  if (!bytes) {
    if (diagnostic != nullptr) {
      *diagnostic = Diagnostic{std::move(error), 0};
    }
    return std::nullopt;
  }
  return open(std::span<const std::uint8_t>{*bytes}, diagnostic);
}

}  // namespace swf
