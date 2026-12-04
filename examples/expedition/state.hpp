#pragma once

#include "bricks/tet/lvar/flag.hpp"
#include "bricks/tet/lvar/maximum.hpp"
#include "bricks/tet/lvar/gcounter.hpp"

namespace bricks::tet::example {

struct ExpeditionOutput {
    bool alarm_on;
    bool checkpoint_gate_open;
    bool supply_depot_open;
    bool extraction_ready;
};

// One environmental state, three independent mechanics. Rendered outputs are local
// projections; extraction readiness is derived directly, without a stored flag
// or an implicit root handler. Writer identities are stable; their entries are discovered on demand.
struct Expedition {
    lvar::Flag alarm;
    lvar::Maximum checkpoint{0, 5};
    lvar::GCounter supplies{100};

    ExpeditionOutput render() const {
        const bool gate = checkpoint.at_least(3) == lvar::Observation::Established;
        const bool depot = supplies.at_least(6) == lvar::Observation::Established;
        return {.alarm_on = alarm.raised() == lvar::Observation::Established,
                .checkpoint_gate_open = gate,
                .supply_depot_open = depot,
                .extraction_ready = gate && depot};
    }
};

} // namespace bricks::tet::example
