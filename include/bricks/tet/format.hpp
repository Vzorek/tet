#pragma once

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace bricks::tet {

/**
 * @brief The version of every format that a device reads but did not write itself, or wrote with other firmware: game
 * packages and the logic in them, setups and notes in the library, the session's register, and the session control in
 * the journal.
 *
 * One number for all of them, bumped in the same change as any of these formats (docs/storage.md#format-version). The
 * build writes it into every package (`ts/analysis/format.ts` says the same number), and a device refuses bytes of any
 * other: an older firmware cannot read a newer format, and a newer one does not read an older.
 */
inline constexpr std::uint16_t format_version = 11;

/**
 * @brief Bytes of another format version than this firmware's, refused whole before anything of them is read.
 *
 * Its text says what needs which version and what to do: reflash the device with a newer Tet when the bytes are newer,
 * else rebuild them with this Tet (or reflash what wrote them).
 */
class FormatMismatch : public std::runtime_error {
  public:
    /// `what` names the bytes, such as "this game"; `older` is what to do when they are older than the firmware.
    FormatMismatch(std::string_view what, std::uint16_t found, std::string_view older = "rebuild it with this Tet")
        : std::runtime_error(describe(what, found, older)), m_found(found) {}

    /// The format version the bytes say.
    std::uint16_t found() const {
        return m_found;
    }

    static std::string describe(std::string_view what, std::uint16_t found, std::string_view older) {
        return std::string(what) + " needs Tet format " + std::to_string(found) + "; this device has format " +
               std::to_string(format_version) + ": " +
               (found > format_version ? std::string("reflash this device with a newer Tet") : std::string(older));
    }

  private:
    std::uint16_t m_found;
};

/// @throws FormatMismatch If `found` is not this firmware's `format_version`.
inline void require_format(std::string_view what, std::uint64_t found, std::string_view older = "rebuild it with this Tet") {
    if (found != format_version)
        throw FormatMismatch(what, static_cast<std::uint16_t>(found), older);
}

} // namespace bricks::tet
