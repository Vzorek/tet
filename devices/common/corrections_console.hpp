#pragma once

#include "bricks/tet/partial/corrections.hpp"
#include "bricks/tet/partial/invariants.hpp"
#include "bricks/tet/words.hpp"

#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

/// A root's console commands for the organizer's pause corrections
/// (tet/docs/neighborhood-interactions.md#pause-corrections) and changes of shared values
/// (tet/docs/shared-state.md#the-organizers-change), shared by the devices.
namespace corrections_console {

/// Prints one line per game invariant that `preview()` says a change would break, `TET INVARIANT invariant "<name>" ...`:
/// a warning, the change is made all the same (tet/docs/neighborhood-interactions.md#game-invariants).
template <class Preview> void warn(Preview&& preview) {
    try {
        for (const auto& violation : preview())
            printf("TET INVARIANT %s\n", bricks::tet::partial::Invariants::describe(violation).c_str());
    } catch (const std::runtime_error& error) {
        printf("TET INVARIANT not checked: %s\n", error.what());
    }
}

/**
 * `correct <mac> <code>[:<key>] <value> ...`, the rest of `in` after the mac: absolute values; answers its number
 * after the invariants it would break (`warn`).
 */
template <class Node>
std::uint64_t correct(Node& node, std::uint64_t device, bricks::tet::Words& in, std::uint64_t now) {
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

    warn([&] { return node.preview(device, writes, now); });
    return node.correct(device, writes, now);
}

/// `corrections`: one line per correction of the run, `TET CORRECTION <number> <mac> <status>`; answers the count.
template <class Node> std::uint64_t list(const Node& node) {
    const auto* run = node.partial();
    const auto* root = run ? run->root() : nullptr;
    constexpr const char* statuses[] = {"pending", "delivered", "undelivered"};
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

/**
 * `share set|add <value> <amount> ...`, the rest of `in`: the organizer's change of shared values, by their number from 0,
 * made at once; answers its number after the invariants it would break (`warn`). `after <number>` first refuses it if
 * the organizer's last change has another number, so that a change whose answer was lost can be repeated. Without any,
 * one line per shared value, `TET SHARED <value> <amount>`, and the number of the last change.
 */
template <class Node> std::uint64_t share(Node& node, bricks::tet::Words& in, std::uint64_t now) {
    namespace shared = bricks::tet::shared;
    const auto* run = node.partial();
    auto* order = run && run->root() ? run->root()->order() : nullptr;
    const std::uint64_t last = order ? order->counted(shared::organizer) : 0;
    std::vector<shared::Part> parts;
    std::string operation;

    while (in >> operation) {
        if (operation == "after") {
            std::uint64_t number = 0;

            if (!(in >> number) || number != last)
                throw std::runtime_error("the organizer's last change is " + std::to_string(last));

            continue;
        }

        unsigned slot = 0;
        std::int32_t amount = 0;

        if ((operation != "set" && operation != "add") || !(in >> slot >> amount) || slot > 255)
            throw std::runtime_error("share takes set or add, a value's number and an amount");

        parts.push_back({.operation = operation == "set" ? shared::Operation::Set : shared::Operation::Add,
                         .slot = static_cast<std::uint8_t>(slot),
                         .amount = amount});
    }

    if (!parts.empty()) {
        warn([&] { return node.preview(parts, now); });
        return node.change(parts, now);
    }

    unsigned slot = 0;

    for (const auto& value : order ? order->values() : std::span<const shared::Value>{})
        printf("TET SHARED %u %ld\n", slot++, static_cast<long>(value.value));

    return last;
}

} // namespace corrections_console
