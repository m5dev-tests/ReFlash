#include "swf/inflate.h"

#include <algorithm>

#include <zlib.h>

namespace swf {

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

}  // namespace swf
