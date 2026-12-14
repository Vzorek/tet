#pragma once

namespace bricks::tet::rg_box {

/**
 * Whether a visit (`bayou::Host::Visit`) stopped short: the card left before its commit page, or the page may not have
 * landed, or the card cannot be used. The box cues it with its own `drop` sound; what a finished visit did is the game's
 * to show (docs/cards.md).
 */
template <class Visit> bool visit_stopped(const Visit& visit) {
    using Outcome = typename Visit::Outcome;
    return visit.outcome != Outcome::Committed && visit.outcome != Outcome::NoEvent;
}

} // namespace bricks::tet::rg_box
