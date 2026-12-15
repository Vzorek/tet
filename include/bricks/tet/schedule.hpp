#pragma once

#include "bricks/tet/session_control.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace bricks::tet {

/**
 * @brief One step of a game's schedule (`definePackage({ schedule })`, docs/rules.md#schedule), its time resolved to
 * milliseconds (the game declares seconds): what the root does, and when, by which clock.
 */
struct ScheduleStep {
    enum class Action : std::uint8_t { Start, Pause, Provision, Provisioned, Send };
    /// `Game`: game time, pauses excluded. `After`: session time after the previous step took effect (the first step:
    /// after the first start). `SinceStart`: session time after the first start.
    enum class Clock : std::uint8_t { Game, After, SinceStart };

    Action action = Action::Pause;
    Clock clock = Clock::Game;
    std::uint64_t ms = 0;
    /// Written into the timeline ahead, as a scheduled start or pause or a prepared timeline event, so that devices out
    /// of reach apply it; not provisioning. Else the root does it when it comes due.
    bool prepared = false;

    bool boundary() const {
        return action == Action::Start || action == Action::Pause;
    }

    bool operator==(const ScheduleStep&) const = default;
};

/**
 * @brief What the root does about its schedule now (`plan`): cancel prepared entries whose time moved, prepare entries
 * anew, or do one step that came due.
 */
struct SchedulePlan {
    struct Prepare {
        std::size_t step;
        bool start;
        std::uint64_t at;
        bool send = false; ///< A timeline event the root's play sends, prepared (`Device::push`); not a start or pause.

        bool operator==(const Prepare&) const = default;
    };

    std::vector<std::size_t> cancel{}; ///< Timeline indices of prepared entries to cancel.
    std::vector<Prepare> prepare{};
    /// A step whose time came, to do now; with the index of its prepared entry not yet in effect, to cancel, if any.
    std::optional<std::size_t> due{};
    std::optional<std::size_t> due_entry{};

    bool empty() const {
        return cancel.empty() && prepare.empty() && !due;
    }
};

/**
 * @brief The schedule's state in a timeline: which steps were done, when, and which entries the schedule prepared.
 */
struct ScheduleProgress {
    std::vector<std::optional<std::uint64_t>> done; ///< When each step was done or skipped; none if not yet.
    /// Each step's prepared entry that no cancel cancelled and has not taken effect at `now`, by timeline index.
    std::vector<std::optional<std::size_t>> pending;

    ScheduleProgress(const Timeline& timeline, std::size_t steps, std::uint64_t now) : done(steps), pending(steps) {
        const auto gone = timeline.cancelled();

        for (std::size_t i = 0; i < timeline._entries.size(); ++i) {
            const auto& entry = timeline._entries[i];

            if (entry.type == TimelineEntry::step_done && entry.target < steps && !done[entry.target])
                done[entry.target] = entry.time;

            if (!entry.ahead() || entry.step == 0 || entry.step > steps || gone[i])
                continue;

            const auto step = entry.step - 1;

            if (entry.effective() <= now) {
                if (!done[step] || *done[step] > entry.effective())
                    done[step] = entry.effective();
            } else {
                pending[step] = i;
            }
        }
    }
};

/**
 * @brief What the root should do about `steps` at session time `now`, by the timeline as it is (docs/rules.md#schedule).
 *
 * Steps resolve in order. A step done (a `step_done` entry, or its prepared entry in effect) counts from when it was.
 * Else its time is: by `Game`, when the timeline, with the steps before it as planned, reaches that game time; by
 * `After`, the previous step's time plus its ms (the first step's: the first start's); by `SinceStart`, the first
 * start's plus its ms, the first start being the earliest in effect, also one scheduled for later. A step whose time
 * cannot be known yet (paused with no start ahead, no start at all, or after such a step) waits, and so do the steps
 * after it that count from it. Steps are done in order: the first step not done is `due` once its time has come, and
 * nothing else is planned until it is done; a later step whose time has come waits for it. A prepared step whose time
 * is later gets a scheduled entry at that time, unless provisioning begins before it: one it has at the same time
 * stays, one it has at another time is cancelled and written anew, and one whose time cannot be known is cancelled.
 */
inline SchedulePlan plan(const Timeline& timeline, std::span<const ScheduleStep> steps, std::uint64_t now,
                         bool provisioning = false) {
    SchedulePlan out;
    const ScheduleProgress progress(timeline, steps.size(), now);

    // The timeline without the schedule's pending entries, which are planned again, with the planned ones added.
    Timeline work = timeline;

    for (const auto& pending : progress.pending) {
        if (pending)
            work._entries.push_back({.type = TimelineEntry::cancel, .time = work.last_time(),
                                     .target = static_cast<std::uint32_t>(*pending)});
    }

    std::optional<std::uint64_t> first_start;

    for (const auto i : work.in_effect()) {
        if (work._entries[i].starts()) {
            first_start = work._entries[i].effective();
            break;
        }
    }

    std::optional<std::uint64_t> previous = first_start;
    std::vector<SchedulePlan::Prepare> wanted;
    bool waiting = false;      // A step before is not done: this one is not done before it.
    bool provisioning_ahead = false; // Nothing after provisioning is prepared: it would take effect in provisioning.

    for (std::size_t step = 0; step < steps.size(); ++step) {
        const auto& item = steps[step];

        if (progress.done[step]) {
            previous = progress.done[step];
            continue;
        }

        std::optional<std::uint64_t> time;

        if (item.clock == ScheduleStep::Clock::Game)
            time = work.reach(item.ms);
        else if (const auto from = item.clock == ScheduleStep::Clock::After ? previous : first_start)
            time = *from + item.ms;

        previous = time;
        const bool first = !waiting;
        waiting = true;

        if (!time)
            continue;

        if (*time <= now) {
            if (!first)
                continue;

            out.due = step;
            out.due_entry = progress.pending[step];
            out.cancel.clear();
            out.prepare.clear();
            return out;
        }

        // Later steps by game time count with this one as planned.
        if (item.boundary() || item.action == ScheduleStep::Action::Provision) {
            const bool start = item.action == ScheduleStep::Action::Start;
            work._entries.push_back({.type = start ? TimelineEntry::scheduled_start : TimelineEntry::scheduled_pause,
                                     .time = work.last_time(),
                                     .at = std::max(*time, work.last_time() + 1)});
        }

        const auto send = item.action == ScheduleStep::Action::Send;

        if (item.prepared && (item.boundary() || send) && !provisioning && !provisioning_ahead)
            wanted.push_back({.step = step, .start = item.action == ScheduleStep::Action::Start, .at = *time, .send = send});

        provisioning_ahead = provisioning_ahead || item.action == ScheduleStep::Action::Provision;
    }

    for (std::size_t step = 0; step < steps.size(); ++step) {
        const auto pending = progress.pending[step];
        const auto want = std::ranges::find(wanted, step, &SchedulePlan::Prepare::step);

        if (pending && want != wanted.end() && timeline._entries[*pending].effective() == want->at)
            continue;

        if (pending && !provisioning)
            out.cancel.push_back(*pending);

        if (want != wanted.end())
            out.prepare.push_back(*want);
    }

    return out;
}

} // namespace bricks::tet
