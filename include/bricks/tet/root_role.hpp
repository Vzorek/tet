#pragma once

#include "replicator.hpp"

#include <cstdint>
#include <optional>

namespace bricks::tet {

/// Whether a device is the root, as the firmware keeps it (docs/devices.md#one-of-them-is-the-root).
enum class RootSetting : std::uint8_t {
    Device = 0, ///< An ordinary device.
    Root = 1,   ///< The root; at boot it first listens for another root (`RootListen`).
    Made = 2,   ///< Made the root for the next boot by `root 1`, which it is then without listening.
};

/// How long a device that was the root listens at boot for another root: two of a root's advertisements at their
/// longest.
inline constexpr std::uint64_t root_listen_ms =
    2 * (Replicator::advertise_period_ms + Replicator::advertise_period_ms / 4);

/**
 * @brief At the boot of a device that was the root: it plays as an ordinary device until it has listened for
 * `root_listen_ms`. If another root advertised itself meanwhile, it stays an ordinary device; else it is the root again.
 */
class RootListen {
  public:
    enum class Verdict { Listening, Root, Device };

    explicit RootListen(std::uint64_t now_ms) : m_since(now_ms) {}

    /// Since when an advertisement counts.
    std::uint64_t since() const {
        return m_since;
    }

    Verdict poll(std::uint64_t now_ms, bool heard_root) const {
        if (heard_root)
            return Verdict::Device;

        return now_ms >= m_since + root_listen_ms ? Verdict::Root : Verdict::Listening;
    }

  private:
    std::uint64_t m_since;
};

/**
 * @brief The buttons that make a device the root: held without a break for `hold_ms`, from a press that begins in the
 * first `window_ms` after boot. Later presses are the game's only.
 */
class RootHold {
  public:
    static constexpr std::uint64_t window_ms = 10'000;
    static constexpr std::uint64_t hold_ms = 3000;

    /// Every pass of the main loop, with the time since boot and whether the buttons are held now. True once, when the
    /// hold is complete.
    bool poll(std::uint64_t uptime_ms, bool held) {
        if (m_done)
            return false;

        if (!held) {
            m_since.reset();
            return false;
        }

        if (!m_since) {
            if (uptime_ms >= window_ms)
                return false;

            m_since = uptime_ms;
        }

        if (uptime_ms - *m_since < hold_ms)
            return false;

        m_done = true;
        return true;
    }

  private:
    std::optional<std::uint64_t> m_since;
    bool m_done = false;
};

/**
 * @brief Who is the root, as a device's firmware decides it each pass of its main loop: from its setting at boot, the
 * buttons (`RootHold`), the console's `root 1 now`, and at the boot of a former root what it hears (`RootListen`).
 */
class RootRole {
  public:
    enum class Change {
        None,
        Root,   ///< It is the root from now: the firmware keeps that (`RootSetting::Root`) and starts its node again.
        Device, ///< It heard another root: from now it is an ordinary device, also at the next boot.
    };

    RootRole(RootSetting setting, std::uint64_t now_ms) : m_root(setting == RootSetting::Made) {
        if (setting == RootSetting::Root)
            m_listen.emplace(now_ms);
    }

    bool is_root() const {
        return m_root;
    }

    /// Listening at boot, the device plays as an ordinary one; an advertisement from this time on counts.
    std::optional<std::uint64_t> listening_since() const {
        return m_listen ? std::optional(m_listen->since()) : std::nullopt;
    }

    /// Whether the buttons were held long enough at the last `poll`: the firmware confirms it, also on the root.
    bool confirmed() const {
        return m_confirmed;
    }

    /// @param heard_root Whether another root advertised itself since `listening_since`.
    /// @param held Whether the buttons are held now.
    /// @param asked Whether the console asked it to become the root (`root 1 now`).
    Change poll(std::uint64_t now_ms, std::uint64_t uptime_ms, bool heard_root, bool held, bool asked) {
        m_confirmed = m_hold.poll(uptime_ms, held);

        if (m_root)
            return Change::None;

        const auto verdict = m_listen ? m_listen->poll(now_ms, heard_root) : RootListen::Verdict::Listening;

        if (!m_confirmed && !asked && verdict == RootListen::Verdict::Listening)
            return Change::None;

        m_listen.reset();
        m_root = m_confirmed || asked || verdict == RootListen::Verdict::Root;
        return m_root ? Change::Root : Change::Device;
    }

  private:
    bool m_root;
    std::optional<RootListen> m_listen;
    RootHold m_hold;
    bool m_confirmed = false;
};

} // namespace bricks::tet
