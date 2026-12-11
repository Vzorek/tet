#pragma once

#include "bricks/tet/words.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace bricks::tet {

/**
 * @brief A root's console verbs for the game's runtime params, `params` and `param`
 * (tet/docs/scoped-setup.md#runtime-params has their formats). Answers nothing for any other.
 * @throws std::runtime_error For a malformed or refused one; nothing is changed then.
 */
template <class Node>
std::optional<std::string> params_command(Node& node, std::string_view command, std::uint64_t now_ms) {
    Words in(command);
    std::string verb, name;
    in >> verb;

    if (verb != "params" && verb != "param")
        return std::nullopt;

    if (verb == "params") {
        std::size_t index = 0;

        if (!(in >> index))
            throw std::runtime_error("params takes one index, in decimal");

        const auto params = node.params(now_ms);
        auto answer = "TET OK params " + std::to_string(params.size());

        if (index < params.size()) {
            const auto& param = params[index];
            answer += " " + param.name + " " + std::to_string(param.value) + " " + std::to_string(param.bounds.min) +
                      " " + std::to_string(param.bounds.max);
        }

        return answer;
    }

    std::uint32_t value = 0;

    if (!(in >> name >> value))
        throw std::runtime_error("param takes a name and a value, in decimal");

    node.change(name, value, now_ms);
    return "TET OK param " + name + " " + std::to_string(value);
}

} // namespace bricks::tet
