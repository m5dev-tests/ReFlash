#include "host/sdl_host.h"

#include <SDL.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include "avm/avm1/clip.h"
#include "render/displaylist.h"
#include "swf/reader.h"

namespace reflash::host {

namespace {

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
  if (options_.trace) {
    runtime_->setTraceSink([](std::string_view line) {
      std::fwrite(line.data(), 1, line.size(), stdout);
      std::fputc('\n', stdout);
      std::fflush(stdout);
    });
  }
  runtime_->startPlayback();

  if (!options_.video_driver.empty()) {
    SDL_SetHint(SDL_HINT_VIDEODRIVER, options_.video_driver.c_str());
  }
  if (SDL_Init(SDL_INIT_VIDEO) != 0) {
    return fail(std::string{"SDL_Init failed: "} + SDL_GetError());
  }

  scale_ = options_.scale > 0 ? static_cast<double>(options_.scale) : 1.0;
  window_width_ = options_.window_width.value_or(
      static_cast<int>(static_cast<double>(stage_->width()) * scale_));
  window_height_ = options_.window_height.value_or(
      static_cast<int>(static_cast<double>(stage_->height()) * scale_));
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
  paused_ = options_.paused;
  updateTitle();
  return true;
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
  *stage_x = static_cast<double>(logical_x);
  *stage_y = static_cast<double>(logical_y);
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
}

int SdlHost::run() {
  const double fps = options_.frame_rate > 0.0 ? options_.frame_rate
                                               : std::max(1.0, static_cast<double>(movie_->frame_rate));
  const auto frame_time = std::chrono::duration<double>(1.0 / fps);
  auto next_frame = std::chrono::steady_clock::now();
  auto last_frame = next_frame;

  while (!quit_) {
    SDL_Event event;
    while (SDL_PollEvent(&event) != 0) {
      handleEvent(&event);
    }
    if (quit_) {
      break;
    }

    const auto now = std::chrono::steady_clock::now();
    if (!paused_ || step_once_) {
      const double delta_ms =
          std::chrono::duration<double, std::milli>(now - last_frame).count();
      last_frame = now;
      runtime_->advance(delta_ms);
      step();
      if (options_.max_frames != 0 && frames_advanced_ >= options_.max_frames) {
        quit_ = true;
      }
      if (options_.loop && stage_->root().currentFrame() >= stage_->root().totalFrames()) {
        stage_->root().gotoAndPlay(1);
      }
      updateTitle();
    }
    step_once_ = false;

    present();

    next_frame += std::chrono::duration_cast<std::chrono::steady_clock::duration>(frame_time);
    const auto sleep_until = next_frame;
    if (std::chrono::steady_clock::now() < sleep_until) {
      std::this_thread::sleep_until(sleep_until);
    } else {
      next_frame = std::chrono::steady_clock::now();
    }
  }

  for (const auto& warning : runtime_->warnings()) {
    std::fprintf(stderr, "warning: %s\n", warning.c_str());
  }
  return 0;
}

}  // namespace reflash::host
