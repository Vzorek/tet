#pragma once

#include "bricks/tet/console_linking.hpp"
#include "bricks/tet/schedule.hpp"
#include "bricks/tet/session_control.hpp"
#include "bricks/tet/words.hpp"

#include <charconv>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>

/// A root's console commands for starts and pauses, for now or scheduled, and their cancels (docs/console.md,
/// docs/sessions.md), shared by the devices and the root on a computer.
namespace session_console {

/// `start [<at>]`, `pause [<at>]`, the rest of `in`: for now, or at session time `<at>` in decimal seconds, or `+<s>`
/// seconds from now. Answers 0 for now, else the scheduled entry's number in the timeline, which `cancel` takes.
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
        throw std::runtime_error("the time is decimal seconds of the session clock, or +seconds from now");

    if (value > std::numeric_limits<std::uint32_t>::max())
        throw std::runtime_error("that time is too far");

    const auto at = relative ? node.device().session_time(now) + value * 1000 : value * 1000;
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

        using Entry = bricks::tet::TimelineEntry;
        const char* kind = entry.starts()                     ? "start"
                           : entry.pauses()                   ? "pause"
                           : entry.type == Entry::cancel      ? "cancel"
                           : entry.type == Entry::step_done   ? "done"
                           : entry.type == Entry::provision   ? "provision"
                                                              : "provisioned";
        std::string more;

        if (entry.scheduled()) {
            char step[24];
            std::snprintf(step, sizeof step, " step %lx", static_cast<unsigned long>(entry.step - 1));
            more = " " + std::to_string(entry.at) + (entry.step ? step : "");
        }

        if (entry.type == Entry::cancel || entry.type == Entry::step_done) {
            char target[24];
            std::snprintf(target, sizeof target, " %lx", static_cast<unsigned long>(entry.target));
            more = target;
        }

        print("TET ENTRY %lx %s %llu%s%s\n", static_cast<unsigned long>(i), kind,
              static_cast<unsigned long long>(entry.time), more.c_str(), gone[i] ? " cancelled" : "");
    }

    return timeline._entries.size();
}

/**
 * `schedule`: one line per step of the game's schedule, `TET STEP <n> <action> <clock> <s> <prepared> <state> [<time>]`:
 * its number and what it does (`start`, `pause`, `provision`, `provisioned`, `send`), by which clock (`game`, `after`,
 * `sinceStart`) and how many seconds, 1 if prepared, and `done` with when, `prepared` with when it takes effect, or
 * `waiting`, those session times in ms as `timeline` gives them. The step's number hexadecimal, times decimal. Answers how many steps there are.
 */
template <class Node, class Print = decltype(&printf)>
std::uint64_t steps(Node& node, std::uint64_t now, Print&& print = printf) {
    const auto& device = node.device();
    const auto& steps = device.schedule_steps();
    const auto& timeline = device.state().timeline;
    const bricks::tet::ScheduleProgress progress(timeline, steps.size(), device.session_time(now));
    constexpr const char* actions[] = {"start", "pause", "provision", "provisioned", "send"};
    constexpr const char* clocks[] = {"game", "after", "sinceStart"};

    for (std::size_t i = 0; i < steps.size(); ++i) {
        const auto& step = steps[i];
        std::string state = "waiting";

        if (progress.done[i])
            state = "done " + std::to_string(*progress.done[i]);
        else if (progress.pending[i])
            state = "prepared " + std::to_string(timeline._entries[*progress.pending[i]].at);

        print("TET STEP %lx %s %s %lu %d %s\n", static_cast<unsigned long>(i), actions[static_cast<int>(step.action)],
              clocks[static_cast<int>(step.clock)], static_cast<unsigned long>(step.ms / 1000), step.prepared ? 1 : 0,
              state.c_str());
    }

    return steps.size();
}

/// `next`: the next prepared step of the schedule now (`Node::expedite`); answers its number.
template <class Node> std::uint64_t expedite(Node& node, std::uint64_t now) {
    return node.expedite(now);
}

/// `skip <n>`: skips step `<n>` (hexadecimal) of the schedule (`Node::skip`).
template <class Node> void skip(Node& node, bricks::tet::Words& in, std::uint64_t now) {
    std::string word;

    if (!(in >> word))
        throw std::runtime_error("skip takes the number of a step of the schedule");

    node.skip(static_cast<std::size_t>(bricks::tet::detail::read_hex_number(word)), now);
}

} // namespace session_console
