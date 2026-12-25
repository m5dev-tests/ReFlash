#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <set>
#include <string>
#include <string_view>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "avm/avm1/action.h"
#include "core/atom.h"
#include "media/audio.h"
#include "core/name.h"
#include "core/scriptobject.h"
#include "render/displaylist.h"
#include "swf/action_types.h"

namespace reflash {

class Stage;

namespace avm1 {

/// The script object that stands for one placed clip (or the stage root).
///
/// It is an ordinary ScriptObject, so dynamic properties behave like any other
/// object's, but clip-specific properties and methods (`_x`, `_alpha`, `play`,
/// `gotoAndPlay`, ...) are answered from the display object itself. That keeps
/// one property table instead of a parallel one.
class ClipObject final : public avm2::ScriptObject {
 public:
  ClipObject(Runtime& runtime, DisplayObject* target);

  DisplayObject* target() const noexcept { return target_; }
  void setTarget(DisplayObject* target) noexcept { target_ = target; }

  bool tryGetProperty(avm2::MethodEnv* env, StringId name, Atom& out) override;
  bool trySetProperty(avm2::MethodEnv* env, StringId name, Atom value) override;

 private:
  Runtime* runtime_{nullptr};
  DisplayObject* target_{nullptr};
};

/// One `setInterval` registration.
struct Interval {
  std::uint32_t id{0};
  Atom callback{Atom::undefined()};
  std::string function_name;
  std::string argument;
  double interval_ms{0.0};
  double elapsed_ms{0.0};
};

/// The ActionScript 1/2 runtime for one movie.
///
/// It owns the script objects for placed clips, the global object, timers and
/// the pending frame-script queue, and it services the interpreter: variable
/// resolution, member access, calls, clip control and variable-bound text
/// fields all funnel through here.
class Runtime : public FrameScriptSink {
 public:
  Runtime(MovieDefinition& movie, Stage& stage);
  ~Runtime();

  Runtime(const Runtime&) = delete;
  Runtime& operator=(const Runtime&) = delete;

  /// Installs the stage place hook: attaches clip actions, runs DoInitAction and
  /// fires onLoad for every newly created object.
  void installHooks();

  /// Advances timers by `delta_ms` and runs the pending frame scripts.
  void advance(double delta_ms);

  /// Runs the DoAction blocks of `frame` for `clip`.
  void runFrameActions(DisplayObject& clip, const swf::TimelineFrame& frame);

  /// FrameScriptSink: runs a clip's DoAction blocks when its playhead enters a
  /// frame, and ticks the enterFrame handlers of its children.
  void onFrameActions(MovieClipObject& clip, const swf::TimelineFrame& frame) override;
  void onEnterFrameTick(MovieClipObject& clip) override;

  /// Fires `onClipEvent(load)`/`initialize` handlers for a freshly placed object.
  void dispatchPlacement(DisplayObject& object, const swf::PlaceObjectTag& place);

  // --- interpreter services ------------------------------------------------

  /// Resolves an unqualified name: scope chain, then `this`, then globals.
  Atom getVariable(std::string_view path, std::span<const Atom> scope, Atom this_value);
  void setVariable(std::string_view path, Atom value, std::span<const Atom> scope,
                   Atom this_value);
  void deleteVariable(std::string_view path, std::span<const Atom> scope, Atom this_value);

  Atom getMember(Atom object, std::string_view name);
  void setMember(Atom object, std::string_view name, Atom value);
  bool deleteMember(Atom object, std::string_view name);

  Atom callFunction(Atom function, Atom this_value, std::span<const Atom> args);

  Atom getGlobal(std::string_view name);
  void setGlobal(std::string_view name, Atom value);

  /// The clip a value refers to: a clip object, or a target path string.
  /// Relative paths resolve from `relative_to` (an empty path is that clip).
  DisplayObject* resolveClip(Atom value, DisplayObject* relative_to = nullptr);

  /// `this` for the block currently running.
  Atom currentThis() const noexcept {
    return this_stack_.empty() ? Atom::undefined() : this_stack_.back();
  }

  /// The clip the running block belongs to (SetTarget walks from here).
  DisplayObject* currentTarget() const noexcept {
    return target_stack_.empty() ? root_ : target_stack_.back();
  }

  /// Runs the DoAction blocks of `frame` (a number or a label) on `target`.
  void callFrameScript(Atom frame, DisplayObject* target);

  /// Clip method (`play`, `gotoAndPlay`, ...) bound to `clip`, or undefined.
  Atom clipMethod(DisplayObject& clip, std::string_view name);

  /// Fires the clip event handlers registered for `event` on `object`.
  void onClipEvent(DisplayObject& object, std::uint32_t event);

  /// Array of the enumerable property names of `value` (for `for..in`).
  Atom makeEnumerator(Atom value);
  void pushTarget(DisplayObject* target) { target_stack_.push_back(target); }
  void popTarget() {
    if (!target_stack_.empty()) {
      target_stack_.pop_back();
    }
  }

  /// Script object for a display object (created on first use).
  Atom clipValue(DisplayObject& object);
  ClipObject* clipObject(DisplayObject& object);

  /// Immediate child of `parent` with this instance name, or nullptr.
  DisplayObject* childClip(DisplayObject& parent, std::string_view name);

  /// Resolves "/a/b", "a.b" or "_root.x" to a display object.
  DisplayObject* resolveTarget(std::string_view path, DisplayObject* relative_to = nullptr);
  /// Full Flash path of `object` ("_level0.a.b").
  std::string targetPath(const DisplayObject& object) const;
  /// Movie time in milliseconds, as AVM1's getTimer() reports it.
  double elapsedMilliseconds() const noexcept { return elapsed_ms_; }

  // --- clip control --------------------------------------------------------

  void play(DisplayObject& clip);
  void stop(DisplayObject& clip);
  void gotoFrame(DisplayObject& clip, std::string_view frame, bool play);
  void gotoFrame(DisplayObject& clip, std::int32_t frame_number, bool play);

  /// Reads a clip property by name; returns false when `name` is not one.
  bool readClipProperty(const DisplayObject& clip, std::string_view name, Atom& out);
  bool writeClipProperty(DisplayObject& clip, std::string_view name, Atom value);

  // --- input ---------------------------------------------------------------

  /// Pointer position in stage pixels (the coordinate space of _x/_y).
  void setMousePosition(double x, double y);
  double mouseX() const noexcept { return mouse_x_; }
  double mouseY() const noexcept { return mouse_y_; }

  /// Pointer transitions. Buttons under the pointer change state and run their
  /// on(press)/on(release)/on(rollOver)/on(rollOut) handlers; clips receive
  /// onMouseDown/onMouseUp/onMouseMove.
  void mouseMove(double x, double y);
  void mouseDown();
  void mouseUp();
  void mouseWheel(int delta);

  /// Key transitions, keyed by AVM1 key codes (e.g. 32 for space).
  void keyDown(int key_code);
  void keyUp(int key_code);
  bool isKeyDown(int key_code) const;
  /// Last key pressed, for Key.getCode().
  int lastKeyCode() const noexcept { return last_key_code_; }

  /// Text input: clicking an edit text focuses it, then hosts feed it text.
  EditTextObject* editTextAt(double x, double y) const;
  void focusEditText(double x, double y);
  void insertText(std::string_view text);
  void backspaceText();
  EditTextObject* focusedEditText() const noexcept { return focused_edit_; }

  /// Stage point expressed in `object`'s own coordinate space.
  Vec2 pointInObjectSpace(const DisplayObject& object, double x, double y) const;

  /// Button under a stage point, or nullptr. Exposed for hosts and tests.
  ButtonObject* buttonAt(double x, double y) const;

  // --- external movies -----------------------------------------------------

  /// Supplies movie bytes for a URL. Hosts override it to add networking; the
  /// default reads local files relative to the parent movie's directory.
  using LoaderFn = std::function<std::optional<std::vector<std::uint8_t>>(std::string_view url)>;
  void setLoader(LoaderFn loader) { loader_ = std::move(loader); }

  /// Directory relative URLs resolve against (defaults to the movie's own).
  void setMovieBase(std::filesystem::path base);
  /// Byte size of the main movie, reported by getBytesTotal/getBytesLoaded.
  void setMovieBytes(std::size_t bytes) { movie_bytes_ = bytes; }
  /// Bytes reported by getBytesLoaded/getBytesTotal for `target`.
  std::size_t clipBytes(const DisplayObject& target) const;
  std::size_t movieBytes() const noexcept { return movie_bytes_; }
  const std::filesystem::path& movieBase() const noexcept { return movie_base_; }

  /// Resolves `url` against the movie base (absolute paths and file:/http:
  /// URLs pass through).
  std::string resolveUrl(std::string_view url) const;

  /// loadMovie: replaces `clip`'s timeline with the movie at `url`. Frame 1 of
  /// the loaded movie is entered (its scripts run) before this returns.
  /// `new_root` marks a level load, whose movie keeps `_root` to itself; a movie
  /// loaded into an ordinary clip shares level 0's `_root` unless the container
  /// sets `lockroot`.
  bool loadMovieInto(DisplayObject& clip, std::string_view url, bool new_root = false);

  /// loadMovieNum: level 0 targets the main timeline, higher levels get a
  /// `_levelN` clip above everything else.
  bool loadMovieIntoLevel(std::string_view url, int level);

  /// unloadMovie / unloadMovieNum.
  void unloadMovie(DisplayObject& clip);
  void unloadMovieLevel(int level);

  /// Creates a MovieClipLoader instance (loadClip/addListener/removeListener).
  Atom makeMovieClipLoader();

  // --- audio ----------------------------------------------------------------

  /// Mixer that receives StartSound tags, button sounds and `Sound` objects.
  /// Without one the runtime stays silent but still parses the tags.
  void setAudioMixer(audio::AudioMixer* mixer) noexcept { mixer_ = mixer; }
  audio::AudioMixer* audioMixer() const noexcept { return mixer_; }

  /// Creates a `new Sound([target])` instance.
  Atom makeSoundObject(Atom target);

  /// Fires `onSoundComplete` on Sound objects whose channel reached its end.
  void processAudio();

  /// StopSounds (0x09) and `stopAllSounds()`.
  void stopAllSounds();

  /// Plays sound character `id` of `clip`'s movie with a SOUNDINFO record.
  /// Returns the mixer channel, or 0 when nothing was started.
  std::uint64_t playSoundCharacter(CharacterId id, DisplayObject* clip,
                                   const swf::SoundInfo& info, float volume = 1.0f,
                                   float pan = 0.0f);

  /// The movie whose timeline `clip` belongs to (loaded movies included).
  const MovieDefinition* movieForClip(const DisplayObject* clip) const;

  /// attachMovie: instantiates the exported symbol `export_name` below
  /// `parent`. The new clip enters frame 1 on the next tick, so the attaching
  /// script can seed its variables first (hoshi1 sets ix/iy after attaching).
  Atom attachMovie(DisplayObject& parent, std::string_view export_name,
                   std::string instance_name, std::int32_t depth);
  /// createEmptyMovieClip: a script-owned clip with an empty timeline.
  Atom createEmptyMovieClip(DisplayObject& parent, std::string name, std::int32_t depth);
  /// duplicateMovieClip: copies `source`'s character, transform and colour into
  /// a new clip called `name` at `depth` under the same parent. Like
  /// attachMovie the copy enters frame 1 on the next tick.
  Atom duplicateMovieClip(DisplayObject& source, std::string name, std::int32_t depth);
  /// getNextHighestDepth: one past the highest depth in use under `clip`.
  std::int32_t getNextHighestDepth(const DisplayObject& clip) const;

  struct DragState {
    MovieClipObject* clip{nullptr};
    /// Grab offset in the clip's parent space; zero when locked to the centre.
    float offset_x{0.0f};
    float offset_y{0.0f};
    bool has_bounds{false};
    swf::Rect bounds{};
  };
  std::optional<DragState> drag_;
  /// swapDepths: moves `clip` to `depth`, swapping with whatever clip already
  /// occupies it. Depths are int32, so large script depths (hoshi1 builds
  /// `_y * 1000 + _x`) neither wrap through 16 bits nor collapse on a clamp.
  void swapDepths(DisplayObject& clip, std::int32_t depth);
  /// removeMovieClip: detaches `clip` from its parent.
  void removeMovieClip(DisplayObject& clip);

  /// startDrag: follows the mouse until stopDrag, optionally locked to the
  /// clip's registration point and clamped to a parent-space rectangle.
  void startDrag(MovieClipObject& clip, bool lock_center, std::optional<swf::Rect> bounds);
  void stopDrag() noexcept { drag_.reset(); }
  /// Applies the current drag once per tick; a no-op without a dragged clip.
  void updateDrag();

  /// Fires `event` on every listener registered with `loader`.
  void fireLoaderEvent(Atom loader, std::string_view event, DisplayObject* target,
                       double loaded, double total, std::string_view error = {});

  /// The clip that is `_root` for `clip`: the nearest loaded-movie root, or the
  /// main timeline.
  DisplayObject* rootFor(const DisplayObject* clip) const;

  /// Hooks the runtime into a freshly constructed stage and runs what the
  /// stage's constructor already entered: clip load events and the first
  /// frame's actions. Call this once, after the Stage exists.
  void startPlayback();

  /// Installs the place/frame hooks on `object` and every clip below it, so
  /// clips created before installHooks() still run their scripts.
  void installHooksOn(DisplayObject& object);
  /// Load events and current-frame actions for a clip that predates the hooks.
  void startTimeline(DisplayObject& object);
  bool started_{false};

  /// Number of movies loaded with loadMovie so far (diagnostics/tests).
  std::size_t loadedMovieCount() const noexcept { return loaded_movies_.size(); }

  // --- persistence ---------------------------------------------------------

  /// Identity of the movie (file path or URL) that keys persistent storage.
  void setMovieIdentity(std::string identity);
  const std::string& movieIdentity() const noexcept { return movie_identity_; }
  /// Hash of the identity used as the shared-object directory name.
  const std::string& sharedObjectHash() const noexcept { return shared_object_hash_; }

  /// `SharedObject.getLocal(name, [localPath])`: loads or creates the object.
  Atom getLocalSharedObject(std::string_view name, std::string_view local_path);

  /// Writes one shared object's `.data` back to disk.
  bool flushSharedObject(std::string_view name);

  /// Writes every shared object this runtime handed out (host shutdown).
  /// Writes every shared object whose data changed; true if any file was written.
  bool flushSharedObjects();

  /// Number of distinct shared objects created so far (diagnostics/tests).
  std::size_t sharedObjectCount() const noexcept { return shared_objects_.size(); }

  // --- timers --------------------------------------------------------------

  std::uint32_t startInterval(Atom callback, std::string function_name, std::string argument,
                              double interval_ms);
  void stopInterval(std::uint32_t id);
  std::size_t intervalCount() const noexcept { return intervals_.size(); }
  /// Number of callback invocations so far (diagnostics/tests).
  std::size_t intervalFires() const noexcept { return interval_fires_; }

  // --- diagnostics ---------------------------------------------------------

  using TraceSink = std::function<void(std::string_view)>;
  void setTraceSink(TraceSink sink) { trace_sink_ = std::move(sink); }
  const std::vector<std::string>& traceLog() const noexcept { return trace_log_; }
  void clearTraceLog() { trace_log_.clear(); }
  void trace(std::string_view line);
  /// Non-fatal problems (bad bytecode, missing clips) in the order they happened.
  const std::vector<std::string>& warnings() const noexcept { return warnings_; }
  void warn(std::string message);

  MovieDefinition& movie() noexcept { return *movie_; }
  Stage& stage() noexcept { return *stage_; }
  MovieClipObject* root() const noexcept { return root_; }

  /// Runs `code` with `clip` as target/`this`, catching interpreter failures.
  Result runScript(DisplayObject& clip, std::span<const std::uint8_t> code);

  /// Updates every variable-bound text field whose variable matches `path`.
  void syncTextFields(std::string_view path, Atom value);

 private:
  void buildGlobals();
  void bindClipActions(DisplayObject& object, const swf::PlaceObjectTag& place);
  /// Drops every reference to a clip that is leaving the display list.
  void forgetObject(DisplayObject& object);
  void fireClipEvent(DisplayObject& object, std::uint32_t event);
  /// Runs a `clip.onPress`-style handler property when the clip defines one.
  void fireClipHandler(DisplayObject& object, std::string_view handler);
  /// Topmost clip under the pointer that has clip actions or mouse handlers.
  DisplayObject* interactiveClipAt(double x, double y);
  bool clipIsInteractive(const DisplayObject& object);
  /// Runs the button handlers whose BUTTONCONDACTION bits match `mask`.
  void runButtonConditions(DisplayObject& button, std::uint16_t mask);
  void runInitActions(DisplayObject& object, const swf::SpriteDefinition& sprite);
  void seedTextFields();

  /// AVM1 `Sound` instance state. Natives capture a shared_ptr to it.
  struct SoundHandle {
    Atom object;
    DisplayObject* target{nullptr};
    const swf::DefineSound* attached{nullptr};
    audio::AudioMixer::SoundPtr decoded;
    std::uint64_t channel{0};
    float volume{1.0f};
    float pan{0.0f};
  };

  /// Resolves a sound character by id or by ExportAssets name.
  const swf::DefineSound* resolveSound(DisplayObject* clip, Atom id) const;
  /// Starts the StartSound tags and stream block that belong to `frame`.
  void playFrameSounds(MovieClipObject& clip, const swf::TimelineFrame& frame);
  /// Feeds stream audio up to one frame past the playhead.
  void pumpStreamAudio(MovieClipObject& clip, std::uint16_t frame_number);
  void playButtonSound(ButtonObject& button, swf::ButtonSoundTrigger trigger);

  MovieDefinition* movie_{nullptr};
  Stage* stage_{nullptr};
  MovieClipObject* root_{nullptr};

  avm2::ScriptObject* globals_{nullptr};
  std::unordered_map<const DisplayObject*, ClipObject*> clip_objects_;
  std::vector<Atom> this_stack_;
  std::vector<DisplayObject*> target_stack_;
  std::unordered_map<const DisplayObject*, std::vector<swf::ClipActionRecord>> clip_actions_;

  double mouse_x_{0.0};
  double mouse_y_{0.0};
  ButtonObject* pressed_button_{nullptr};
  DisplayObject* pressed_clip_{nullptr};
  DisplayObject* hovered_clip_{nullptr};
  EditTextObject* focused_edit_{nullptr};
  ButtonObject* hovered_button_{nullptr};
  std::set<int> keys_down_;
  int last_key_code_{0};
  /// Listeners registered through Key.addListener().
  std::vector<Atom> key_listeners_;
  std::unordered_map<const DisplayObject*, bool> init_ran_;

  struct LoadedMovie {
    std::string identity;
    MovieDefinition definition;
    std::size_t byte_size{0};
  };

  std::vector<std::unique_ptr<LoadedMovie>> loaded_movies_;
  /// Movie that owns each loaded-movie root (the main movie is not stored here).
  std::unordered_map<const DisplayObject*, const MovieDefinition*> clip_movies_;
  /// Byte size of the movie loaded into each clip; getBytesLoaded and
  /// getBytesTotal report bytes, not frames. A load is synchronous and
  /// complete here, so both report the same size.
  std::unordered_map<const DisplayObject*, std::size_t> clip_bytes_;
  std::size_t movie_bytes_{0};

  audio::AudioMixer* mixer_{nullptr};
  std::vector<std::shared_ptr<SoundHandle>> sound_handles_;
  /// Timeline handed to createEmptyMovieClip instances.
  std::vector<swf::TimelineFrame> empty_frames_;
  /// Decoded SoundStreamBlocks, keyed by the frame that carries them.
  /// One decoder per stream: restarting it per block loses the MP3 reservoir.
  std::unique_ptr<audio::StreamDecoder> stream_decoder_;
  const swf::SoundStreamHead* stream_decoder_head_{nullptr};
  /// Next frame whose block the stream decoder still has to consume.
  int next_stream_frame_{0};
  /// Clips that act as a movie root (loadMovie targets), so `_root` inside the
  /// loaded movie resolves to the clip instead of the main timeline.
  /// Clips hosting a movie loaded into them, mapped to whether that container
  /// asked for `lockroot` (which keeps `_root` inside the loaded movie).
  std::unordered_map<const DisplayObject*, bool> movie_roots_;
  /// Listeners registered through MovieClipLoader instances.
  std::unordered_map<const avm2::ScriptObject*, std::vector<Atom>> loader_listeners_;
  LoaderFn loader_;
  std::filesystem::path movie_base_;

  struct SharedObjectEntry {
    std::string name;
    Atom object{Atom::undefined()};
    Atom data{Atom::undefined()};
    /// Text last written to disk, so a periodic flush only touches the file
    /// when the movie actually changed something.
    std::string saved;
  };

  std::vector<SharedObjectEntry> shared_objects_;
  std::string movie_identity_{"anonymous"};
  std::string shared_object_hash_;

  std::vector<Interval> intervals_;
  /// Milliseconds of movie time accumulated by advance(), reported by getTimer.
  double elapsed_ms_{0.0};
  std::uint32_t next_interval_id_{1};
  std::size_t interval_fires_{0};

  TraceSink trace_sink_;
  std::vector<std::string> trace_log_;
  std::vector<std::string> warnings_;
  bool hooks_installed_{false};
};

}  // namespace avm1
}  // namespace reflash
