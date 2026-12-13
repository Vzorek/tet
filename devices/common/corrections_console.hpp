#pragma once

#include "bricks/tet/guests/card.hpp"
#include "bricks/tet/partial/corrections.hpp"
#include "bricks/tet/partial/invariants.hpp"
#include "bricks/tet/words.hpp"

#include <charconv>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

/// A root's console commands for provisioning and the organizer's corrections
/// (docs/sessions.md, docs/full-root.md) and changes of shared values
/// (docs/full-root.md), shared by the devices. Those also tests use print as `print` does.
namespace corrections_console {

/// Prints one line per game invariant that `preview()` says a change would break, `TET INVARIANT invariant "<name>" ...`:
/// a warning, the change is made all the same (docs/full-root.md).
template <class Preview, class Print = decltype(&printf)> void warn(Preview&& preview, Print&& print = printf) {
    try {
        for (const auto& violation : preview())
            print("TET INVARIANT %s\n", bricks::tet::partial::Invariants::describe(violation).c_str());
    } catch (const std::runtime_error& error) {
        print("TET INVARIANT not checked: %s\n", error.what());
    }
}

/**
 * A number of a console command, decimal or, if `hex`, with `0x` hexadecimal, at most `most`.
 * @throws std::runtime_error If it is anything else, or more, naming `what`.
 */
inline std::uint64_t number(std::string_view text, std::uint64_t most, const char* what, bool hex = true) {
    int base = 10;

    if (hex && (text.starts_with("0x") || text.starts_with("0X"))) {
        text.remove_prefix(2);
        base = 16;
    }

    std::uint64_t out = 0;
    const auto* end = text.data() + text.size();
    const auto [at, error] = std::from_chars(text.data(), end, out, base);

    if (text.empty() || error != std::errc{} || at != end || out > most)
        throw std::runtime_error(std::string(what) + " is a number up to " + std::to_string(most));

    return out;
}

/**
 * `correct <mac> <code>[:<key>] <value> ...`, the rest of `in` after the mac: absolute values; answers its number
 * after the invariants it would break (`warn`). A code or key is decimal or `0x` hexadecimal, a value decimal; a
 * malformed pair refuses the whole correction.
 */
template <class Node, class Print = decltype(&printf)>
std::uint64_t correct(Node& node, std::uint64_t device, bricks::tet::Words& in, std::uint64_t now,
                      Print&& print = printf) {
    constexpr std::uint64_t u32 = UINT32_MAX;
    std::vector<bricks::tet::partial::Correction::Write> writes;

    for (std::string field; in >> field;) {
        std::string word;

        if (!(in >> word))
            throw std::runtime_error("correct takes <code>[:<key>] <value> pairs: " + field + " has no value");

        const std::string_view text = field;
        const auto colon = text.find(':');
        const auto key = colon == std::string_view::npos ? 0 : number(text.substr(colon + 1), u32, "a key");
        writes.push_back({.code = static_cast<std::uint32_t>(number(text.substr(0, colon), u32, "a code")),
                          .key = static_cast<std::uint32_t>(key),
                          .value = number(word, UINT64_MAX, "a value", false)});
    }

    warn([&] { return node.preview(device, writes, now); }, print);
    return node.correct(device, writes, now);
}

/// `label <colour> <marking>`, the rest of `in`: labels each card read next (decimal, at most 255 and 65535); `label off`
/// ends it.
template <class Node> void label(Node& node, bricks::tet::Words& in) {
    std::string colour;
    std::string marking;
    in >> colour;

    if (colour == "off") {
        node.label(std::nullopt);
        return;
    }

    if (!(in >> marking))
        throw std::runtime_error("label takes a colour and a marking, or off");

    node.label(bricks::tet::bayou::CardLabel{.colour = static_cast<std::uint8_t>(number(colour, 255, "a colour", false)),
                                            .marking = static_cast<std::uint16_t>(number(marking, 65535, "a marking", false))});
}

/// `provision on|off`, the rest of `in`: into provisioning from a pause, or out of it back to the pause
/// (docs/sessions.md).
template <class Node> void provision(Node& node, bricks::tet::Words& in, std::uint64_t now) {
    std::string mode;
    in >> mode;

    if (mode != "on" && mode != "off")
        throw std::runtime_error("provision takes on or off");

    node.provision(mode == "on", now);
}

/// `corrections`: one line per correction of the session, `TET CORRECTION <number> <mac> <status>`; answers the count.
template <class Node, class Print = decltype(&printf)> std::uint64_t list(const Node& node, Print&& print = printf) {
    const auto* session = node.partial();
    const auto* root = session ? session->root() : nullptr;
    constexpr const char* statuses[] = {"pending", "delivered", "undelivered", "sent"};
    std::uint64_t count = 0;

    for (const auto& entry :
         root ? root->corrections().entries() : std::span<const bricks::tet::partial::Corrections::Entry>{}) {
        print("TET CORRECTION %lu %012llx %s\n", static_cast<unsigned long>(entry.correction.number),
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
template <class Node, class Print = decltype(&printf)>
std::uint64_t share(Node& node, bricks::tet::Words& in, std::uint64_t now, Print&& print = printf) {
    namespace shared = bricks::tet::shared;
    const auto* session = node.partial();
    auto* order = session && session->root() ? session->root()->order() : nullptr;
    const std::uint64_t last = order ? order->counted(shared::organizer) : 0;
    std::vector<shared::Part> parts;
    std::string operation;

    while (in >> operation) {
        if (operation == "after") {
            std::string number;

            // In hexadecimal, as it was answered.
            if (!(in >> number) || std::stoull(number, nullptr, 16) != last)
                throw std::runtime_error("the organizer made another change since");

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
        warn([&] { return node.preview(parts, now); }, print);
        return node.change(parts, now);
    }

    unsigned slot = 0;

    for (const auto& value : order ? order->values() : std::span<const shared::Value>{})
        print("TET SHARED %u %ld\n", slot++, static_cast<long>(value.value));

    return last;
}

/**
 * `conflicts`: one line for each event whose condition did not hold where it happened (its format is in
 * docs/console.md); `conflicts apply|dismiss <mac> <time>` decides about one. Answers
 * how many are undecided.
 */
template <class Node, class Print = decltype(&printf)>
std::uint64_t conflicts(Node& node, bricks::tet::Words& in, std::uint64_t now, Print&& print = printf) {
    namespace shared = bricks::tet::shared;
    std::string verb, device;

    if (in >> verb) {
        bricks::tet::DeviceId id = 0;
        std::uint32_t when = 0;
        std::string more;
        in >> device >> when;
        const auto* end = device.data() + device.size();
        const auto [at, error] = std::from_chars(device.data(), end, id, 16);

        if ((verb != "apply" && verb != "dismiss") || !in || error != std::errc{} || at != end || in >> more)
            throw std::runtime_error("conflicts takes nothing, or apply or dismiss, a device and a time");

        node.decide(id, when,
                    verb == "apply" ? shared::Decision::Apply : shared::Decision::Dismiss, now);
    }

    const auto* session = node.partial();
    auto* order = session && session->root() ? session->root()->order() : nullptr;

    if (!order)
        return 0;

    if (verb.empty()) {
        const auto session_time = node.device().session_time(now);
        constexpr const char* severities[] = {"auto", "high", "low"};

        order->list([&](bricks::tet::DeviceId id, const shared::Entry& entry, const std::vector<std::int32_t>& fixed) {
            // What its merge, once applied, would make of the values that would change.
            std::string fix;
            const auto now = order->values();

            for (std::size_t slot = 0; slot < fixed.size(); ++slot) {
                if (fixed[slot] != now[slot].value)
                    fix += (fix.empty() ? "" : ",") + std::to_string(slot) + ":" + std::to_string(fixed[slot]);
            }

            if (fix.empty())
                fix = fixed.empty() ? "-" : "same";

            const auto* of = session->views() ? session->views()->device(id) : nullptr;
            print("TET CONFLICT %012llx %lu %lu %u %u %u %s %ld %s %s %s %s\n", static_cast<unsigned long long>(id),
                   static_cast<unsigned long>(entry.when),
                   static_cast<unsigned long>(session_time > entry.when ? session_time - entry.when : 0),
                   static_cast<unsigned>(of ? of->class_index : session->class_index()), static_cast<unsigned>(entry.event),
                   static_cast<unsigned>(entry.slot),
                   shared::at_least(entry.operation) ? "atLeast" : "atMost",
                   static_cast<long>(entry.amount), severities[static_cast<std::size_t>(entry.application)],
                   entry.merges ? "merge" : "none",
                   !entry.merged ? "open" : entry.failed ? "merged" : "unneeded", fix.c_str());
        });
    }

    return order->conflicts();
}

} // namespace corrections_console
