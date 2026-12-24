#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#include "host/sdl_host.h"

namespace {

void printUsage(const char* program) {
  std::printf(
      "ReFlash — a clean-room SWF player\n"
      "\n"
      "usage: %s <movie.swf> [options]\n"
      "\n"
      "options:\n"
      "  --scale N          device pixels per SWF pixel, e.g. 1.5 (default 1)\n"
      "  --size WxH         window size in pixels\n"
      "  --fps N            playback rate override\n"
      "  --frames N         stop after N frames (0 = run until quit)\n"
      "  --no-loop          stop at the end of the main timeline\n"
      "  --paused           start paused\n"
      "  --no-trace         silence trace() output\n"
      "  --headless         run with SDL's dummy video driver\n"
      "  --no-audio         do not open an audio device\n"
      "  --dump-frames DIR  write every frame as DIR/frame_0001.ppm\n"
      "  --record-wav PATH  mix one frame of audio per tick into PATH (16-bit WAV)\n"
      "\n"
      "keys: space pause/resume, right step, esc/q quit\n",
      program);
}

std::optional<int> parseInt(const char* text) {
  char* end = nullptr;
  const long value = std::strtol(text, &end, 10);
  if (end == text || *end != '\0') {
    return std::nullopt;
  }
  return static_cast<int>(value);
}

}  // namespace

int main(int argc, char** argv) {
  reflash::host::Options options;
  bool have_movie = false;

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    const auto next = [&](const char* name) -> const char* {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "%s requires a value\n", name);
        std::exit(2);
      }
      return argv[++i];
    };
    if (arg == "--help" || arg == "-h") {
      printUsage(argv[0]);
      return 0;
    }
    if (arg == "--scale") {
      options.scale = std::strtod(next("--scale"), nullptr);
    } else if (arg == "--size") {
      const std::string size = next("--size");
      const auto x = size.find('x');
      if (x == std::string::npos) {
        std::fprintf(stderr, "--size expects WxH\n");
        return 2;
      }
      options.window_width = parseInt(size.substr(0, x).c_str()).value_or(0);
      options.window_height = parseInt(size.substr(x + 1).c_str()).value_or(0);
    } else if (arg == "--fps") {
      options.frame_rate = std::strtod(next("--fps"), nullptr);
    } else if (arg == "--frames") {
      const int frames = parseInt(next("--frames")).value_or(0);
      options.max_frames = frames > 0 ? static_cast<std::size_t>(frames) : 0;
    } else if (arg == "--no-loop") {
      options.loop = false;
    } else if (arg == "--paused") {
      options.paused = true;
    } else if (arg == "--no-trace") {
      options.trace = false;
    } else if (arg == "--headless") {
      options.video_driver = "dummy";
    } else if (arg == "--no-audio") {
      options.audio = false;
    } else if (arg == "--dump-frames") {
      options.dump_frames = std::filesystem::path{next("--dump-frames")};
    } else if (arg == "--record-wav") {
      options.record_wav = std::filesystem::path{next("--record-wav")};
    } else if (!arg.empty() && arg[0] == '-') {
      std::fprintf(stderr, "unknown option %s\n", arg.c_str());
      printUsage(argv[0]);
      return 2;
    } else {
      options.movie = arg;
      have_movie = true;
    }
  }

  if (!have_movie) {
    printUsage(argv[0]);
    return 2;
  }
  if (!std::filesystem::exists(options.movie)) {
    std::fprintf(stderr, "reflash: no such file: %s\n", options.movie.string().c_str());
    return 1;
  }

  auto host = std::make_unique<reflash::host::SdlHost>(options);
  std::string error;
  if (!host->open(&error)) {
    std::fprintf(stderr, "reflash: %s\n", error.c_str());
    return 1;
  }
  const int status = host->run();
#ifdef __EMSCRIPTEN__
  // The browser main loop unwinds the C stack so main() never returns, which
  // would destroy the host mid-frame; keep it alive on the heap. On desktop the
  // host is destroyed here so the WAV recorder writes its final header.
  host.release();
#endif
  return status;
}
