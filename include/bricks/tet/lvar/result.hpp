#pragma once

namespace bricks::tet::lvar {

/**
 * @brief Result of applying a write or merge to an LVar.
 */
enum class Change { Invalid, Unchanged, Changed };

/**
 * @brief Result of a threshold read. Pending means not yet observed locally.
 */
enum class Observation { Invalid, Pending, Established };

} // namespace bricks::tet::lvar
