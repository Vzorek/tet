#pragma once

#include "bricks/tet/console_linking.hpp"
#include "bricks/tet/session_control.hpp"
#include "bricks/tet/words.hpp"

#include <charconv>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>

/// A root's console commands for starts and pauses, for now or scheduled, and their cancels (docs/console.md,
/// docs/sessions.md), shared by the devices and the root on a computer.
namespace session_console {

/// `start [<at>]`, `pause [<at>]`, the rest of `in`: for now, or at session time `<at>` in decimal ms, or `+<ms>` from
/// now. Answers 0 for now, else the scheduled entry's number in the timeline, which `cancel` takes.
template <class Node> std::uint64_t boundary(Node& node, bool start, bricks::tet::Words& in, std::uint64_t now) {
    std::string word;

    if (!(in >> word)) {
        start ? node.start(now) : node.pause(now);
        return 0;
    }

    const bool relative = word.front() == '+';
    std::uint64_t value = 0;
    const auto* first = word.data() + (relative ? 1 : 0);
    const auto [end, error] = std::from_chars(first, word.data() + word.size(), value);

    if (error != std::errc{} || end != word.data() + word.size() || first == end)
        throw std::runtime_error("the time is decimal ms of the session clock, or +ms from now");

    const auto at = relative ? node.device().session_time(now) + value : value;
    return node.schedule(start, at, now);
}

/// `cancel <n>`: cancels the scheduled start or pause numbered `<n>` (hexadecimal), as `timeline` lists it.
template <class Node> void cancel(Node& node, bricks::tet::Words& in, std::uint64_t now) {
    std::string word;

    if (!(in >> word))
        throw std::runtime_error("cancel takes the number of a scheduled start or pause");

    node.cancel(static_cast<std::size_t>(bricks::tet::detail::read_hex_number(word)), now);
}

/**
 * `timeline`: one line per start, pause, cancel and begin or end of provisioning, `TET ENTRY <n> <kind> <time> [<at>]
 * [cancelled]`: its number (hexadecimal), `start`, `pause`, `cancel`, `provision` or `provisioned`, the session time it
 * was pushed at, decimal; a scheduled one's time it takes effect at, a cancel's the number it cancels. Game events are
 * not listed. Answers how many entries the timeline has.
 */
template <class Node, class Print = decltype(&printf)>
std::uint64_t list(Node& node, Print&& print = printf) {
    const auto& timeline = node.device().state().timeline;
    const auto gone = timeline.cancelled();

    for (std::size_t i = 0; i < timeline._entries.size(); ++i) {
        const auto& entry = timeline._entries[i];

        if (entry.game())
            continue;

        const char* kind = entry.starts()                                        ? "start"
                           : entry.pauses()                                      ? "pause"
                           : entry.type == bricks::tet::TimelineEntry::cancel    ? "cancel"
                           : entry.type == bricks::tet::TimelineEntry::provision ? "provision"
                                                                                 : "provisioned";
        std::string more;

        if (entry.scheduled())
            more = " " + std::to_string(entry.at);

        if (entry.type == bricks::tet::TimelineEntry::cancel) {
            char target[24];
            std::snprintf(target, sizeof target, " %lx", static_cast<unsigned long>(entry.target));
            more = target;
        }

        print("TET ENTRY %lx %s %llu%s%s\n", static_cast<unsigned long>(i), kind,
              static_cast<unsigned long long>(entry.time), more.c_str(), gone[i] ? " cancelled" : "");
    }

    return timeline._entries.size();
}

} // namespace session_console
