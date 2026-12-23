#pragma once

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "avm/avm1/clip.h"
#include "render/displaylist.h"
#include "render/sw/backend_sw.h"
#include "swf/reader.h"

struct SDL_Window;
struct SDL_Renderer;
struct SDL_Texture;

namespace reflash::host {

/// Options for the interactive player.
struct Options {
  std::filesystem::path movie;
  /// Integer pixel zoom; 0 fits the movie to the window.
  int scale = 1;
  /// Force a window size instead of using the movie's stage size.
  std::optional<int> window_width;
  std::optional<int> window_height;
  /// Playback rate override in frames per second; 0 uses the movie's rate.
  double frame_rate = 0.0;
  /// Loop the main timeline.
  bool loop = true;
  /// Stop after this many frames (0 = run until quit). Used by smoke tests.
  std::size_t max_frames = 0;
  /// Start paused.
  bool paused = false;
  /// Print trace() output to stdout.
  bool trace = true;
  /// SDL video driver override (e.g. "dummy" for headless runs).
  std::string video_driver;
};

/// An SDL2 window that plays a SWF: it owns the movie, the AVM1 runtime and
/// the software renderer, and pumps input into the runtime.
class SdlHost {
 public:
  explicit SdlHost(Options options);
  ~SdlHost();

  SdlHost(const SdlHost&) = delete;
  SdlHost& operator=(const SdlHost&) = delete;

  /// Loads the movie and creates the window. On failure `error` explains why.
  bool open(std::string* error);

  /// Runs the event/playback loop until the user quits or `max_frames` is hit.
  /// Returns a process exit code.
  int run();

  /// Asks the loop to stop after the current frame.
  void requestQuit() { quit_ = true; }

  /// Advances exactly one frame (used by the step key and by tests).
  void step();

  Stage& stage() { return *stage_; }
  avm1::Runtime& runtime() { return *runtime_; }
  const Options& options() const noexcept { return options_; }

  /// Total frames the loop has advanced.
  std::size_t framesAdvanced() const noexcept { return frames_advanced_; }

 private:
  void handleEvent(const void* sdl_event);
  void present();
  void updateTitle();
  bool windowPointToStage(int window_x, int window_y, double* stage_x,
                          double* stage_y) const;

  Options options_;
  std::vector<std::uint8_t> bytes_;
  std::optional<swf::Reader> reader_;
  std::unique_ptr<MovieDefinition> movie_;
  std::unique_ptr<Stage> stage_;
  std::unique_ptr<avm1::Runtime> runtime_;

  SDL_Window* window_{nullptr};
  SDL_Renderer* renderer_{nullptr};
  SDL_Texture* texture_{nullptr};
  int window_width_{0};
  int window_height_{0};
  double scale_{1.0};

  bool quit_{false};
  bool paused_{false};
  bool step_once_{false};
  bool dragging_{false};
  BackendSW backend_;
  std::size_t frames_advanced_{0};
};

}  // namespace reflash::host
