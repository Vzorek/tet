#pragma once

#include "bricks/tet/partial/corrections.hpp"
#include "bricks/tet/partial/invariants.hpp"

#include <cstdint>
#include <cstdio>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

/// A root's console commands for the organizer's pause corrections
/// (tet/docs/neighborhood-interactions.md#pause-corrections), shared by the devices.
namespace corrections_console {

/**
 * `correct <mac> <code>[:<key>] <value> ...`, the rest of `in` after the mac: absolute values; answers its number.
 * First one line per game invariant the correction would break, `TET INVARIANT invariant "<name>" ...`: a warning,
 * the correction is issued all the same (tet/docs/neighborhood-interactions.md#game-invariants).
 */
template <class Node>
std::uint64_t correct(Node& node, std::uint64_t device, std::istringstream& in, std::uint64_t now) {
    std::vector<bricks::tet::partial::Correction::Write> writes;
    std::string field;
    std::uint64_t value = 0;

    while (in >> field >> value) {
        const auto colon = field.find(':');
        const auto key = colon == std::string::npos ? 0ul : std::stoul(field.substr(colon + 1), nullptr, 0);
        writes.push_back({.code = static_cast<std::uint32_t>(std::stoul(field.substr(0, colon), nullptr, 0)),
                          .key = static_cast<std::uint32_t>(key),
                          .value = value});
    }

    try {
        for (const auto& violation : node.preview(device, writes, now))
            printf("TET INVARIANT %s\n", bricks::tet::partial::Invariants::describe(violation).c_str());
    } catch (const std::runtime_error& error) {
        printf("TET INVARIANT not checked: %s\n", error.what());
    }

    return node.correct(device, writes, now);
}

/// `corrections`: one line per correction of the run, `TET CORRECTION <number> <mac> <status>`; answers the count.
template <class Node> std::uint64_t list(const Node& node) {
    const auto* run = node.partial();
    const auto* root = run ? run->root() : nullptr;
    constexpr const char* statuses[] = {"issued", "pending", "delivered", "undelivered"};
    std::uint64_t count = 0;

    for (const auto& entry :
         root ? root->corrections().entries() : std::span<const bricks::tet::partial::Corrections::Entry>{}) {
        printf("TET CORRECTION %lu %012llx %s\n", static_cast<unsigned long>(entry.correction.number),
               static_cast<unsigned long long>(entry.correction.device),
               statuses[static_cast<std::size_t>(root->corrections().status(entry))]);
        ++count;
    }

    return count;
}

} // namespace corrections_console
