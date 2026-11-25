#pragma once

#include "bricks/tet/lvar/result.hpp"

namespace bricks::tet::lvar {

/**
 * @brief Boolean LVar that can only go from lowered to raised.
 */
struct Flag {
    bool _raised = false;

    /**
     * @brief Raise the flag.
     */
    Change raise() {
        if (_raised)
            return Change::Unchanged;

        _raised = true;
        return Change::Changed;
    }

    /**
     * @brief Join with another replica.
     */
    Change merge(const Flag& other) {
        return other._raised ? raise() : Change::Unchanged;
    }

    /**
     * @brief Threshold read: established once raised.
     */
    Observation raised() const {
        return _raised ? Observation::Established : Observation::Pending;
    }
};

} // namespace bricks::tet::lvar
