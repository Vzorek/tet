#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace bricks::tet::bayou {

using Origin = std::uint8_t;
using Target = std::uint8_t;
using TimePoint = std::uint32_t;
inline constexpr Target no_target = 0xff;

struct OperationId {
    Origin origin = 0;
    std::uint32_t sequence = 0;
    bool operator==(const OperationId&) const = default;
};

/// How a monotonic field of a partial-root runtime class joins; the first three are `Lattice`'s codes.
enum class LvarKind : std::uint8_t { Flag = 0, Max = 1, Counter = 2, Keyed = 3 };

/**
 * What a recorded read takes (`observe`): an LVar's value, the max or sum over the neighbours in reach, the owner id a
 * neighbor binding bound (`Neighbor`, 0 for none), a value the bound neighbor advertised (`NeighborValue`), or the game
 * time at which another read's value was heard (`Heard`), or a physical value the device's poll function reported
 * (`Physical`). See tet/docs/neighborhood-interactions.md#neighbor-bindings and #physical-state.
 */
enum class Observation : std::uint8_t {
    Environment = 1,
    NeighborhoodMax = 2,
    NeighborhoodSum = 3,
    Neighbor = 4,
    NeighborValue = 5,
    Heard = 6,
    Physical = 7,
};

enum class Reason : std::uint8_t { None, DependencyCheck, Late };
struct ExecutionContext {
    OperationId id{};
    std::uint32_t timestamp = 0;
    bool late = false;
    Reason reason = Reason::None;
    std::uint32_t epoch = 0;
    std::uint32_t origin_identity = 0;
    std::uint32_t owner_identity = 0;
};

struct Watermark {
    Origin origin = 0;
    std::uint32_t sequence = 0;
    std::uint32_t timestamp = 0;
    bool operator==(const Watermark&) const = default;
};

template <std::size_t Members> struct Epoch {
    std::uint32_t epoch = 0;
    std::array<std::uint32_t, Members> members{};
    Origin authority = 0;
    bool operator==(const Epoch&) const = default;
};

enum class Lattice : std::uint8_t { Flag, Maximum, Counter };
enum class Authorization : std::uint8_t { None, Unconditional, Stable };

struct StableContribution {
    Authorization authorization = Authorization::None;
    Target target = no_target;
    std::uint32_t value = 0;
    Target threshold = no_target;
    std::uint32_t threshold_value = 0;
    OperationId requires_id{};
    bool operator==(const StableContribution&) const = default;
};

template <class State, class Payload> struct Application {
    State initial{};
    bool (*check)(const State&, const Payload&, const ExecutionContext&) = nullptr;
    void (*apply)(State&, const Payload&, const ExecutionContext&) = nullptr;
    void (*reconcile)(State&, const Payload&, const ExecutionContext&) = nullptr;
    std::optional<StableContribution> (*resolve_stable)(const Payload&) = nullptr;
    bool (*admit)(const State&, const Payload&, const ExecutionContext&) = nullptr;
    bool requires_initialization = false;
    // The final roster member identifies a one-owner or root/owner link.
    bool owner_scoped = false;
};

template <class Payload, std::size_t Members> struct Operation {
    OperationId id{};
    std::uint32_t timestamp = 0;
    std::array<std::uint32_t, Members> dependencies{};
    Payload payload{};
    StableContribution stable{};
    bool operator==(const Operation&) const = default;
};

template <std::size_t Members> struct Progress {
    std::array<std::uint32_t, Members> received{};
    std::uint32_t committed = 0;
    std::array<std::uint32_t, Members> sealed{};
    bool operator==(const Progress&) const = default;
};

struct Commit {
    std::uint32_t position = 0; // zero-based
    OperationId id{};
    /// The authority skipped the operation: it keeps its position and identity but never executes.
    bool discarded = false;
    bool operator==(const Commit&) const = default;
};

} // namespace bricks::tet::bayou
