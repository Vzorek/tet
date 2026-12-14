#pragma once

#include "bricks/tet/linking.hpp"
#include "bricks/tet/words.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace bricks::tet {

namespace detail {

inline std::uint64_t read_hex_number(const std::string& word) {
    std::uint64_t out = 0;
    const auto* end = word.data() + word.size();
    const auto [at, error] = std::from_chars(word.data(), end, out, 16);

    if (word.empty() || error != std::errc{} || at != end)
        throw std::runtime_error("not a hexadecimal number: " + word);

    return out;
}

/// UTF-8 bytes as one word.
inline std::string hex_text(std::string_view text) {
    std::string out;

    for (const char byte : text)
        out += hex_number(static_cast<std::uint8_t>(byte), 2);

    return out.empty() ? "-" : out;
}

} // namespace detail

/**
 * @brief A root's console verbs for the classes the organizer stores on devices: `devices`, `classes`, `link`, `unlink` and
 * `blink` (docs/sessions.md has their formats). Answers nothing for any other.
 * @throws std::runtime_error For a malformed or refused one; nothing is changed then.
 */
template <class Node>
std::optional<std::string> linking_command(Node& node, std::string_view command, std::uint64_t now_ms) {
    Words in(command);
    std::string verb, word;
    in >> verb;

    const auto word_or_dash = [](const std::string& text) { return text.empty() ? std::string("-") : text; };
    const auto answer = [&](const std::string& text) { return "TET OK " + verb + " " + text; };

    if (verb == "devices") {
        std::string extra;

        if (!(in >> word) || in >> extra)
            throw std::runtime_error("devices takes one index");

        const auto index = detail::read_hex_number(word);
        const auto devices = node.listed_devices();
        const auto head = detail::hex_number(devices.size()) + " " + detail::hex_number(node.current_setup(), 4) +
                          " " + (node.started() ? "1" : "0") + " ";

        if (index >= devices.size())
            return answer(head + "0");

        const auto& device = devices[static_cast<std::size_t>(index)];
        const auto place = device.place.value_or(Notes::Place{});
        const auto heard = device.heard_ms && *device.heard_ms <= now_ms
                               ? detail::hex_number(now_ms - *device.heard_ms)
                               : std::string("-");
        std::string guest = "- - - - -";
        const auto marker = device.marker ? detail::hex_number(device.marker->colour) + " " +
                                                detail::hex_number(device.marker->marking)
                                          : std::string("- -");

        if (const auto& card = device.guest) {
            const auto label = card->label ? detail::hex_number(card->label->colour) + " " +
                                                 detail::hex_number(card->label->marking)
                                           : std::string("- -");
            guest = detail::hex_number(card->id, 12) + " " + word_or_dash(card->class_name) + " " + label + " " +
                    detail::hex_number(now_ms - std::min(now_ms, card->heard_ms));
        }

        return answer(head + detail::hex_number(device.id, 12) + " " + std::string(name(device.state)) + " " +
                      word_or_dash(device.class_name) + " " + word_or_dash(device.type) + " " + heard + " " +
                      word_or_dash(device.name) + " " + detail::hex_text(place.map) + " " +
                      detail::hex_number(place.x) + " " + detail::hex_number(place.y) + " " +
                      detail::hex_text(device.nickname) + " " + guest + " " + marker);
    }

    if (verb == "classes") {
        std::optional<std::string> type;
        std::string list;

        if (in >> word)
            type = word;

        for (const auto& name : node.linkable_classes(type))
            list += (list.empty() ? "" : ",") + name;

        return answer(word_or_dash(type.value_or("")) + " " + word_or_dash(list));
    }

    if (verb != "link" && verb != "unlink" && verb != "blink")
        return std::nullopt;

    std::string class_name;

    if (verb == "link")
        in >> class_name;

    std::vector<DeviceId> devices;

    while (in >> word)
        devices.push_back(detail::read_hex_number(word));

    if (devices.empty())
        throw std::runtime_error(verb == "link" ? "link takes a class and devices" : verb + " takes devices");

    if (verb == "blink") {
        node.blink(devices);
        return answer(detail::hex_number(devices.size()));
    }

    node.link(devices, class_name, now_ms);
    return answer(detail::hex_number(devices.size()));
}

} // namespace bricks::tet
