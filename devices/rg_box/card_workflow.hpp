#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace bricks::tet::rg_box {

struct CardStep {
    std::vector<std::string> inputs;
    std::uint8_t repeat = 1;
    bool operator==(const CardStep&) const = default;
};

using CardPlan = std::vector<CardStep>;
enum class CardResult { Applied, Skipped, Stop };
struct CardOutcome { bool applied = false; bool stopped = false; };

/// What a visit (`bayou::Host::Visit`) is to a plan: one whose event did not apply is skipped, whatever else it did.
template <class Visit> CardResult card_result(const Visit& visit) {
    using Outcome = typename Visit::Outcome;

    if (visit.outcome == Outcome::Committed)
        return visit.event_applied ? CardResult::Applied : CardResult::Skipped;

    return visit.outcome == Outcome::NoEvent ? CardResult::Skipped : CardResult::Stop;
}

// Each step tries alternatives until one applies. A repeated step stops on the
// first all-refused round. Transport/commit uncertainty always stops the plan.
template <class Visit> CardOutcome visit_card(const CardPlan& plan, Visit&& visit) {
    CardOutcome outcome;
    for (const auto& step : plan) {
        for (unsigned round = 0; round < step.repeat; ++round) {
            bool applied = false;
            for (const auto& input : step.inputs) {
                const auto result = visit(input);
                if (result == CardResult::Stop) {
                    outcome.stopped = true;
                    return outcome;
                }
                if (result == CardResult::Applied) {
                    applied = outcome.applied = true;
                    break;
                }
            }
            if (!applied)
                break;
        }
    }
    return outcome;
}

} // namespace bricks::tet::rg_box
