#pragma once

#include "bricks/disnet/network.hpp"

#include <functional>
#include <span>
#include <vector>

namespace bricks::tet {

/**
 * @brief Sends `Node`'s frames by a bricks `Flood` router, for the measurements that still compare with it: a
 * neighbourhood frame with TTL 1, any other with its TTL. The router has no queue, so every frame is queued at once.
 */
template <class Router>
std::function<disnet::mesh::SendResult(const disnet::mesh::SendOptions&, std::span<const std::uint8_t>)>
flood_sender(Router& router, std::function<bool(std::span<const std::uint8_t>)> filter = {}) {
    return [&router, filter = std::move(filter)](const disnet::mesh::SendOptions& options,
                                                 std::span<const std::uint8_t> bytes) {
        if (!filter || filter(bytes)) {
            const auto ttl = options.kind == disnet::mesh::Kind::Neighborhood ? std::uint8_t{1} : options.ttl;
            router.send({.source = {},
                         .target = Router::broadcast_address(),
                         .source_seq = 0,
                         .payload = std::vector<std::uint8_t>(bytes.begin(), bytes.end())},
                        ttl);
        }

        return disnet::mesh::SendResult::Queued;
    };
}

} // namespace bricks::tet
