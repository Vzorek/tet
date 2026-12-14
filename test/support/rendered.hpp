#pragma once

#include "bricks/tet/game/js_game.hpp"
#include "bricks/tet/render_api.hpp"

#include <memory>
#include <string>

namespace bricks::tet::test {

/**
 * The text a game's device adapter sets in one render (`text`, the API every device type has), with a board of that
 * alone bound; empty if it set none.
 */
template <class Game, class State>
std::string rendered(Game& game, const State& state, bayou::DeviceTime time = {}) {
    auto text = std::make_shared<std::string>();
    game.bind([text](RenderApi& api) { api.method("text", [text](std::string shown) { *text = std::move(shown); }); });
    game.render(state, time);
    return *text;
}

/// What a node's render sets as text when it renders now, its hardware a `RecordingHardware`; empty if none.
template <class Node> std::string render_text(Node& node, std::uint64_t local_ms) {
    node.render(local_ms);
    return node.hardware()._shown.value_or("");
}

} // namespace bricks::tet::test
