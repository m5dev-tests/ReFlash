#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "avm/avm1/action.h"
#include "core/atom.h"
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

  /// The clip a value refers to, when it is a clip object.
  DisplayObject* resolveClip(Atom value);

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
  void onClipEvent(DisplayObject& object, std::uint16_t event);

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

  // --- clip control --------------------------------------------------------

  void play(DisplayObject& clip);
  void stop(DisplayObject& clip);
  void gotoFrame(DisplayObject& clip, std::string_view frame, bool play);
  void gotoFrame(DisplayObject& clip, std::int32_t frame_number, bool play);

  /// Reads a clip property by name; returns false when `name` is not one.
  bool readClipProperty(const DisplayObject& clip, std::string_view name, Atom& out);
  bool writeClipProperty(DisplayObject& clip, std::string_view name, Atom value);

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
  void fireClipEvent(DisplayObject& object, std::uint16_t event);
  void runInitActions(DisplayObject& object, const swf::SpriteDefinition& sprite);
  void seedTextFields();

  MovieDefinition* movie_{nullptr};
  Stage* stage_{nullptr};
  MovieClipObject* root_{nullptr};

  avm2::ScriptObject* globals_{nullptr};
  std::unordered_map<const DisplayObject*, ClipObject*> clip_objects_;
  std::vector<Atom> this_stack_;
  std::vector<DisplayObject*> target_stack_;
  std::unordered_map<const DisplayObject*, std::vector<swf::ClipActionRecord>> clip_actions_;
  std::unordered_map<const DisplayObject*, bool> init_ran_;

  std::vector<Interval> intervals_;
  std::uint32_t next_interval_id_{1};
  std::size_t interval_fires_{0};

  TraceSink trace_sink_;
  std::vector<std::string> trace_log_;
  std::vector<std::string> warnings_;
  bool hooks_installed_{false};
};

}  // namespace avm1
}  // namespace reflash
