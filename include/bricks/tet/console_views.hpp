#pragma once

#include "bricks/tet/partial/encounter_log.hpp"
#include "bricks/tet/wire.hpp"
#include "bricks/tet/words.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <concepts>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace bricks::tet {

/// A reply of the console, its numbers hexadecimal: without `std::ostringstream`, as `Words`.
struct Reply {
    std::string text;

    Reply& operator<<(std::string_view more) {
        text += more;
        return *this;
    }

    Reply& operator<<(char more) {
        text += more;
        return *this;
    }

    Reply& operator<<(std::unsigned_integral auto number) {
        std::array<char, 16> digits{};
        return *this << std::string_view(digits.data(), std::to_chars(digits.data(), digits.data() + digits.size(), number, 16).ptr);
    }
};

/**
 * Read-only bounded console queries of a full root's views, for the organizer's live view (docs/console.md,
 * docs/admin-internals.md). `session` is the root's partial session (`Node::partial()`), null when none is loaded; `root` is
 * the root's own id. Answers nothing for a command that is not one of them; throws for a malformed one or when no
 * full root's views are loaded: no session, or a partial root. All numbers are hexadecimal; an ID, a MAC or a card's, has
 * 12 digits. A reply is at most about 3 KiB: the longest is
 * `fields` for 64 fields with 64-bit ranges (64 × 45 bytes); a `device` reply holds at most 256 state bytes of values
 * (about 0.7 KiB), an `encounters` reply 16 entries (about 1.1 KiB).
 *
 * - `device INDEX`: `TET OK device COUNT ID CLASS KIND ADMITTED HEARD BROKEN VALUES`. Index 0 is the root's own class
 *   (kind `root`), then every device of the views in the order the root added them (`member` or `guest`). COUNT is
 *   the devices in all; an index past them answers `TET OK device COUNT 0`. HEARD is how many ms ago the root last
 *   heard it (`PartialSession::heard`), `-` if not since boot. VALUES are the class's values in `Game::value` order,
 *   comma-separated; `-` for none.
 * - `fields CLASS`: `TET OK fields CLASS FIELDS COMPONENTS LIST`, a scalar field per item `code.scope.min.max`, then an
 *   own LVar component per item `code.kind.slot`; `-` for none. Only for a class whose game the root has loaded.
 * - `encounters SINCE`: `TET OK encounters NEWEST OLDEST LIST`, at most 16 entries numbered after SINCE, each
 *   `number.device.neighbor.kind.made`, kind `e` enter, `l` leave or `v` visit (`partial::EncounterLog`); `-` for none.
 */
template <class Run>
std::optional<std::string> views_query(const Run* session, std::uint64_t root, std::string_view command,
                                       std::uint64_t now_ms) {
    Words input(command);
    std::string verb, argument, extra;
    input >> verb;

    if (verb != "device" && verb != "fields" && verb != "encounters")
        return std::nullopt;

    if (!(input >> argument) || input >> extra)
        throw std::runtime_error(verb + " requires one argument");

    std::uint64_t number = 0;
    const auto [end, error] = std::from_chars(argument.data(), argument.data() + argument.size(), number, 16);

    if (error != std::errc{} || end != argument.data() + argument.size())
        throw std::runtime_error("invalid query argument");

    const auto* views = session ? session->views() : nullptr;

    if (!views || !session->root())
        throw std::runtime_error(
            "no full root's views are loaded (none without a session, or under a partial root)");

    Reply out;
    out << "TET OK " << verb << ' ';
    // A device's id, a MAC or a card's, at its 12 digits (docs/console.md).
    const auto mac = [](std::uint64_t id) { return detail::hex_number(id, 12); };

    if (verb == "encounters") {
        const auto& log = views->encounters();
        out << log.newest() << ' ' << log.oldest() << ' ';
        const auto first = std::max<std::uint64_t>(number + 1, log.oldest());
        const auto last = std::min<std::uint64_t>(log.newest(), first + 15);
        constexpr char kinds[] = {'e', 'l', 'v'};

        if (log.newest() == 0 || first > last)
            out << '-';

        for (auto i = first; log.newest() != 0 && i <= last; ++i) {
            const auto& entry = log.at(static_cast<std::uint32_t>(i));
            out << (i == first ? "" : ",") << entry.number << '.' << mac(entry.device) << '.' << mac(entry.neighbor) << '.'
                << kinds[static_cast<std::size_t>(entry.kind)] << '.' << entry.made;
        }

        return out.text;
    }

    const auto game_of = [&](std::size_t class_index) {
        return class_index == session->class_index() ? session->game() : views->loaded(class_index);
    };

    if (verb == "fields") {
        const auto* game = game_of(number);

        if (!game)
            throw std::runtime_error("no device of that class");

        out << number << ' ' << game->field_count() << ' ' << game->component_count() << ' ';

        if (game->field_count() + game->component_count() == 0)
            out << '-';

        for (std::size_t i = 0; i < game->field_count(); ++i) {
            const auto field = game->field(i);
            out << (i ? "," : "") << field.code << '.' << static_cast<unsigned>(field.scope) << '.' << field.min << '.'
                << field.max;
        }

        for (std::size_t i = 0; i < game->component_count(); ++i) {
            const auto component = game->component(i);
            out << (i || game->field_count() ? "," : "") << component.code << '.'
                << static_cast<unsigned>(component.kind) << '.' << component.slot;
        }

        return out.text;
    }

    const auto devices = views->devices();
    out << devices.size() + 1 << ' ';

    if (number > devices.size()) {
        out << '0';
        return out.text;
    }

    const auto values = [&](const auto& game, const auto& state) {
        const auto count = game.field_count() + game.component_count();

        if (count == 0)
            out << '-';

        for (std::size_t i = 0; i < count; ++i)
            out << (i ? "," : "") << game.value(state, i);
    };

    if (number == 0) {
        out << mac(root) << ' ' << session->class_index() << " root 0 0 0 ";
        values(*session->game(), session->root()->state());
        return out.text;
    }

    const auto& device = *devices[number - 1];
    const auto heard = session->heard(device.id);
    out << mac(device.id) << ' ' << device.class_index << ' ' << (device.owner ? "member " : "guest ") << device.admitted
        << ' ';

    if (heard && *heard <= now_ms)
        out << now_ms - *heard;
    else
        out << '-';

    out << ' ' << static_cast<unsigned>(!device.broken.empty()) << ' ';
    values(*views->loaded(device.class_index), device.view->actual());
    return out.text;
}

} // namespace bricks::tet
