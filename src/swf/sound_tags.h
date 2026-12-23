#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "swf/stream.h"
#include "swf/tags.h"
#include "swf/types.h"

namespace swf {

/// SoundFormat nibble of DefineSound, SOUNDINFO-bearing tags and SoundStreamHead.
enum class SoundFormat : std::uint8_t {
  PcmBigEndian = 0,
  Adpcm = 1,
  Mp3 = 2,
  PcmLittleEndian = 3,
  Nellymoser16 = 4,
  Nellymoser8 = 5,
  Nellymoser = 6,
  Speex = 11,
};

/// SWF's 2-bit SoundRate field. MP3 always reports 44100 through this field,
/// the real rate lives in the MPEG frame header.
constexpr std::uint32_t kSoundRates[4] = {5512, 11025, 22050, 44100};

/// One point of a SOUNDINFO volume envelope.
struct SoundEnvelopePoint {
  std::uint32_t sample_position{0};
  std::uint16_t left{0};
  std::uint16_t right{0};
};

/// SOUNDINFO: how StartSound and DefineButtonSound play a sound.
struct SoundInfo {
  bool sync_stop{false};
  bool sync_no_multiple{false};
  std::uint32_t in_point{0};   ///< start offset in 44.1 kHz samples
  std::uint32_t out_point{0};  ///< end offset in 44.1 kHz samples
  std::uint16_t loop_count{1};
  std::vector<SoundEnvelopePoint> envelope;

  bool has_in_point{false};
  bool has_out_point{false};
};

/// DefineSound (tag 14): one sound character.
struct DefineSound {
  std::uint16_t sound_id{0};
  SoundFormat format{SoundFormat::PcmBigEndian};
  std::uint32_t sample_rate{5512};
  bool is_16_bit{false};
  bool is_stereo{false};
  std::uint32_t sample_count{0};
  std::vector<std::uint8_t> data;

  std::uint8_t channels() const noexcept { return is_stereo ? 2 : 1; }
  std::uint8_t bitsPerSample() const noexcept { return is_16_bit ? 16 : 8; }
};

/// StartSound (tag 15).
struct StartSoundTag {
  std::uint16_t sound_id{0};
  SoundInfo info;
};

/// StartSound2 (tag 89): addresses the sound by its AS3 class name.
struct StartSound2Tag {
  std::string class_name;
  SoundInfo info;
};

/// Which button transition a DefineButtonSound entry belongs to.
enum class ButtonSoundTrigger : std::uint8_t {
  UpToOver = 0,
  OverToDown = 1,
  DownToOver = 2,
  OverToUp = 3,
};

/// DefineButtonSound (tag 17).
struct ButtonSoundTag {
  std::uint16_t button_id{0};
  std::optional<StartSoundTag> up_to_over;
  std::optional<StartSoundTag> over_to_down;
  std::optional<StartSoundTag> down_to_over;
  std::optional<StartSoundTag> over_to_up;

  const std::optional<StartSoundTag>& trigger(ButtonSoundTrigger which) const;
};

/// SoundStreamHead (tag 18) / SoundStreamHead2 (tag 45).
struct SoundStreamHead {
  SoundFormat format{SoundFormat::PcmBigEndian};
  std::uint32_t playback_rate{44100};
  std::uint32_t sample_rate{44100};
  bool is_16_bit{false};
  bool is_stereo{false};
  std::uint16_t sample_count{0};
  /// MP3 only: samples to skip in the first decoded frame.
  std::int16_t latency_seek{0};
};

/// SoundStreamBlock (tag 19): compressed bytes for the current frame.
struct SoundStreamBlock {
  std::vector<std::uint8_t> data;
};

std::optional<SoundInfo> parseSoundInfo(ByteReader& reader, Diagnostic* diagnostic);
std::optional<DefineSound> parseDefineSound(std::span<const std::uint8_t> payload,
                                            Diagnostic* diagnostic);
std::optional<StartSoundTag> parseStartSound(std::span<const std::uint8_t> payload,
                                             Diagnostic* diagnostic);
std::optional<StartSound2Tag> parseStartSound2(std::span<const std::uint8_t> payload,
                                               Diagnostic* diagnostic);
std::optional<ButtonSoundTag> parseDefineButtonSound(std::span<const std::uint8_t> payload,
                                                     Diagnostic* diagnostic);
std::optional<SoundStreamHead> parseSoundStreamHead(TagCode code,
                                                    std::span<const std::uint8_t> payload,
                                                    Diagnostic* diagnostic);
std::optional<SoundStreamBlock> parseSoundStreamBlock(std::span<const std::uint8_t> payload);

}  // namespace swf
