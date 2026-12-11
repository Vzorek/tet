#include "bricks/tet/bayou_journal.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace bricks::tet::test;
using bricks::chronicler::Chronicler;
using bricks::tet::BayouJournal;

constexpr std::size_t origins = 2;
constexpr std::size_t records_per_origin = 3;
constexpr std::uint8_t record_tag = 1;
constexpr std::uint8_t ack_tag = 2;
constexpr std::uint8_t padding_tag = 3;
using Bytes = std::span<const std::uint8_t>;
using Record = std::array<std::uint8_t, 4>;
using Table = std::array<std::uint8_t, origins * records_per_origin>;

struct Publish {
    std::uint8_t sequence;
    std::uint8_t value;
};
struct Retry {
    std::uint8_t sequence;
};

// Test-only replication model. Schwi, Disnet Flood and Chronicler are real;
// the fixed contribution table and record/ACK messages are fixture protocol.
struct Resident {
    std::uint8_t origin;
    esp_partition_t flash{8 * 4096};
    std::unique_ptr<Chronicler> storage;
    std::unique_ptr<BayouJournal> journal;
    SchwiTransport transport;
    Router router;
    Table values{};
    std::array<bool, records_per_origin> acknowledged{};
    std::size_t received_duplicates = 0;
    std::size_t refused_records = 0;
    std::size_t recovered_checkpoints = 0;
    std::size_t recovered_records = 0;
    std::size_t sent_packets = 0;

    explicit Resident(std::uint8_t index)
        : origin(index), transport(SchwiAddress{.value = static_cast<std::uint8_t>(index + 1)}), router(transport) {
        restart_application();
        router.register_callback([this](Packet packet) { receive(packet); });
        transport.register_callback([this](Packet packet) { router.handle_packet(packet); });
    }

    static bool valid_id(std::uint8_t source, std::uint8_t sequence) {
        return source < origins && sequence > 0 && sequence <= records_per_origin;
    }

    static std::size_t index(std::uint8_t source, std::uint8_t sequence) {
        return static_cast<std::size_t>(source) * records_per_origin + sequence - 1;
    }

    static bool valid_record(Bytes record) {
        return record.size() == Record{}.size() && record[0] == record_tag && valid_id(record[1], record[2]) &&
               record[3] != 0;
    }

    unsigned total() const {
        unsigned result = 0;
        for (auto value : values)
            result += value;

        return result;
    }

    void restart_application() {
        journal.reset();
        storage.reset();
        values.fill(0);
        acknowledged.fill(false);
        recovered_checkpoints = 0;
        recovered_records = 0;
        storage = std::make_unique<Chronicler>(Chronicler::load_or_create(&flash, 1, false));
        journal = std::make_unique<BayouJournal>(
            *storage, BayouJournal::Limits{.max_record_bytes = 1800, .max_checkpoint_bytes = Table{}.size()});
        journal->recover([this](bool checkpoint, Bytes bytes) {
            require(!bytes.empty(), "test journal never writes empty records");
            if (checkpoint) {
                require(bytes.size() == values.size(), "checkpoint must contain the full fixed table");
                std::copy(bytes.begin(), bytes.end(), values.begin());
                ++recovered_checkpoints;
            } else if (bytes[0] != padding_tag) {
                require(valid_record(bytes), "recovered a malformed contribution");
                auto& slot = values[index(bytes[1], bytes[2])];
                require(slot == 0 || slot == bytes[3], "conflicting durable record");
                slot = bytes[3];
                ++recovered_records;
            }
        });
    }

    void send(Bytes bytes) {
        require(bytes.size() <= 16 && bytes.size() <= Router::max_payload_size, "test record must fit a datagram");
        ++sent_packets;
        router.send({.source = {},
                     .target = SchwiAddress{.value = static_cast<std::uint8_t>(origins - origin)},
                     .source_seq = 0,
                     .payload = {bytes.begin(), bytes.end()}},
                    1);
    }

    void publish(const Publish& event) {
        const Record record{record_tag, origin, event.sequence, event.value};
        require(valid_record(record), "invalid local contribution");
        auto& slot = values[index(origin, event.sequence)];
        require(slot == 0, "test must use a fresh local identity");
        journal->append(record);
        slot = event.value;
        send(record);
    }

    void retry(std::uint8_t sequence) {
        require(valid_id(origin, sequence), "invalid retry identity");
        const auto value = values[index(origin, sequence)];
        require(value != 0, "can only retry a durable local record");
        send(Record{record_tag, origin, sequence, value});
    }

    void receive(const Packet& packet) {
        const Bytes bytes = packet.payload;
        if (bytes.size() == 3 && bytes[0] == ack_tag && bytes[1] == origin && valid_id(bytes[1], bytes[2])) {
            acknowledged[bytes[2] - 1] = true;
            return;
        }

        if (!valid_record(bytes) || bytes[1] == origin)
            return;

        auto& slot = values[index(bytes[1], bytes[2])];
        if (slot != 0) {
            require(slot == bytes[3], "duplicate has conflicting contribution");
            ++received_duplicates;
        } else {
            try {
                journal->append(bytes);
            } catch (const std::exception&) {
                ++refused_records;
                return;
            }

            slot = bytes[3];
        }

        send(std::array<std::uint8_t, 3>{ack_tag, bytes[1], bytes[2]});
    }

    void fill_until_refused() {
        const auto append_padding = [this](Bytes padding, std::size_t limit) {
            for (std::size_t count = 0; count < limit; ++count) {
                try {
                    journal->append(padding);
                } catch (const std::runtime_error& error) {
                    require(std::string_view(error.what()).find("full") != std::string_view::npos,
                            "only ordinary capacity exhaustion may stop filling");
                    return count;
                }
            }

            require(false, "bounded journal must eventually refuse uncovered records");
            return limit;
        };

        std::array<std::uint8_t, 1800> padding{};
        padding[0] = padding_tag;
        require(append_padding(padding, 64) > 0, "journal must accept at least one padding record");
        // A small incoming contribution could still fit in the active sector.
        append_padding(Record{padding_tag, 0, 0, 0}, 512);
    }
};

struct Field {
    using Handle = schwi::TypedDeviceHandle<std::unique_ptr<Resident>>;

    schwi::Simulation simulation{{.radio = {
                                      .rssi_from_distance = [](double distance) { return -30.0 - distance; },
                                      .reachability_threshold = -36.0,
                                      .delivery_delay = 2ms,
                                  }}};
    std::vector<Handle> nodes;

    Field() {
        const auto type = simulation.add_device_class(
            [next = std::uint8_t{0}]() mutable { return std::make_unique<Resident>(next++); },
            schwi::on<Publish>([](schwi::Context& ctx, std::unique_ptr<Resident>& resident, const Publish& event) {
                resident->transport.bind(ctx);
                resident->publish(event);
            }),
            schwi::on<Retry>([](schwi::Context& ctx, std::unique_ptr<Resident>& resident, const Retry& event) {
                resident->transport.bind(ctx);
                resident->retry(event.sequence);
            }),
            schwi::on<schwi::PacketReceived>(
                [](schwi::Context& ctx, std::unique_ptr<Resident>& resident, const schwi::PacketReceived& event) {
                    resident->transport.bind(ctx);
                    resident->transport.handle_radio_receive(event.payload);
                }));
        for (std::size_t index = 0; index < origins; ++index)
            nodes.push_back(simulation.add_device(type));

        simulation.set_position(nodes[0], {.x = 0.0, .y = 0.0});
        partition(false);
    }

    void partition(bool disconnected) {
        simulation.set_position(nodes[1], {.x = disconnected ? 50.0 : 5.0, .y = 0.0});
    }

    Resident& resident(std::size_t index) {
        return *simulation.state(nodes[index]);
    }

    template <typename Event> void at(std::chrono::milliseconds time, std::size_t node, Event event) {
        simulation.at(time, nodes[node], std::move(event));
    }

    void run(std::chrono::milliseconds time) {
        simulation.run_until(schwi::Simulation::TimePoint{time});
    }
};

void partition_restart_and_reordered_retries() {
    Field field;
    field.partition(true);
    field.at(1ms, 0, Publish{.sequence = 1, .value = 2});
    field.at(1ms, 1, Publish{.sequence = 1, .value = 3});
    field.run(5ms);
    auto& left = field.resident(0);
    auto& right = field.resident(1);
    require(left.total() == 2 && right.total() == 3, "partitioned contributions must stay independent");
    require(!left.acknowledged[0] && !right.acknowledged[0], "partition must block acknowledgements");

    left.journal->checkpoint(left.values);
    field.at(6ms, 0, Publish{.sequence = 2, .value = 5});
    field.run(10ms);
    const auto flash_before = left.flash.bytes;
    left.restart_application();
    require(left.flash.bytes == flash_before, "recovery must leave flash unchanged");
    require(left.total() == 7 && left.recovered_checkpoints == 1 && left.recovered_records == 1,
            "restart must restore the latest checkpoint and just its suffix");

    field.partition(false);
    field.at(11ms, 0, Retry{.sequence = 2});
    field.at(12ms, 1, Retry{.sequence = 1});
    field.run(15ms);
    require(right.values[Resident::index(0, 1)] == 0 && right.values[Resident::index(0, 2)] == 5,
            "the later retry must arrive before the first contribution");
    field.at(16ms, 0, Retry{.sequence = 1});
    field.at(17ms, 0, Retry{.sequence = 2});
    field.run(22ms);
    require(left.total() == 10 && right.total() == 10 && left.values == right.values,
            "partitioned replicas must converge without counting duplicate records");
    require(right.received_duplicates == 1, "fresh radio retry must reach application deduplication");
    require(left.acknowledged[0] && left.acknowledged[1] && right.acknowledged[0],
            "every durable contribution must be acknowledged after reconnection");

    right.restart_application();
    require(right.values == left.values && right.recovered_records == 3,
            "an acknowledged contribution must survive a receiver restart");
}

void capacity_refusal_never_acknowledges() {
    Field field;
    auto& receiver = field.resident(1);
    receiver.fill_until_refused();
    field.at(1ms, 0, Publish{.sequence = 1, .value = 9});
    field.run(7ms);
    require(receiver.refused_records == 1 && receiver.total() == 0,
            "a full journal must refuse the incoming contribution without applying it");
    require(!field.resident(0).acknowledged[0] && receiver.sent_packets == 0,
            "a refused contribution must never produce a successful ACK");
    receiver.restart_application();
    require(receiver.total() == 0, "a refused contribution must not reappear after restart");

    receiver.journal->checkpoint(receiver.values);
    field.at(8ms, 0, Retry{.sequence = 1});
    field.run(14ms);
    require(receiver.total() == 9 && field.resident(0).acknowledged[0],
            "a checkpoint must permit a later durable retry and acknowledgement");
    receiver.restart_application();
    require(receiver.total() == 9, "retry acknowledgement must survive restart");
}
} // namespace

int main() {
    partition_restart_and_reordered_retries();
    capacity_refusal_never_acknowledges();
}
