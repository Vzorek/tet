#pragma once

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>

namespace bricks::tet::rg_box {

inline constexpr int display_width = 320;
inline constexpr int display_height = 240;
inline constexpr int status_height = 20;
inline constexpr int game_height = display_height - status_height;

// Games may contribute these two presentation values, never runtime/connection state.
struct StatusContribution {
    std::string label;
    std::optional<std::uint32_t> countdown_seconds{};
    bool operator==(const StatusContribution&) const = default;
};

enum class Phase { Idle, Loading, Unassigned, Paused, Running, Error };
struct ShellState {
    std::string identity;
    std::string firmware;
    Phase phase = Phase::Idle;
    bool blink = false; ///< The organizer looks for this device, at this moment of its blinking.
    bool online = false;
    std::uint32_t game_seconds = 0;
    bool root = false;       ///< This box is the root: its bar is orange, its name begins with ROOT.
    bool confirming = false; ///< It has just become the root, at this moment of its flashing.
    bool operator==(const ShellState&) const = default;
};

/// The bar's colour: blue while the organizer looks for it, orange on the root, else black.
inline std::uint32_t status_colour(const ShellState& native) {
    return native.blink ? 0x0060ff : native.root ? 0xc05000 : 0;
}

/// The name on the left of the bar; on the root, after ROOT, so that no game can hide it.
inline std::string status_identity(const ShellState& native, const StatusContribution& game) {
    const auto& name = game.label.empty() ? native.identity : game.label;
    return native.root ? "ROOT " + name : name;
}

inline std::string mm_ss(std::uint32_t seconds) {
    char text[24];
    std::snprintf(text, sizeof(text), "%02lu:%02lu", static_cast<unsigned long>(seconds / 60),
                  static_cast<unsigned long>(seconds % 60));
    return text;
}

inline std::string status_center(const ShellState& native, const StatusContribution& game) {
    if (native.blink)
        return "<<<<  >>>>";

    if (native.confirming)
        return "ROOT";

    switch (native.phase) {
    case Phase::Idle: return "Idle";
    case Phase::Loading: return "Loading";
    case Phase::Unassigned: return "Unassigned";
    case Phase::Error: return "ERROR";
    case Phase::Paused: return "P " + mm_ss(game.countdown_seconds.value_or(native.game_seconds));
    case Phase::Running: return mm_ss(game.countdown_seconds.value_or(native.game_seconds));
    }
    return {};
}

// Root advertisements indicate reachability, not delivery/commitment of any game event.
template <class Peers>
bool root_online(bool is_root, std::uint64_t expected_root, const Peers& peers, std::uint64_t now_ms) {
    if (is_root)
        return true;
    for (const auto& [mac, peer] : peers) {
        if ((!expected_root || mac == expected_root) && peer.is_root && now_ms >= peer.heard_ms
            && now_ms - peer.heard_ms <= 30'000)
            return true;
    }
    return false;
}

} // namespace bricks::tet::rg_box
