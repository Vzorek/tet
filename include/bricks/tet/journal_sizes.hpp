#pragma once

#include "bricks/tet/root_type.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <string_view>

/**
 * The journals of each board, as its `devices/<board>/partitions.csv` sizes them, and of a root on a computer: what the
 * simulator gives each simulated device, and what `tet test --explore` measures a device's bytes an hour against
 * (docs/storage.md). `tooling/test/tooling.test.mjs` compares them with the partition tables.
 */
namespace bricks::tet::journal_sizes {

struct Board {
    std::string_view _name;
    std::size_t _device; ///< `tet_journal`, the device's own.
    std::size_t _root;   ///< `tet_root_journal`, kept while it is the root.
};

inline constexpr std::array<Board, 6> boards{{
    {"semaphore", 0x90000, 0xD0000},
    {"logic-v2.0", 0x90000, 0xD0000},
    {"logic-v2.1", 0x90000, 0xD0000},
    {"robodeck", 0x90000, 0xD0000},
    {"rg_box", 0x90000, 0x90000},
    {"s3-root", 0x100000, 0x9E0000},
}};

/// The journal file of a root on a computer (`ComputerRoot::Config::journal_bytes`, docs/full-root.md#on-a-computer).
inline constexpr std::size_t computer = 32 * 1024 * 1024;

constexpr const Board* board(std::string_view device_type) {
    for (const auto& item : boards) {
        if (item._name == device_type)
            return &item;
    }

    return nullptr;
}

/**
 * The journal of a device of `device_type`: the root's journal if it is the `root` of a game that requires `required`,
 * else its own. A full root runs alone only on an `s3-root`; on another board it runs on a computer, with that board as
 * its gateway. A device type that is no board, as `generic` or one a game names, has the smallest journal of the boards
 * it could be.
 */
constexpr std::size_t journal_bytes(std::string_view device_type, bool root, RootType required) {
    const auto* const found = board(device_type);
    const auto smallest = [](auto of) {
        std::size_t least = of(boards.front());
        for (const auto& item : boards)
            least = std::min(least, of(item));
        return least;
    };

    if (!root)
        return found ? found->_device : smallest([](const Board& item) { return item._device; });

    if (required != RootType::Full)
        return found ? found->_root : smallest([](const Board& item) { return item._root; });

    if (!found || found->_name == "s3-root")
        return std::min(board("s3-root")->_root, computer);

    return computer;
}

} // namespace bricks::tet::journal_sizes
