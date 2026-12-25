#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#include "render/displaylist.h"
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
    for (std::size_t i = 0; i < shape->fill_styles.size(); ++i) {
      const auto& style = shape->fill_styles[i];
      if (style.type == swf::FillType::Solid) {
        std::printf("        fill %zu solid rgba(%u,%u,%u,%u)\n", i,
                    static_cast<unsigned>(style.color.r), static_cast<unsigned>(style.color.g),
                    static_cast<unsigned>(style.color.b), static_cast<unsigned>(style.color.a));
        continue;
      }
      std::printf("        fill %zu %s spread=%d records=%zu:", i,
                  std::string{swf::fillTypeName(style.type)}.c_str(),
                  static_cast<int>(style.gradient.spread), style.gradient.records.size());
      for (const auto& record : style.gradient.records) {
        std::printf(" %u:rgba(%u,%u,%u,%u)", static_cast<unsigned>(record.ratio),
                    static_cast<unsigned>(record.color.r), static_cast<unsigned>(record.color.g),
                    static_cast<unsigned>(record.color.b), static_cast<unsigned>(record.color.a));
      }
      std::printf("\n");
    }
  }
}

void printTimeline(std::string_view title, const std::vector<swf::TimelineFrame>& frames,
                   const std::vector<std::pair<std::string, std::uint16_t>>& labels) {
  std::printf("\n%s: %zu frames\n", std::string{title}.c_str(), frames.size());
  for (const auto& label : labels) {
    std::printf("  label %-12s frame %u\n", label.first.c_str(), static_cast<unsigned>(label.second));
  }
  for (std::size_t i = 0; i < frames.size(); ++i) {
    const auto& frame = frames[i];
    if (frame.empty()) {
      continue;
    }
    std::printf("  frame %zu\n", i + 1);
    for (const auto& op : frame.ops) {
      switch (op.kind) {
        case swf::ControlOpKind::Place: {
          const auto& place = op.place;
          std::printf("    place depth=%u char=%u", static_cast<unsigned>(place.depth),
                      static_cast<unsigned>(place.character_id));
          if (place.has_matrix) {
            std::printf(" xy=(%.2f,%.2f)", place.matrix.translate_x / 20.0, place.matrix.translate_y / 20.0);
            if (place.matrix.scale_x != 1.0f || place.matrix.scale_y != 1.0f ||
                place.matrix.rotate_skew0 != 0.0f || place.matrix.rotate_skew1 != 0.0f) {
              std::printf(" scale=(%.3f,%.3f) rot=(%.3f,%.3f)", place.matrix.scale_x,
                          place.matrix.scale_y, place.matrix.rotate_skew0,
                          place.matrix.rotate_skew1);
            }
          }
          if (place.has_color_transform) {
            const auto& cx = place.color_transform;
            std::printf(" cxform=(r*%.3f+%.3f g*%.3f+%.3f b*%.3f+%.3f a*%.3f+%.3f)", cx.mul_r,
                        cx.add_r, cx.mul_g, cx.add_g, cx.mul_b, cx.add_b, cx.mul_a, cx.add_a);
          }
          if (place.has_name) {
            std::printf(" name=%s", place.name.c_str());
          }
          if (place.has_move) {
            std::printf(" move");
          }
          if (place.has_clip_actions) {
            std::printf(" clipactions=%zu", place.clip_actions.size());
          }
          std::printf("\n");
          break;
        }
        case swf::ControlOpKind::Remove:
          std::printf("    remove depth=%u\n", static_cast<unsigned>(op.remove.depth));
          break;
        case swf::ControlOpKind::StartSound:
          std::printf("    sound id=%u\n", static_cast<unsigned>(op.start_sound.sound_id));
          break;
      }
    }
    for (const auto& actions : frame.actions) {
      std::printf("    doaction %zu bytes\n", actions.size());
    }
    if (frame.stream_block) {
      std::printf("    streamblock %zu bytes\n", frame.stream_block->data.size());
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2 && argc != 4) {
    std::fprintf(stderr, "usage: swfdump <file.swf> [--sprite <id>]\n");
    return 2;
  }
  int sprite_id = -1;
  bool want_root = false;
  if (argc == 4) {
    if (std::string_view{argv[2]} == "--root") {
      want_root = true;
    } else if (std::string_view{argv[2]} != "--sprite") {
      std::fprintf(stderr, "usage: swfdump <file.swf> [--sprite <id>]\n");
      return 2;
    }
    if (!want_root) {
      sprite_id = std::atoi(argv[3]);
    }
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

  if (sprite_id >= 0 || want_root) {
    swf::Diagnostic movie_diagnostic;
    const auto movie = reflash::buildMovieDefinition(*reader, &movie_diagnostic);
    if (!movie) {
      std::fprintf(stderr, "movie build failed: %s\n", movie_diagnostic.message.c_str());
      return 1;
    }
    if (want_root) {
      printTimeline("root", movie->frames, movie->frame_labels);
    } else {
      const auto* sprite = movie->characters.findSprite(static_cast<std::uint16_t>(sprite_id));
      if (sprite == nullptr) {
        std::printf("sprite %d: not defined\n", sprite_id);
        return 1;
      }
      printTimeline("sprite " + std::to_string(sprite_id), sprite->frames, sprite->frame_labels);
    }
  }
  return 0;
}
