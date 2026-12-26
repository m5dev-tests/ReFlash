#include "host/sdl_host.h"

#include <SDL.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <system_error>
#include <thread>

#include "avm/avm1/clip.h"
#include "avm/avm1/shared_object.h"
#include "render/displaylist.h"
#include "swf/reader.h"

namespace reflash::host {

namespace {

/// Longest single wake-up the movie clock will believe. A background tab or a
/// debugger pause must not fast-forward the timeline by seconds.
constexpr double kMaxWakeMs = 250.0;

#ifdef __EMSCRIPTEN__
/// Puts the shared-object directory on IndexedDB.
///
/// The browser build has no filesystem that outlives the page: without this the
/// movie starts from a blank slate on every reload, so a stage the player
/// cleared is offered again. IndexedDB is asynchronous, so the load runs after
/// the mount and a movie that asks for its save in the first frame may miss it;
/// the periodic flush below writes it back once the game saves.
void mountSharedObjectStore() {
  const std::string root = avm1::sharedObjectRoot().string();
  EM_ASM({
    try {
      const root = UTF8ToString($0);
      const parts = root.split('/').filter(Boolean);
      let path = "";
      for (const part of parts) {
        path += '/' + part;
        try { FS.mkdir(path); } catch (error) { /* already there */ }
      }
      FS.mount(IDBFS, {}, root);
      FS.syncfs(true, function (error) {
        if (error && typeof console !== 'undefined') {
          console.warn('reflash: shared object load failed', error);
        }
        Module.__reflashSharedObjectsReady = true;
      });
    } catch (error) {
      if (typeof console !== 'undefined') {
        console.warn('reflash: shared object store unavailable', error);
      }
      Module.__reflashSharedObjectsReady = true;
    }
  }, root.c_str());
}

/// True once the IndexedDB load has finished.
///
/// A movie reads its save in its first frame, long before the asynchronous
/// mount returns, so the frame clock waits for it instead of booting the movie
/// against an empty filesystem.
bool sharedObjectStoreReady() {
  return EM_ASM_INT({
    return (typeof Module !== 'undefined' && Module.__reflashSharedObjectsReady) ? 1 : 0;
  }) != 0;
}

void syncSharedObjectStore() {
  EM_ASM({
    try {
      FS.syncfs(false, function (error) {
        if (error && typeof console !== 'undefined') {
          console.warn('reflash: shared object save failed', error);
        }
      });
    } catch (error) { /* store unavailable */ }
  });
}
#endif

/// AVM1 key codes for the keys that are not plain ASCII.
int avm1KeyCode(SDL_Keycode key) {
  switch (key) {
    case SDLK_BACKSPACE:
      return 8;
    case SDLK_TAB:
      return 9;
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
      return 13;
    case SDLK_ESCAPE:
      return 27;
    case SDLK_SPACE:
      return 32;
    case SDLK_LEFT:
      return 37;
    case SDLK_UP:
      return 38;
    case SDLK_RIGHT:
      return 39;
    case SDLK_DOWN:
      return 40;
    case SDLK_INSERT:
      return 45;
    case SDLK_DELETE:
      return 46;
    case SDLK_HOME:
      return 36;
    case SDLK_END:
      return 35;
    case SDLK_PAGEUP:
      return 33;
    case SDLK_PAGEDOWN:
      return 34;
    default:
      break;
  }
  if (key >= SDLK_a && key <= SDLK_z) {
    return static_cast<int>('A' + (key - SDLK_a));
  }
  if (key >= 32 && key <= 126) {
    return static_cast<int>(key);
  }
  return 0;
}

}  // namespace

SdlHost::SdlHost(Options options) : options_(std::move(options)) {}

SdlHost::~SdlHost() {
  closeAudio();
  if (wav_.has_value()) {
    (void)wav_->close();
  }
  if (texture_ != nullptr) {
    SDL_DestroyTexture(texture_);
  }
  if (renderer_ != nullptr) {
    SDL_DestroyRenderer(renderer_);
  }
  if (window_ != nullptr) {
    SDL_DestroyWindow(window_);
  }
  if (SDL_WasInit(SDL_INIT_VIDEO) != 0) {
    SDL_Quit();
  }
}

bool SdlHost::open(std::string* error) {
#ifdef __EMSCRIPTEN__
  // Must happen before the movie's first frame reads its save.
  mountSharedObjectStore();
#endif

  const auto fail = [error](const std::string& message) {
    if (error != nullptr) {
      *error = message;
    }
    return false;
  };

  std::FILE* input = std::fopen(options_.movie.string().c_str(), "rb");
  if (input == nullptr) {
    return fail("cannot open '" + options_.movie.string() + "'");
  }
  bytes_.clear();
  std::uint8_t buffer[64 * 1024];
  while (const std::size_t read = std::fread(buffer, 1, sizeof(buffer), input)) {
    bytes_.insert(bytes_.end(), buffer, buffer + read);
  }
  std::fclose(input);

  swf::Diagnostic diagnostic;
  reader_ = swf::Reader::open(bytes_, &diagnostic);
  if (!reader_) {
    return fail("not a SWF: " + diagnostic.message);
  }
  auto definition = buildMovieDefinition(*reader_, &diagnostic);
  if (!definition || definition->frames.empty()) {
    return fail("unsupported movie: " + diagnostic.message);
  }
  movie_ = std::make_unique<MovieDefinition>(std::move(*definition));

  stage_ = std::make_unique<Stage>(*movie_);
  runtime_ = std::make_unique<avm1::Runtime>(*movie_, *stage_);
  runtime_->setMovieIdentity(options_.movie.string());
  // Relative loadMovie/loadVariables paths resolve against the movie's folder.
  runtime_->setMovieBase(options_.movie.parent_path());
  runtime_->setMovieBytes(bytes_.size());
  runtime_->setAudioMixer(&mixer_);
  if (options_.trace) {
    runtime_->setTraceSink([](std::string_view line) {
      std::fwrite(line.data(), 1, line.size(), stdout);
      std::fputc('\n', stdout);
      std::fflush(stdout);
    });
  }
  // The browser's save is loaded asynchronously; the first frame must not run
  // before it lands, so startPlayback() waits for tick()'s readiness gate.
  pending_start_ = true;

  if (!options_.video_driver.empty()) {
    SDL_SetHint(SDL_HINT_VIDEODRIVER, options_.video_driver.c_str());
  }
  // Resizing the window keeps aspect ratio, so smooth scaling beats blocky.
  // Nearest-neighbour keeps the logical-size blit pixel exact. The WebAssembly
  // canvas backs a device-pixel-ratio integer multiple of the stage, and linear
  // filtering over that upscale softens one-pixel strokes and glyph edges.
  SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
  // Deliver the click that focuses the window too; without a window manager the
  // first click on an unfocused window is otherwise swallowed by SDL.
  SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
  if (SDL_Init(SDL_INIT_VIDEO) != 0) {
    return fail(std::string{"SDL_Init failed: "} + SDL_GetError());
  }
  // Audio is optional: a machine without a sound card still renders frames.
  if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
    std::fprintf(stderr, "audio unavailable: %s\n", SDL_GetError());
  }

  scale_ = options_.scale > 0.0 ? options_.scale : 1.0;
  stage_->setPixelScale(static_cast<float>(scale_));
  window_width_ = options_.window_width.value_or(
      static_cast<int>(std::lround(static_cast<double>(stage_->width()))));
  window_height_ = options_.window_height.value_or(
      static_cast<int>(std::lround(static_cast<double>(stage_->height()))));
  window_ = SDL_CreateWindow("ReFlash", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                             window_width_, window_height_,
                             SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
  if (window_ == nullptr) {
    return fail(std::string{"SDL_CreateWindow failed: "} + SDL_GetError());
  }
  renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_ACCELERATED);
  if (renderer_ == nullptr) {
    renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_SOFTWARE);
  }
  if (renderer_ == nullptr) {
    return fail(std::string{"SDL_CreateRenderer failed: "} + SDL_GetError());
  }
  SDL_RenderSetLogicalSize(renderer_, stage_->width(), stage_->height());
  texture_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING,
                               stage_->width(), stage_->height());
  if (texture_ == nullptr) {
    return fail(std::string{"SDL_CreateTexture failed: "} + SDL_GetError());
  }
  SDL_SetTextureBlendMode(texture_, SDL_BLENDMODE_NONE);
  SDL_StartTextInput();

  const double fps = options_.frame_rate > 0.0
                         ? options_.frame_rate
                         : std::max(1.0, static_cast<double>(movie_->frame_rate));
  samples_per_frame_ = static_cast<double>(audio::kSampleRate) / fps;
  frame_clock_ = FrameClock(fps);

  if (options_.record_wav.has_value()) {
    // Recording pulls the audio itself, frame by frame, so the device stays
    // closed: that keeps the file exactly in sync with the dumped frames.
    std::error_code ec;
    const auto parent = options_.record_wav->parent_path();
    if (!parent.empty()) {
      std::filesystem::create_directories(parent, ec);
    }
    wav_.emplace();
    if (!wav_->open(options_.record_wav->string())) {
      return fail("cannot write '" + options_.record_wav->string() + "'");
    }
  } else {
    std::string audio_error;
    if (!openAudio(&audio_error)) {
      audio_failed_ = true;
      // Silent playback is otherwise impossible to diagnose from the page.
      std::fprintf(stderr, "audio disabled: %s\n", audio_error.c_str());
    }
  }

  if (options_.dump_frames.has_value()) {
    std::error_code ec;
    std::filesystem::create_directories(*options_.dump_frames, ec);
    if (!std::filesystem::is_directory(*options_.dump_frames)) {
      return fail("cannot create '" + options_.dump_frames->string() + "'");
    }
  }

  paused_ = options_.paused;
  updateTitle();
  return true;
}

bool SdlHost::openAudio(std::string* error) {
  if (!options_.audio || options_.record_wav.has_value()) {
    return true;
  }
  SDL_AudioSpec want{};
  SDL_AudioSpec have{};
  want.freq = audio::kSampleRate;
  want.format = AUDIO_F32SYS;
  want.channels = audio::kChannels;
#if defined(__EMSCRIPTEN__)
  // The browser's ScriptProcessor pulls: SDL asks for exactly the block it is
  // about to play, so the mix can never run ahead of or behind the device.
  want.samples = 1024;
  want.callback = &SdlHost::audioCallback;
  want.userdata = this;
  audio_pull_ = true;
#else
  want.samples = 1024;
  want.callback = nullptr;  // queue API: the host pushes one frame at a time
#endif
  audio_device_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
  if (audio_device_ == 0) {
    if (error != nullptr) {
      *error = std::string{"SDL_OpenAudioDevice failed: "} + SDL_GetError();
    }
    return false;
  }
  if (have.format != AUDIO_F32SYS || have.channels != audio::kChannels ||
      have.freq != audio::kSampleRate) {
    // Rather than resample by hand, play silence than out-of-sync audio.
    SDL_CloseAudioDevice(audio_device_);
    audio_device_ = 0;
    if (error != nullptr) {
      *error = "audio device does not support 44.1 kHz float stereo";
    }
    return false;
  }
  SDL_PauseAudioDevice(audio_device_, 0);
  return true;
}

void SdlHost::closeAudio() {
  if (audio_device_ != 0) {
    SDL_CloseAudioDevice(audio_device_);
    audio_device_ = 0;
  }
}

void SdlHost::updateTitle() {
  if (window_ == nullptr) {
    return;
  }
  const std::string title = "ReFlash — " + options_.movie.filename().string() +
                            (paused_ ? " [paused]" : "") + " — frame " +
                            std::to_string(stage_->root().currentFrame()) + "/" +
                            std::to_string(stage_->root().totalFrames());
  SDL_SetWindowTitle(window_, title.c_str());
}

bool SdlHost::windowPointToStage(int window_x, int window_y, double* stage_x,
                                 double* stage_y) const {
  if (stage_->width() <= 0 || stage_->height() <= 0) {
    return false;
  }
  // SDL_RenderSetLogicalSize already maps the window onto the movie's pixels.
  float logical_x = 0.0f;
  float logical_y = 0.0f;
  SDL_RenderWindowToLogical(renderer_, window_x, window_y, &logical_x, &logical_y);
  // Logical pixels are device pixels here; the stage draws at scale_.
  *stage_x = static_cast<double>(logical_x) / scale_;
  *stage_y = static_cast<double>(logical_y) / scale_;
  return true;
}

void SdlHost::handleEvent(const void* sdl_event) {
  const auto& event = *static_cast<const SDL_Event*>(sdl_event);
  double x = 0.0;
  double y = 0.0;
  switch (event.type) {
    case SDL_QUIT:
      quit_ = true;
      break;
    case SDL_WINDOWEVENT:
      if (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
        window_width_ = event.window.data1;
        window_height_ = event.window.data2;
      }
      break;
    case SDL_MOUSEMOTION:
      if (windowPointToStage(event.motion.x, event.motion.y, &x, &y)) {
        runtime_->mouseMove(x, y);
      }
      break;
    case SDL_MOUSEBUTTONDOWN:
      if (event.button.button == SDL_BUTTON_LEFT &&
          windowPointToStage(event.button.x, event.button.y, &x, &y)) {
        runtime_->setMousePosition(x, y);
        runtime_->focusEditText(x, y);
        runtime_->mouseDown();
      }
      break;
    case SDL_MOUSEBUTTONUP:
      if (event.button.button == SDL_BUTTON_LEFT &&
          windowPointToStage(event.button.x, event.button.y, &x, &y)) {
        runtime_->setMousePosition(x, y);
        runtime_->mouseUp();
      }
      break;
    case SDL_MOUSEWHEEL:
      runtime_->mouseWheel(event.wheel.y);
      break;
    case SDL_TEXTINPUT:
      runtime_->insertText(event.text.text);
      break;
    case SDL_KEYDOWN: {
      const SDL_Keycode key = event.key.keysym.sym;
      if (key == SDLK_ESCAPE || key == SDLK_q) {
        quit_ = true;
        break;
      }
      if (key == SDLK_SPACE) {
        paused_ = !paused_;
        updateTitle();
        break;
      }
      if (key == SDLK_RIGHT) {
        step_once_ = true;
        paused_ = true;
        updateTitle();
        break;
      }
      if (key == SDLK_BACKSPACE) {
        runtime_->backspaceText();
      }
      const int code = avm1KeyCode(key);
      if (code != 0 && !event.key.repeat) {
        runtime_->keyDown(code);
      }
      break;
    }
    case SDL_KEYUP: {
      const int code = avm1KeyCode(event.key.keysym.sym);
      if (code != 0) {
        runtime_->keyUp(code);
      }
      break;
    }
    default:
      break;
  }
}

void SdlHost::present() {
  stage_->render(backend_);
  const Surface& surface = stage_->surface();
  SDL_UpdateTexture(texture_, nullptr, surface.data(),
                    static_cast<int>(surface.stride() * sizeof(std::uint32_t)));
  SDL_RenderClear(renderer_);
  SDL_RenderCopy(renderer_, texture_, nullptr, nullptr);
  SDL_RenderPresent(renderer_);
}

void SdlHost::step() {
  stage_->advanceFrame();
  ++frames_advanced_;
  if (wav_.has_value()) {
    pullAudio();
  }
  runtime_->processAudio();
  if (options_.dump_frames.has_value()) {
    (void)dumpFrame();
  }
}

void SdlHost::pullAudio() {
  if (samples_per_frame_ <= 0.0) {
    return;
  }
  // Round the running total instead of each step, so 24 fps does not drift.
  const auto target = static_cast<std::size_t>(
      std::llround(static_cast<double>(frames_advanced_) * samples_per_frame_));
  if (target <= audio_frames_pulled_) {
    return;
  }
  const std::size_t frames = target - audio_frames_pulled_;
  audio_buffer_.resize(frames * audio::kChannels);
  mixer_.mix(audio_buffer_.data(), frames);
  audio_frames_pulled_ = target;

  if (wav_.has_value()) {
    (void)wav_->append(audio_buffer_.data(), frames);
  }
  if (audio_device_ != 0) {
    SDL_QueueAudio(audio_device_, audio_buffer_.data(),
                   static_cast<Uint32>(audio_buffer_.size() * sizeof(float)));
  }
}

void SdlHost::audioCallback(void* userdata, std::uint8_t* stream, int length) {
  auto* self = static_cast<SdlHost*>(userdata);
  const auto frames = static_cast<std::size_t>(length) / (sizeof(float) * audio::kChannels);
  self->mixer_.mix(reinterpret_cast<float*>(stream), frames);
}

void SdlHost::pumpAudio(double delta_ms) {
  if (audio_device_ == 0 || audio_pull_) {
    return;
  }
  if (samples_per_frame_ <= 0.0) {
    return;
  }
  const auto frame_bytes = static_cast<Uint32>(sizeof(float) * audio::kChannels);
  for (int guard = 0; guard < 8; ++guard) {
    const auto queued = static_cast<std::size_t>(SDL_GetQueuedAudioSize(audio_device_)) / frame_bytes;
    const auto frames = audio_pump_.want(delta_ms, queued);
    if (frames == 0) {
      return;
    }
    audio_buffer_.resize(frames * audio::kChannels);
    mixer_.mix(audio_buffer_.data(), frames);
    SDL_QueueAudio(audio_device_, audio_buffer_.data(),
                   static_cast<Uint32>(audio_buffer_.size() * sizeof(float)));
    // Only the first block of a wake-up is due to this wake-up's time.
    delta_ms = 0.0;
  }
}

bool SdlHost::dumpFrame() {
  stage_->render(backend_);
  const Surface& surface = stage_->surface();
  const auto width = surface.width();
  const auto height = surface.height();
  if (width <= 0 || height <= 0) {
    return false;
  }
  char name[32];
  std::snprintf(name, sizeof(name), "frame_%04zu.ppm", frames_dumped_ + 1);
  const auto path = *options_.dump_frames / name;
  std::FILE* file = std::fopen(path.string().c_str(), "wb");
  if (file == nullptr) {
    return false;
  }
  std::fprintf(file, "P6\n%d %d\n255\n", width, height);
  std::vector<std::uint8_t> row(static_cast<std::size_t>(width) * 3);
  const auto* pixels = surface.data();
  const auto stride = surface.stride();
  bool ok = true;
  for (int y = 0; y < height && ok; ++y) {
    const auto* line = pixels + static_cast<std::size_t>(y) * stride;
    for (int x = 0; x < width; ++x) {
      const std::uint32_t pixel = line[x];
      // The surface is premultiplied 0xAABBGGRR; PPM wants straight RGB.
      const auto alpha = static_cast<std::uint32_t>((pixel >> 24) & 0xFFu);
      const auto red = (pixel >> 0) & 0xFFu;
      const auto green = (pixel >> 8) & 0xFFu;
      const auto blue = (pixel >> 16) & 0xFFu;
      const auto unpremultiply = [alpha](std::uint32_t value) {
        if (alpha == 0) {
          return std::uint32_t{0};
        }
        return std::min<std::uint32_t>(255u, value * 255u / alpha);
      };
      row[static_cast<std::size_t>(x) * 3] = static_cast<std::uint8_t>(unpremultiply(red));
      row[static_cast<std::size_t>(x) * 3 + 1] = static_cast<std::uint8_t>(unpremultiply(green));
      row[static_cast<std::size_t>(x) * 3 + 2] = static_cast<std::uint8_t>(unpremultiply(blue));
    }
    ok = std::fwrite(row.data(), 1, row.size(), file) == row.size();
  }
  ok = (std::fclose(file) == 0) && ok;
  if (ok) {
    ++frames_dumped_;
  }
  return ok;
}

void SdlHost::tick() {
#ifdef __EMSCRIPTEN__
  // The movie reads its save in its first frame, before IndexedDB finishes
  // loading; hold the clock until the store is in place.
  if (!shared_objects_ready_) {
    shared_objects_ready_ = sharedObjectStoreReady();
    if (!shared_objects_ready_) {
      return;
    }
  }
#endif

  if (pending_start_) {
    pending_start_ = false;
    runtime_->startPlayback();
  }

  SDL_Event event;
  while (SDL_PollEvent(&event) != 0) {
    handleEvent(&event);
  }
  if (quit_) {
    return;
  }

  const auto now = std::chrono::steady_clock::now();
  if (!paused_ || step_once_) {
    double delta_ms =
        std::chrono::duration<double, std::milli>(now - last_frame_).count();
    last_frame_ = now;
    // A wake-up can be arbitrarily late (background tab, GC pause, a slow
    // first frame); never hand the runtime more than that in one go.
    if (!(delta_ms > 0.0)) {
      delta_ms = 0.0;
    }
    delta_ms = std::min(delta_ms, kMaxWakeMs);
    runtime_->advance(delta_ms);
    // The movie runs at its own frame rate, not at the host's wake-up rate.
    const int steps = step_once_ ? std::max(1, frame_clock_.steps(delta_ms))
                                 : frame_clock_.steps(delta_ms);
    for (int i = 0; i < steps; ++i) {
      step();
      if (options_.max_frames != 0 && frames_advanced_ >= options_.max_frames) {
        quit_ = true;
        break;
      }
      if (options_.loop && stage_->root().currentFrame() >= stage_->root().totalFrames()) {
        stage_->root().gotoAndPlay(1);
      }
    }
    pumpAudio(delta_ms);
    if (steps > 0) {
      updateTitle();
    }
  }
  step_once_ = false;

  present();

  // A movie may only save when a stage is cleared, and the browser has no
  // process exit to flush at, so the host writes changed shared objects itself.
  if (++shared_object_ticks_ >= 30) {
    shared_object_ticks_ = 0;
    if (runtime_ != nullptr && runtime_->flushSharedObjects()) {
#ifdef __EMSCRIPTEN__
      syncSharedObjectStore();
#endif
    }
  }

#ifdef __EMSCRIPTEN__
  // web/index.html shows this counter so the page can tell a stalled timeline
  // from a movie that is simply stopped on a still frame.
  if (frames_advanced_ % 10 == 0) {
    EM_ASM({
      if (typeof window !== 'undefined' && typeof window.reflashProgress === 'function') {
        window.reflashProgress($0, $1);
      }
    }, static_cast<int>(frames_advanced_), static_cast<int>(stage_->root().currentFrame()));
  }
#endif
}

int SdlHost::run() {
  const double fps = options_.frame_rate > 0.0 ? options_.frame_rate
                                               : std::max(1.0, static_cast<double>(movie_->frame_rate));
  [[maybe_unused]] const auto frame_time = std::chrono::duration<double>(1.0 / fps);
  last_frame_ = std::chrono::steady_clock::now();
  [[maybe_unused]] auto next_frame = last_frame_;

#ifdef __EMSCRIPTEN__
  // The browser owns the frame clock: requestAnimationFrame drives tick() and
  // a blocking loop would freeze the page. `simulate_infinite_loop` unwinds the
  // stack so main() never returns and the runtime stays alive.
  emscripten_set_main_loop_arg(
      [](void* self) {
        auto* host = static_cast<SdlHost*>(self);
        if (host->quit_) {
          emscripten_cancel_main_loop();
          return;
        }
        host->tick();
      },
      this, 0, 1);
#else
  while (!quit_) {
    tick();
    if (quit_) {
      break;
    }
    next_frame += std::chrono::duration_cast<std::chrono::steady_clock::duration>(frame_time);
    const auto sleep_until = next_frame;
    if (std::chrono::steady_clock::now() < sleep_until) {
      std::this_thread::sleep_until(sleep_until);
    } else {
      next_frame = std::chrono::steady_clock::now();
    }
  }
#endif

  for (const auto& warning : runtime_->warnings()) {
    std::fprintf(stderr, "warning: %s\n", warning.c_str());
  }
  return 0;
}

}  // namespace reflash::host
