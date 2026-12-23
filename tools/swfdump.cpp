#include <cstdio>
#include <string>
#include <string_view>

#include "swf/reader.h"
#include "swf/shape.h"
#include "swf/tags.h"
#include "swf/types.h"

namespace {

void printRect(std::string_view label, const swf::Rect& rect) {
  std::printf("  %-14s %d x %d twips (%.2f x %.2f px), x[%d..%d] y[%d..%d]\n", std::string{label}.c_str(),
              rect.width(), rect.height(), static_cast<double>(rect.widthPx()),
              static_cast<double>(rect.heightPx()), rect.xmin, rect.xmax, rect.ymin, rect.ymax);
}

void printShapeSummary(const swf::TagHeader& tag, std::span<const std::uint8_t> payload) {
  swf::Diagnostic diagnostic;
  const auto shape = swf::parseShape(payload, tag.code, &diagnostic);
  if (!shape) {
    std::printf("        shape parse failed at byte %zu: %s\n", diagnostic.offset,
                diagnostic.message.c_str());
    return;
  }
  std::printf("        charId=%u fills=%zu lines=%zu edges=%zu (straight=%zu curved=%zu)\n",
              static_cast<unsigned>(shape->character_id), shape->fill_styles.size(),
              shape->line_styles.size(), shape->edgeCount(), shape->straightEdgeCount(),
              shape->curvedEdgeCount());
  printRect("bounds", shape->bounds);
  if (shape->edge_bounds) {
    printRect("edge bounds", *shape->edge_bounds);
  }
  if (!shape->fill_styles.empty()) {
    std::printf("        fill styles:");
    for (const auto& style : shape->fill_styles) {
      std::printf(" [%s]", std::string{swf::fillTypeName(style.type)}.c_str());
    }
    std::printf("\n");
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::fprintf(stderr, "usage: swfdump <file.swf>\n");
    return 2;
  }

  swf::Diagnostic diagnostic;
  const auto reader = swf::Reader::openFile(argv[1], &diagnostic);
  if (!reader) {
    std::fprintf(stderr, "%s: %s (at byte %zu)\n", argv[1], diagnostic.message.c_str(),
                 diagnostic.offset);
    return 1;
  }

  const auto& header = reader->header();
  std::printf("%s\n", argv[1]);
  std::printf("  compression     %s\n", std::string{swf::compressionName(header.compression)}.c_str());
  std::printf("  version         %u\n", static_cast<unsigned>(header.version));
  std::printf("  file length     %u bytes declared, %u bytes decompressed body\n",
              header.declared_file_length, header.body_size);
  printRect("stage", header.frame_size);
  std::printf("  frame rate      %.2f fps\n", static_cast<double>(header.frame_rate));
  std::printf("  frame count     %u\n", static_cast<unsigned>(header.frame_count));

  const auto tag_stream = reader->tagStream();
  std::printf("  tag stream      %zu bytes\n\n", tag_stream.size());

  swf::TagWalker walker{tag_stream};
  std::size_t index = 0;
  while (const auto tag = walker.next()) {
    std::printf("[%3zu] %-28s %u bytes\n", index, std::string{swf::tagName(tag->code)}.c_str(),
                tag->length);
    if (swf::isDefineShape(tag->code)) {
      printShapeSummary(*tag, walker.payload(*tag));
    }
    ++index;
  }

  if (walker.failed()) {
    const auto& failure = walker.diagnostic();
    std::fprintf(stderr, "\ntag walk failed at offset %zu: %s\n", failure.offset,
                 failure.message.c_str());
    return 1;
  }

  std::printf("\n%zu tags\n", index);
  return 0;
}
