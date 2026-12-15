// The root's own writes to shared values on the lights-score test game (docs/full-root.md): the organizer's `off` and
// `on` each set the lights, a write of the root. At its last write number the root stops with `Error::Requests` before
// it keeps anything of the next event, also after a boot.

#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/partial/root_play.hpp"
#include "bricks/tet/partial/state_carrier.hpp"
#include "bricks/tet/radio/ack_batch.hpp"

#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <source_location>
#include <vector>

namespace bayou = bricks::tet::bayou;
namespace tet = bricks::tet;
namespace partial = bricks::tet::partial;
using bricks::tet::DeviceJournal;
using Bytes = std::vector<std::uint8_t>;
using Load = std::function<std::unique_ptr<bayou::SessionGame>()>;

namespace {

void require(bool ok, const char* what, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << what << '\n';
        std::abort();
    }
}

constexpr tet::DeviceId root_id = 1;

bayou::DeviceTime at(std::uint64_t ms) {
    return {.now = ms, .game = static_cast<std::uint32_t>(ms), .session = static_cast<std::uint32_t>(ms)};
}

/// The root's play over flash that outlives its restarts, which may make `limit` writes.
struct Root {
    std::unique_ptr<bayou::SessionGame> game;
    std::optional<DeviceJournal> journal;
    std::unique_ptr<partial::StateCarrier> carrier;
    tet::AckBatch acks;
    std::unique_ptr<partial::RootPlay> play;

    Root(const Load& load, esp_partition_t& flash, bool fresh, tet::shared::WriteNumber limit) {
        game = load();
        journal.emplace(&flash);

        if (fresh)
            require(journal->start_session(Bytes{1}), "a session starts");

        carrier = std::make_unique<partial::StateCarrier>([] { return std::uint64_t{5}; },
                                                          std::span<const partial::LvarTable::Slot>{},
                                                          partial::StateCarrier::Plan{});
        play = std::make_unique<partial::RootPlay>(*game, *journal, *carrier, acks);
        play->write_limit = limit;
        play->open(5, root_id);
    }

    /// Whether the input stopped the root with `Error::Requests`.
    bool stops(const char* input, std::uint64_t ms) {
        try {
            play->input(input, at(ms));
        } catch (const tet::HardError& error) {
            require(error.code() == tet::Error::Requests, "stops with Error::Requests");
            return true;
        }

        return false;
    }

    std::size_t records() const {
        std::size_t out = 0;
        journal->records([&](const DeviceJournal::Entry&, std::span<const std::uint8_t>, std::size_t) {
            ++out;
            return true;
        });
        return out;
    }
};

/// Three writes made, the fourth event stops the root and leaves its state, its values and its journal as they were.
void last_write(const Load& load) {
    esp_partition_t flash(64 * 4096);
    std::size_t records = 0;

    {
        Root root(load, flash, true, 3);
        require(root.play->order() != nullptr, "the lights are a shared value");
        require(!root.stops("off", 100) && !root.stops("on", 200) && !root.stops("off", 300), "three writes");
        require(root.play->order()->counted(root_id) == 3 && root.play->events() == 3, "counted, all three");
        records = root.records();
        const auto state = root.play->state();
        require(root.stops("on", 400), "the fourth stops the root");
        require(root.play->events() == 3 && root.play->state() == state && root.records() == records &&
                    root.play->order()->counted(root_id) == 3,
                "and keeps nothing of it");
    }

    Root again(load, flash, false, 3);
    require(again.play->events() == 3 && again.play->order()->counted(root_id) == 3 && again.records() == records,
            "a boot replays the three");
    require(again.stops("on", 500), "and stops at the fourth again");
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: root_writes_tests <lights-score/package.bin>");

    std::ifstream input(argv[1], std::ios::binary);
    const Bytes bytes{std::istreambuf_iterator<char>(input), {}};
    bricks::tet::MemoryFileStore library_files(64 * 4096);
    tet::Library library(library_files);
    const auto id = library.put(bytes);
    const auto index = tet::decode_package_index(library.package_source(id));
    const Load load = [&] {
        const auto class_index = *index.find_class("game");
        return bayou::load_class<bayou::SessionGame>(index, library.package_code(id), class_index,
                                                     index.adapter_range(class_index, "generic"),
                                                     bayou::SessionGame::arena_bytes);
    };

    last_write(load);
    std::cout << "root writes passed\n";
}
