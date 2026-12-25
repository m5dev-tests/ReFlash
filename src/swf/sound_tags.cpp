#include "swf/sound_tags.h"

#include <utility>

namespace swf {
namespace {

void fail(Diagnostic* diagnostic, std::string message, std::size_t offset) {
  if (diagnostic != nullptr) {
    diagnostic->message = std::move(message);
    diagnostic->offset = offset;
  }
}

/// Reads the shared SOUNDINFO record (SWF v19, "SOUNDINFO").
std::optional<SoundInfo> readSoundInfo(ByteReader& reader, Diagnostic* diagnostic) {
  const auto flags = reader.u8();
  if (!flags) {
    fail(diagnostic, "SOUNDINFO: truncated flags", reader.position());
    return std::nullopt;
  }
  // UB[2] reserved, then SyncStop, SyncNoMultiple, HasEnvelope, HasLoops,
  // HasOutPoint, HasInPoint from the top down.
  SoundInfo info;
  info.sync_stop = (*flags & 0x20u) != 0;
  info.sync_no_multiple = (*flags & 0x10u) != 0;
  const bool has_envelope = (*flags & 0x08u) != 0;
  const bool has_loops = (*flags & 0x04u) != 0;
  const bool has_out_point = (*flags & 0x02u) != 0;
  const bool has_in_point = (*flags & 0x01u) != 0;

  if (has_in_point) {
    const auto in_point = reader.u32();
    if (!in_point) {
      fail(diagnostic, "SOUNDINFO: truncated InPoint", reader.position());
      return std::nullopt;
    }
    info.in_point = *in_point;
    info.has_in_point = true;
  }
  if (has_out_point) {
    const auto out_point = reader.u32();
    if (!out_point) {
      fail(diagnostic, "SOUNDINFO: truncated OutPoint", reader.position());
      return std::nullopt;
    }
    info.out_point = *out_point;
    info.has_out_point = true;
  }
  if (has_loops) {
    const auto loops = reader.u16();
    if (!loops) {
      fail(diagnostic, "SOUNDINFO: truncated LoopCount", reader.position());
      return std::nullopt;
    }
    info.loop_count = *loops;
  }
  if (has_envelope) {
    // EnvCount is UB[6] followed by UB[2] reserved bits.
    const auto packed = reader.u8();
    if (!packed) {
      fail(diagnostic, "SOUNDINFO: truncated envelope count", reader.position());
      return std::nullopt;
    }
    const std::uint8_t count = static_cast<std::uint8_t>(*packed >> 2);
    info.envelope.reserve(count);
    for (std::uint8_t i = 0; i < count; ++i) {
      SoundEnvelopePoint point;
      const auto position = reader.u32();
      const auto left = reader.u16();
      const auto right = reader.u16();
      if (!position || !left || !right) {
        fail(diagnostic, "SOUNDINFO: truncated envelope record", reader.position());
        return std::nullopt;
      }
      point.sample_position = *position;
      point.left = *left;
      point.right = *right;
      info.envelope.push_back(point);
    }
  }
  return info;
}

/// Expands the packed format/rate/size/type nibbles shared by several tags.
void unpackFormat(std::uint8_t packed, SoundFormat* format, std::uint32_t* rate, bool* is_16_bit,
                  bool* is_stereo) {
  *format = static_cast<SoundFormat>(packed >> 4);
  *rate = kSoundRates[(packed >> 2) & 0x03u];
  *is_16_bit = (packed & 0x02u) != 0;
  *is_stereo = (packed & 0x01u) != 0;
}

}  // namespace

const std::optional<StartSoundTag>& ButtonSoundTag::trigger(ButtonSoundTrigger which) const {
  switch (which) {
    case ButtonSoundTrigger::UpToOver:
      return up_to_over;
    case ButtonSoundTrigger::OverToDown:
      return over_to_down;
    case ButtonSoundTrigger::DownToOver:
      return down_to_over;
    case ButtonSoundTrigger::OverToUp:
      return over_to_up;
  }
  return up_to_over;
}

std::optional<SoundInfo> parseSoundInfo(ByteReader& reader, Diagnostic* diagnostic) {
  return readSoundInfo(reader, diagnostic);
}

std::optional<DefineSound> parseDefineSound(std::span<const std::uint8_t> payload,
                                            Diagnostic* diagnostic) {
  ByteReader reader{payload};
  const auto sound_id = reader.u16();
  const auto packed = reader.u8();
  const auto sample_count = reader.u32();
  if (!sound_id || !packed || !sample_count) {
    fail(diagnostic, "DefineSound: truncated header", reader.position());
    return std::nullopt;
  }
  DefineSound sound;
  sound.sound_id = *sound_id;
  unpackFormat(*packed, &sound.format, &sound.sample_rate, &sound.is_16_bit, &sound.is_stereo);
  sound.sample_count = *sample_count;
  const auto data = reader.rest();
  sound.data.assign(data.begin(), data.end());
  return sound;
}

std::optional<StartSoundTag> parseStartSound(std::span<const std::uint8_t> payload,
                                             Diagnostic* diagnostic) {
  ByteReader reader{payload};
  const auto sound_id = reader.u16();
  if (!sound_id) {
    fail(diagnostic, "StartSound: missing sound id", reader.position());
    return std::nullopt;
  }
  auto info = readSoundInfo(reader, diagnostic);
  if (!info) {
    return std::nullopt;
  }
  StartSoundTag out;
  out.sound_id = *sound_id;
  out.info = std::move(*info);
  return out;
}

std::optional<StartSound2Tag> parseStartSound2(std::span<const std::uint8_t> payload,
                                               Diagnostic* diagnostic) {
  ByteReader reader{payload};
  const auto name = reader.cstring();
  if (!name) {
    fail(diagnostic, "StartSound2: missing class name", reader.position());
    return std::nullopt;
  }
  auto info = readSoundInfo(reader, diagnostic);
  if (!info) {
    return std::nullopt;
  }
  StartSound2Tag out;
  out.class_name = std::string{*name};
  out.info = std::move(*info);
  return out;
}

std::optional<ButtonSoundTag> parseDefineButtonSound(std::span<const std::uint8_t> payload,
                                                     Diagnostic* diagnostic) {
  ByteReader reader{payload};
  const auto button_id = reader.u16();
  if (!button_id) {
    fail(diagnostic, "DefineButtonSound: missing button id", reader.position());
    return std::nullopt;
  }
  ButtonSoundTag out;
  out.button_id = *button_id;

  std::optional<StartSoundTag>* slots[4] = {&out.up_to_over, &out.over_to_down, &out.down_to_over,
                                            &out.over_to_up};
  for (auto* slot : slots) {
    // Legacy writers may stop early instead of emitting a trailing id 0.
    if (reader.remaining() < 2) {
      break;
    }
    const auto sound_id = reader.u16();
    if (!sound_id) {
      fail(diagnostic, "DefineButtonSound: truncated sound id", reader.position());
      return std::nullopt;
    }
    if (*sound_id == 0) {
      continue;
    }
    auto info = readSoundInfo(reader, diagnostic);
    if (!info) {
      return std::nullopt;
    }
    StartSoundTag start;
    start.sound_id = *sound_id;
    start.info = std::move(*info);
    *slot = start;
  }
  return out;
}

std::optional<SoundStreamHead> parseSoundStreamHead(TagCode code,
                                                    std::span<const std::uint8_t> payload,
                                                    Diagnostic* diagnostic) {
  ByteReader reader{payload};
  // PlaybackRate/Size/Type are informational: the mixer always renders 44.1 kHz
  // float stereo, so only the stream's own format matters.
  const auto playback = reader.u8();
  const auto packed = reader.u8();
  const auto sample_count = reader.u16();
  if (!playback || !packed || !sample_count) {
    fail(diagnostic, "SoundStreamHead: truncated header", reader.position());
    return std::nullopt;
  }
  SoundStreamHead head;
  unpackFormat(*packed, &head.format, &head.sample_rate, &head.is_16_bit, &head.is_stereo);
  head.playback_rate = kSoundRates[(*playback >> 2) & 0x03u];
  head.sample_count = *sample_count;
  if (head.format == SoundFormat::Mp3) {
    const auto latency = reader.i16();
    if (!latency) {
      fail(diagnostic, "SoundStreamHead: truncated MP3 latency", reader.position());
      return std::nullopt;
    }
    head.latency_seek = *latency;
  }
  (void)code;
  return head;
}

std::optional<SoundStreamBlock> parseSoundStreamBlock(std::span<const std::uint8_t> payload) {
  SoundStreamBlock block;
  block.data.assign(payload.begin(), payload.end());
  return block;
}

}  // namespace swf
