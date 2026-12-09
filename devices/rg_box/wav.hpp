#pragma once

#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>

namespace bricks::tet::rg_box {

inline std::span<const std::uint8_t> wav_pcm(std::span<const std::uint8_t> wav) {
    const auto le16 = [&](std::size_t offset) { return unsigned(wav[offset]) | unsigned(wav[offset + 1]) << 8; };
    const auto le32 = [&](std::size_t offset) {
        return std::uint32_t(wav[offset]) | std::uint32_t(wav[offset + 1]) << 8
             | std::uint32_t(wav[offset + 2]) << 16 | std::uint32_t(wav[offset + 3]) << 24;
    };
    if (wav.size() < 44 || std::memcmp(wav.data(), "RIFF", 4) || std::memcmp(wav.data() + 8, "WAVEfmt ", 8)
        || std::memcmp(wav.data() + 36, "data", 4) || le32(16) != 16 || le16(20) != 1 || le16(22) != 1
        || le32(24) != 11025 || le32(28) != 11025 || le16(32) != 1 || le16(34) != 8
        || le32(40) == 0 || le32(40) > wav.size() - 44 || le32(4) != wav.size() - 8)
        throw std::runtime_error("invalid rg_box PCM asset");
    // WAV may contain odd-byte padding and metadata after data; neither is audio.
    return wav.subspan(44, le32(40));
}

} // namespace bricks::tet::rg_box
