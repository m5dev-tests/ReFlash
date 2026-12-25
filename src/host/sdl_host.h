#pragma once

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "avm/avm1/clip.h"
#include "host/pacing.h"
#include "media/audio.h"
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
  /// Device pixels per SWF pixel; the stage renders at this scale, so 1.5 gives
  /// a 825x600 window for a 550x400 movie with no post-stretch.
  double scale = 1.0;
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
  /// Open an SDL audio device and play the movie's sounds.
  bool audio = true;
  /// Write every rendered frame as frame_0001.ppm ... into this directory.
  std::optional<std::filesystem::path> dump_frames;
  /// Mix exactly one frame's worth of audio per tick into this WAV file, so
  /// the recording stays in sync with the video even when running headless.
  std::optional<std::filesystem::path> record_wav;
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
  /// Returns a process exit code. Under Emscripten this installs the browser
  /// main loop and returns immediately.
  int run();

  /// Runs one loop iteration: pump events, advance the timeline, present.
  /// `run()` calls it in a blocking loop on desktop and from the browser's
  /// requestAnimationFrame callback in Wasm builds.
  void tick();

  /// Asks the loop to stop after the current frame.
  void requestQuit() { quit_ = true; }

  /// Advances exactly one frame (used by the step key and by tests).
  void step();

  /// Mixer fed by the runtime; also the source for WAV recording.
  audio::AudioMixer& mixer() noexcept { return mixer_; }
  /// Interleaved stereo frames pulled from the mixer so far.
  std::size_t audioFramesPulled() const noexcept { return audio_frames_pulled_; }
  /// Frames written by --dump-frames.
  std::size_t framesDumped() const noexcept { return frames_dumped_; }

  Stage& stage() { return *stage_; }
  avm1::Runtime& runtime() { return *runtime_; }
  const Options& options() const noexcept { return options_; }

  /// Total frames the loop has advanced.
  std::size_t framesAdvanced() const noexcept { return frames_advanced_; }

 private:
  void handleEvent(const void* sdl_event);
  void present();
  /// Opens the SDL audio device (skipped when recording or with --no-audio).
  bool openAudio(std::string* error);
  /// Mixes the audio that belongs to the frame just advanced (recording path).
  void pullAudio();
  /// Mixes audio for the device, paced by elapsed wall-clock time.
  void pumpAudio(double delta_ms);
  /// SDL audio callback: the device pulls, so it can never starve or drift.
  static void audioCallback(void* userdata, std::uint8_t* stream, int length);
  /// Writes the current stage surface as a binary PPM.
  bool dumpFrame();
  void closeAudio();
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
  [[maybe_unused]] bool dragging_{false};
  /// Timestamp of the previous tick, for the frame delta handed to the runtime.
  std::chrono::steady_clock::time_point last_frame_{};
  BackendSW backend_;
  std::size_t frames_advanced_{0};
  /// Ticks since the last shared-object flush (see tick()).
  int shared_object_ticks_{0};
  /// Set once the browser's shared-object store has finished loading.
  bool shared_objects_ready_{false};
  /// The movie's first frame waits for that load in the browser build.
  bool pending_start_{false};

  audio::AudioMixer mixer_;
  /// SDL_AudioDeviceID (Uint32); kept opaque so SDL stays out of this header.
  std::uint32_t audio_device_{0};
  std::optional<audio::WavWriter> wav_;
  /// Exact samples per tick; fractional so 24/30 fps stay in sync over time.
  double samples_per_frame_{0.0};
  std::size_t audio_frames_pulled_{0};
  /// Movie frames and audio samples are produced from wall-clock time so the
  /// player runs at the movie's frame rate whatever the host wake-up rate is.
  FrameClock frame_clock_{0.0};
  /// True when SDL pulls audio from audioCallback() instead of the queue API.
  bool audio_pull_{false};
  AudioPump audio_pump_{audio::kSampleRate, audio::kChannels};
  std::vector<float> audio_buffer_;
  std::size_t frames_dumped_{0};
  bool audio_failed_{false};
};

}  // namespace reflash::host
