// Measurements for shared values (docs/full-root.md), taken before they
// were built. Devices run tet's real radio sources over ns-3's
// ESP-NOW MAC and PHY (CSMA, collisions, hidden terminals, frame-size dependent loss): the `Airtime` token bucket, the
// `StateCarrier` (beacon plus LVar news and rotation, the gossip the design builds on), the `Uplink` and the root's
// `AckBatch`, all through disnet's `Flood`. What the runtime has no code for is a model, named as such: the events the
// uplink carries (12 B each), the register and cache adverts (fixed sizes and periods), a filler that spends every
// token left (to load the channel to a given budget), the root's vector flood and redundant rebroadcast.
//
// Usage: shared_state_measurements <experiment> [seed...]
//   channel     occupancy and collision loss, 50 and 100 devices, dense and spread, play load and full budgets
//   size        reception against distance for frames of 80, 280, 650 and 1,460 bytes with nobody else sending
//   gossip      update latency to the origin's component, advertisement period 1, 2 and 4 s, with reboots
//   reconnect   convergence after a partition, with and without the root's vector flood
//   flood       Flood delivery at 4-6 hops, single and redundant rebroadcast
//   sizes       entry encoding and the root's tables, from the real types (no radio)
// Each prints one line per run, prefixed by the experiment, then a summary. Seeds default to 1 2 3.

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/partial/frames.hpp"
#include "bricks/tet/partial/lvar_table.hpp"
#include "bricks/tet/partial/state_carrier.hpp"
#include "bricks/tet/radio/ack_batch.hpp"
#include "bricks/tet/radio/frames.hpp"
#include "bricks/tet/radio/per_device.hpp"
#include "bricks/tet/radio/uplink.hpp"
#include "support/schwi_common.hpp"

#include "bricks/schwi/ns3_radio.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <random>
#include <string>
#include <unordered_set>
#include <vector>

#include <malloc.h>

/// Live heap bytes, for `sizes` (glibc's usable sizes, so allocator rounding is counted).
std::size_t live_heap = 0;

void* operator new(std::size_t bytes) {
    void* p = std::malloc(bytes ? bytes : 1);

    if (!p)
        throw std::bad_alloc();

    live_heap += malloc_usable_size(p);
    return p;
}

void operator delete(void* p) noexcept {
    if (p)
        live_heap -= malloc_usable_size(p);

    std::free(p);
}

void operator delete(void* p, std::size_t) noexcept {
    operator delete(p);
}

namespace {

namespace tet = bricks::tet;
namespace partial = bricks::tet::partial;
using bricks::tet::test::air_us;
using bricks::tet::test::Packet;
using bricks::tet::test::require;
using bricks::tet::test::SchwiAddress;
using bricks::tet::test::SchwiTransport;
namespace schwi = bricks::schwi;
using namespace std::chrono_literals;
using Ms = std::chrono::milliseconds;

/// The radio of flag race's `area --ns3`: 20 dBm, log-distance path loss with exponent 4.7 and Rayleigh fading, fitted to
/// an estimate that boards reliably reach 5-15 m (150 B frames: 97 % at 10 m, 84 % at 15 m, 46 % at 20 m).
constexpr double tx_power_dbm = 20.0, path_loss_exponent = 4.7, fading_m = 1.0;

/// The firmware's headers around a tet frame are disnet's 16-byte `EspNow` and 7-byte `Flood`; the test transport's are 6
/// and 2 bytes. Frames are padded by the difference so that they take the firmware's airtime and see its loss.
constexpr std::size_t header_pad = (16 + 7) - (6 + 2);

/// Size classes of the frames on air (Schwi payload bytes, padding included), for the loss calibration.
constexpr std::array<std::size_t, 4> bucket_probe{80, 280, 650, 1460};
constexpr std::size_t buckets = bucket_probe.size();

std::size_t bucket(std::size_t raw) {
    return raw < 150 ? 0 : raw < 400 ? 1 : raw < 900 ? 2 : 3;
}

constexpr std::uint64_t mac(std::size_t index) {
    return 0x02'00'00'00'00'00ULL + index + 1;
}

double percentile(std::vector<double> values, double p) {
    if (values.empty())
        return NAN;

    std::sort(values.begin(), values.end());
    const auto at = static_cast<std::size_t>(std::ceil(p * static_cast<double>(values.size()))) - 1;
    return values[std::min(at, values.size() - 1)];
}

/// The firmware queues at most this many frames between two loops and drops the rest (`max_queued_packets`,
/// devices/semaphore/main/main.cpp); the harness does the same and counts what it drops.
constexpr std::size_t max_queued = 32;

/// What a frame on air is: a device's own frames by source, and Flood's rebroadcasts by what they carry.
enum Kind : std::size_t {
    Carrier,         ///< The state carrier's beacon and LVar news and rotation (`0xc0`, nearby).
    Uplink,          ///< An uplink frame (`0xc1`).
    Ack,             ///< The root's ack batch (`0xc2`).
    Vector,          ///< The root's vector flood (`0xc0`, flooded; a model).
    Other,           ///< The register and cache adverts and the filler (models).
    ForwardedUplink, ///< Flood's rebroadcast of another device's uplink frame.
    ForwardedAck,    ///< Flood's rebroadcast of the root's ack batch.
    ForwardedOther,  ///< Flood's rebroadcast of anything else (the vector flood, probes).
    kinds
};

constexpr std::array<const char*, kinds> kind_names{"carrier", "uplink",     "ack",     "vector",
                                                    "other",   "fwd-uplink", "fwd-ack", "fwd-other"};

/// The kind of a frame from Flood's header (TTL, origin) and the tet tag after it.
Kind kind_of(bool forwarded, std::uint8_t ttl, std::uint8_t tag) {
    if (forwarded)
        return tag == tet::UplinkFrame::tag ? ForwardedUplink : tag == 0xc2 ? ForwardedAck : ForwardedOther;

    if (tag == partial::StateFrame::tag)
        return ttl ? Vector : Carrier;

    return tag == tet::UplinkFrame::tag ? Uplink : tag == 0xc2 ? Ack : Other;
}

/// The kind of a frame as the radio delivered it: Schwi's transport header (last hop, target, sequence: 6 bytes), then
/// Flood's (TTL, origin), then the tet frame.
Kind kind_of(const std::vector<std::byte>& raw) {
    if (raw.size() < 9)
        return Other;

    return kind_of(raw[0] != raw[7], static_cast<std::uint8_t>(raw[6]), static_cast<std::uint8_t>(raw[8]));
}

schwi::Config radio(std::uint64_t seed) {
    return {.seed = seed,
            .radio_backend_factory = schwi::ns3_radio({.tx_power_dbm = tx_power_dbm,
                                                       .rng_run = seed,
                                                       .path_loss_exponent = path_loss_exponent,
                                                       .fading_m = fading_m}),
            // Schwi's log and trace would hold every reception of a run: gigabytes at 100 devices.
            .record = schwi::Config::Record::Off};
}

/// Air counters of one device, Flood's rebroadcasts included.
struct Air {
    std::size_t frames = 0, forwarded = 0, duplicates = 0;
    /// Flood forwards of a frame this device had already forwarded: a late copy whose id had left Flood's 100-entry
    /// dedupe ring.
    std::size_t reforwarded = 0;
    double us = 0;
    std::array<std::size_t, buckets> by_bucket{};
    std::array<std::array<std::size_t, buckets>, kinds> by_kind{}; ///< Frames by kind and size class.
};

/// Schwi's transport with the firmware's header bytes, counting what goes on air. With `redundant`, every frame Flood
/// forwards goes out a second time 50-150 ms later (a model: disnet's Flood forwards once).
class AirTransport {
  public:
    using Address = SchwiAddress;
    static constexpr std::size_t max_payload_size = SchwiTransport::max_payload_size - header_pad;

    Air _air;
    bool _redundant = false;
    std::vector<std::pair<std::uint64_t, Packet>> _again; ///< Second copies due, by local time.
    std::uint64_t _now = 0;
    std::mt19937_64* _random = nullptr;

    explicit AirTransport(Address self) : m_radio(self) {}

    static constexpr Address broadcast_address() {
        return SchwiTransport::broadcast_address();
    }

    Address my_address() const {
        return m_radio.my_address();
    }

    void bind(schwi::Context& ctx) {
        m_radio.bind(ctx);
    }

    void send(Packet packet) {
        // Flood's header: the TTL, then the origin.
        const bool forwarded = packet.payload.size() >= 2 && packet.payload[1] != m_radio.my_address().value;

        if (forwarded && _redundant)
            _again.emplace_back(_now + 50 + (*_random)() % 100, packet);

        if (forwarded && !m_forwarded.insert((std::uint64_t{packet.payload[1]} << 32) | packet.source_seq).second)
            ++_air.reforwarded;

        put(std::move(packet), forwarded);
    }

    /// Sends the second copies that fell due.
    void poll() {
        for (auto it = _again.begin(); it != _again.end();) {
            if (it->first <= _now) {
                ++_air.duplicates;
                put(it->second, true);
                it = _again.erase(it);
            } else {
                ++it;
            }
        }
    }

    void register_callback(bricks::disnet::TransportReceiveCallback<Address> callback) {
        m_radio.register_callback(std::move(callback));
    }

    void handle_radio_receive(std::vector<std::byte> payload, std::optional<std::int8_t> rssi) const {
        if (payload.size() < header_pad)
            return;

        payload.resize(payload.size() - header_pad);
        m_radio.handle_radio_receive(payload, rssi);
    }

  private:
    SchwiTransport m_radio;
    std::unordered_set<std::uint64_t> m_forwarded; ///< Origin and sequence of every frame Flood forwarded.

    void put(Packet packet, bool forwarded) {
        const auto kind = kind_of(forwarded, packet.payload[0], packet.payload.size() > 2 ? packet.payload[2] : 0);
        packet.payload.resize(packet.payload.size() + header_pad);
        const auto raw = packet.payload.size() + 6;
        const auto tet_bytes = packet.payload.size() - header_pad - 2;
        ++_air.frames;
        _air.forwarded += forwarded;
        _air.us += air_us(tet_bytes);
        ++_air.by_bucket[bucket(raw)];
        ++_air.by_kind[kind][bucket(raw)];
        m_radio.send(std::move(packet));
    }
};

using Flood = bricks::disnet::Flood<AirTransport>;

/// The events the uplink carries: `made` of them, 12 bytes each (a model of a record).
class ModelEvents final : public tet::Uplink::Events {
  public:
    std::uint32_t _made = 0, _acked = 0;

    std::uint32_t made() const override {
        return _made;
    }

    std::optional<std::size_t> write(std::uint32_t sequence, std::span<std::uint8_t> output) const override {
        if (output.size() < event_bytes)
            return std::nullopt;

        std::fill_n(output.begin(), event_bytes, static_cast<std::uint8_t>(sequence));
        return event_bytes;
    }

    void acknowledged(std::uint32_t sequence) override {
        _acked = sequence;
    }

    static constexpr std::size_t event_bytes = 12;
};

/// Frames on a fixed period of a fixed size, nearby (a model of the register's Trickle and the cache adverts), and, with
/// `fill`, a frame of `fill` bytes at every token left (to load the channel to the budget).
class Background final : public tet::Airtime::Source {
  public:
    struct Periodic {
        std::uint64_t period_ms;
        std::size_t bytes;
        std::uint64_t next_ms;
    };

    std::vector<Periodic> _periodic;
    std::size_t _fill = 0;

    std::optional<tet::Airtime::Frame> poll(std::uint64_t now, std::span<std::uint8_t> output) override {
        for (auto& p : _periodic) {
            if (now >= p.next_ms) {
                p.next_ms = now + p.period_ms;
                return frame(output, p.bytes);
            }
        }

        if (_fill)
            return frame(output, _fill);

        return std::nullopt;
    }

  private:
    static tet::Airtime::Frame frame(std::span<std::uint8_t> output, std::size_t bytes) {
        bytes = std::min(bytes, output.size());
        std::fill_n(output.begin(), bytes, std::uint8_t{0xee});
        return {.bytes = bytes, .nearby = true};
    }
};

/// The root's whole LVar table as one `0xc0` frame by Flood every `period_ms` (E's vector flood; a model).
class VectorFlood final : public tet::Airtime::Source {
  public:
    const partial::LvarTable* _table = nullptr;
    std::uint64_t _period_ms = 0, _next_ms = 0;
    std::uint32_t _run = 0;
    tet::DeviceId _owner = 0;
    std::uint32_t _sequence = 0;

    std::optional<tet::Airtime::Frame> poll(std::uint64_t now, std::span<std::uint8_t> output) override {
        if (!_period_ms || now < _next_ms)
            return std::nullopt;

        _next_ms = now + _period_ms;
        partial::StateFrame frame{.run = _run, .owner = _owner, .sequence = ++_sequence, .digest = _table->digest()};
        const auto widths = _table->widths();

        for (std::size_t i = 0; i < _table->size(); ++i) {
            const auto entry = _table->entry(i);

            if (frame.bytes(widths) + partial::StateFrame::bytes(entry, widths) > std::min(output.size(), tet::frame_bytes) ||
                !frame.add(entry))
                break;
        }

        const auto written = frame.write(output, widths);
        return written ? std::optional<tet::Airtime::Frame>{{.bytes = *written, .nearby = false}} : std::nullopt;
    }
};

/// Every device plays in the run; class 0.
class EveryDevice final : public partial::StateCarrier::Directory {
  public:
    bool has(std::uint64_t) const override {
        return true;
    }

    std::optional<std::size_t> class_of(tet::DeviceId) const override {
        return 0;
    }
};

const EveryDevice directory;
const std::array<partial::LvarTable::Slot, 1> slots{{{.code = 1, .key = 1, .kind = tet::bayou::LvarKind::Counter}}};
constexpr std::uint32_t run_id = 7;

struct Options {
    std::size_t count = 50;
    std::uint64_t advertise_ms = 5000; ///< The beacon period of the state carrier (5 s is the build's default).
    std::uint64_t write_ms = 30'000;   ///< Each device writes its counter (one uplink event, one LVar entry) this often.
    std::size_t fill = 0;              ///< Bytes of the filler frame; 0 for none.
    std::uint32_t tokens = 4;          ///< The budget, tokens a second.
    std::uint64_t vector_ms = 0;       ///< The root's vector flood period; 0 for none.
    bool redundant = false;
    bool background = true;            ///< Register and cache adverts.
    bool carrier = true;
    bool uplink = true;
};

/// One device: tet's airtime, carrier, uplink (and, on the root, its ack batch) over Flood.
struct Device {
    std::size_t index;
    std::mt19937_64 random;
    AirTransport transport;
    std::unique_ptr<Flood> router;
    tet::Airtime airtime;
    partial::StateCarrier carrier;
    tet::Uplink uplink;
    ModelEvents events;
    tet::AckBatch acks;
    tet::PerDevice<std::uint32_t> held; ///< Root: each device's highest admitted event.
    Background background;
    VectorFlood vector;
    bool is_root;
    std::uint64_t now = 0;  ///< The device's local clock: the simulation's plus `booted`.
    /// When this device booted, as an offset of its local clock, so local clocks differ.
    std::uint64_t booted = 0;
    /// Simulation time of this device's first poll, uniform in the first second: devices start at different times, so
    /// their token buckets and periods are not in step. With every device starting in the same 20 ms they were, and
    /// even 1 frame/s each collided in bursts.
    std::uint64_t start_ms = 0;
    std::uint32_t count = 0;   ///< This device's own counter.
    std::uint64_t next_write = 0;
    std::vector<std::pair<std::vector<std::byte>, std::optional<std::int8_t>>> inbox;
    std::size_t received = 0, dropped = 0;          ///< Frames the radio delivered; of them, dropped by a full inbox.
    std::map<std::uint32_t, std::uint64_t> made_at; ///< Uplink event → when it was made.
    std::vector<std::uint64_t> written;             ///< Simulation time (ms) of each write, in order.
    std::vector<double> ack_latency;                ///< Seconds from making an event to its acknowledgement.

    Device(std::size_t i, bool root, const Options& options, std::uint64_t seed)
        : index(i), random(seed * 1000 + i), transport(SchwiAddress{.value = static_cast<std::uint8_t>(i + 1)}),
          airtime(Flood::max_payload_size, tet::AirtimeConfig{.frames_per_second = options.tokens, .burst = 4}),
          carrier([this] { return random(); }, directory, slots, partial::StateCarrier::Plan{.advertise_ms = options.advertise_ms, .neighbors = {}}),
          is_root(root) {
        transport._random = &random;
        transport._redundant = options.redundant;
        router = std::make_unique<Flood>(transport, Flood::Config{.ttl = tet::fixed_flood_ttl});
        router->register_callback([this](Packet packet) { receive(packet); });
        transport.register_callback([this](Packet packet) { router->handle_packet(packet); });
        airtime.send = [this](const bricks::disnet::mesh::SendOptions& options, std::span<const std::uint8_t> payload) {
            const std::vector<std::uint8_t> bytes(payload.begin(), payload.end());
            [[maybe_unused]] const std::uint8_t ttl =
                options.kind == bricks::disnet::mesh::Kind::Neighborhood ? 1 : options.ttl;
            if (options.kind == bricks::disnet::mesh::Kind::Neighborhood) {
                router->send(packet(bytes), 1);
            } else {
                router->send(packet(bytes), ttl);
            }
            return bricks::disnet::mesh::SendResult::Queued;
        };
        airtime.flood().adapt(true);

        if (options.carrier) {
            carrier.open(run_id, mac(i));
            const std::array<std::uint8_t, 8> beacon{};
            carrier.beacon(0, beacon);
            airtime.attach(carrier, tet::Airtime::Priority::Session);
        }

        if (options.uplink && !root) {
            uplink.open(run_id, mac(i), events);
            uplink.report(airtime.flood());
            airtime.attach(uplink, tet::Airtime::Priority::Requests);
        }

        if (root) {
            acks.open(run_id);
            airtime.attach(acks, tet::Airtime::Priority::Ack);
            vector._table = &carrier.lvars();
            vector._period_ms = options.vector_ms;
            vector._run = run_id;
            vector._owner = mac(i);
            airtime.attach(vector, tet::Airtime::Priority::Corrections);
        }

        if (options.background) {
            // The register under Trickle at its longest interval, and the cache advert every 2 s (docs/architecture.md).
            background._periodic.push_back({.period_ms = 32'000, .bytes = 60, .next_ms = random() % 32'000});
            background._periodic.push_back({.period_ms = 2'000, .bytes = 40, .next_ms = random() % 2'000});
        }

        background._fill = options.fill;
        airtime.attach(background, tet::Airtime::Priority::Transfer);
        booted = random() % 3'600'000;
        start_ms = random() % 1000;
        next_write = options.write_ms ? booted + 5'000 + random() % options.write_ms : UINT64_MAX;
    }

    static Packet packet(const std::vector<std::uint8_t>& bytes) {
        return {.source = {}, .target = SchwiTransport::broadcast_address(), .source_seq = 0, .payload = bytes};
    }

    void receive(const Packet& packet) {
        const auto from = mac(packet.source.value - 1u);
        const std::span<const std::uint8_t> bytes(packet.payload);

        if (bytes.empty())
            return;

        if (carrier.receive(from, bytes, now, packet.rssi))
            return;

        if (uplink.receive(bytes)) {
            for (auto it = made_at.begin(); it != made_at.end() && it->first <= events._acked;) {
                ack_latency.push_back(static_cast<double>(now - it->second) / 1000.0);
                it = made_at.erase(it);
            }

            return;
        }

        if (is_root && bytes[0] == tet::UplinkFrame::tag) {
            const auto frame = tet::UplinkFrame::read(bytes);

            if (!frame)
                return;

            auto& last = held.at(frame->owner);

            if (frame->first <= last)
                airtime.flood().missed(now);

            if (frame->first <= last + 1)
                last = std::max<std::uint32_t>(last, frame->first + frame->count - 1);

            acks.add(frame->owner, last);
        }
    }

    /// Writes this device's counter: one LVar component and one uplink event.
    void write() {
        ++count;
        carrier.contribute({.owner = mac(index), .slot = 0, .value = count});
        ++events._made;
        made_at[events._made] = now;
        written.push_back(now - booted);
        uplink.sooner();
    }

    /// A power cut: RAM tables are gone; the device's own count comes back from its journal.
    void reboot() {
        carrier.close();
        carrier.open(run_id, mac(index));
        const std::array<std::uint8_t, 8> beacon{};
        carrier.beacon(0, beacon);

        if (count)
            carrier.contribute({.owner = mac(index), .slot = 0, .value = count});
    }

    void poll(const Options& options) {
        transport._now = now;

        if (now - booted < start_ms) {
            inbox.clear();
            return;
        }

        for (auto& [frame, rssi] : std::exchange(inbox, {}))
            transport.handle_radio_receive(std::move(frame), rssi);

        if (now >= next_write) {
            write();
            next_write = now + options.write_ms;
        }

        transport.poll();
        airtime.poll(now);
    }

    /// The value this device holds for `owner`'s component, 0 if none.
    std::uint32_t knows(std::size_t owner) const {
        const auto& table = carrier.lvars();

        for (std::size_t i = 0; i < table.size(); ++i) {
            const auto entry = table.entry(i);

            if (entry.owner == mac(owner))
                return entry.value;
        }

        return 0;
    }
};

struct State {
    std::unique_ptr<Device> device;
};

struct Act {
    std::function<void()> run;
};

/// Receptions by source, destination and size class.
using Receptions = std::vector<std::vector<std::array<std::size_t, buckets>>>;

/// Per link and size class, the share of frames that arrived with nobody else sending: path loss and fading only.
using Calibration = std::vector<std::vector<std::array<double, buckets>>>;

/// Every device sends `probes` frames of each size class in a slot of its own, so no two frames overlap.
Calibration calibrate(const std::vector<schwi::Position>& positions, std::uint64_t seed, std::size_t probes = 10) {
    schwi::Simulation sim(radio(seed + 500));
    const auto n = positions.size();
    Receptions heard(n, std::vector<std::array<std::size_t, buckets>>(n));
    struct Send {
        std::size_t bytes;
    };
    struct Probe {};
    const auto type = sim.add_device_class(
        [] { return Probe{}; },
        schwi::on<Send>([](schwi::Context& ctx, Probe&, const Send& send) {
            ctx.broadcast(std::vector<std::byte>(send.bytes, std::byte{0xee}));
        }),
        schwi::on<schwi::PacketReceived>([&heard](schwi::Context& ctx, Probe&, const schwi::PacketReceived& event) {
            ++heard[event.source.value][ctx.self().value][bucket(event.payload.size())];
        }));
    std::vector<schwi::TypedDeviceHandle<Probe>> handles;

    for (std::size_t i = 0; i < n; ++i) {
        handles.push_back(sim.add_device(type));
        sim.set_position(handles[i], positions[i]);
    }

    // 15 ms a slot: the longest frame takes 12.4 ms.
    std::size_t slot = 0;

    for (std::size_t probe = 0; probe < probes; ++probe) {
        for (std::size_t b = 0; b < buckets; ++b) {
            for (std::size_t i = 0; i < n; ++i)
                sim.at(Ms(10 + 15 * slot++), handles[i], Send{.bytes = bucket_probe[b]});
        }
    }

    sim.run();
    Calibration out(n, std::vector<std::array<double, buckets>>(n));

    for (std::size_t s = 0; s < n; ++s) {
        for (std::size_t d = 0; d < n; ++d) {
            for (std::size_t b = 0; b < buckets; ++b)
                out[s][d][b] = static_cast<double>(heard[s][d][b]) / static_cast<double>(probes);
        }
    }

    return out;
}

/// The devices reachable from `origin` over links that carry at least half of the small frames.
std::vector<std::size_t> component(const Calibration& calibration, std::size_t origin, const std::vector<bool>& present) {
    std::vector<bool> seen(calibration.size());
    std::vector<std::size_t> queue{origin}, out;
    seen[origin] = true;

    while (!queue.empty()) {
        const auto at = queue.back();
        queue.pop_back();
        out.push_back(at);

        for (std::size_t d = 0; d < calibration.size(); ++d) {
            if (!seen[d] && present[d] && calibration[at][d][0] >= 0.5) {
                seen[d] = true;
                queue.push_back(d);
            }
        }
    }

    return out;
}

/// Devices on a field over ns-3, polled every 20 ms at a random phase each, as residents' loops are not in step.
struct Field {
    Options options;
    schwi::Simulation sim;
    std::vector<schwi::TypedDeviceHandle<State>> handles;
    std::vector<std::chrono::microseconds> phase;
    std::vector<schwi::Position> positions;
    Receptions heard;
    std::vector<std::vector<std::array<std::size_t, kinds>>> heard_kind; ///< Receptions by source, destination, kind.
    Ms now{0};

    Field(const Options& o, std::vector<schwi::Position> where, std::uint64_t seed)
        : options(o), sim(radio(seed)), positions(std::move(where)),
          heard(positions.size(), std::vector<std::array<std::size_t, buckets>>(positions.size())),
          heard_kind(positions.size(), std::vector<std::array<std::size_t, kinds>>(positions.size())) {
        std::mt19937_64 random(seed);
        const auto type = sim.add_device_class(
            [this, seed, index = std::size_t{0}]() mutable {
                const auto i = index++;
                return State{.device = std::make_unique<Device>(i, i == 0, options, seed)};
            },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                state.device->now = state.device->booted + static_cast<std::uint64_t>(
                    std::chrono::duration_cast<Ms>(ctx.now().time_since_epoch()).count());
                state.device->transport.bind(ctx);
                act.run();
            }),
            schwi::on<schwi::PacketReceived>([this](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                ++heard[event.source.value][ctx.self().value][bucket(event.payload.size())];
                ++heard_kind[event.source.value][ctx.self().value][kind_of(event.payload)];
                auto& device = *state.device;
                ++device.received;

                // The frame waits for the device's loop, as on the firmware, which drops what a full queue can't hold.
                if (device.inbox.size() < max_queued)
                    device.inbox.emplace_back(event.payload, static_cast<std::int8_t>(std::lround(event.rssi)));
                else
                    ++device.dropped;
            }));

        for (std::size_t i = 0; i < positions.size(); ++i) {
            handles.push_back(sim.add_device(type));
            sim.set_position(handles[i], positions[i]);
            phase.push_back(std::chrono::microseconds(1 + random() % 20'000));
        }
    }

    Device& device(std::size_t i) {
        return *sim.state(handles[i]).device;
    }

    std::size_t size() const {
        return handles.size();
    }

    void move(std::size_t i, schwi::Position to) {
        sim.set_position(handles[i], to);
    }

    void pass(Ms duration) {
        for (const auto end = now + duration; now < end; now += 20ms) {
            for (std::size_t i = 0; i < size(); ++i)
                sim.at(schwi::Simulation::TimePoint{now + phase[i]}, handles[i], Act{.run = [this, i] { device(i).poll(options); }});

            sim.run_until(schwi::Simulation::TimePoint{now + 20ms});
        }
    }

    Air air() {
        Air out;

        for (std::size_t i = 0; i < size(); ++i) {
            const auto& a = device(i).transport._air;
            out.frames += a.frames;
            out.forwarded += a.forwarded;
            out.duplicates += a.duplicates;
            out.reforwarded += a.reforwarded;
            out.us += a.us;

            for (std::size_t b = 0; b < buckets; ++b) {
                out.by_bucket[b] += a.by_bucket[b];

                for (std::size_t k = 0; k < kinds; ++k)
                    out.by_kind[k][b] += a.by_kind[k][b];
            }
        }

        return out;
    }
};

std::vector<schwi::Position> square(std::size_t n, double side, std::uint64_t seed) {
    std::mt19937_64 random(seed * 7919);
    std::uniform_real_distribution<> at(0, side);
    std::vector<schwi::Position> out;

    for (std::size_t i = 0; i < n; ++i)
        out.push_back({.x = i == 0 ? side / 2 : at(random), .y = i == 0 ? side / 2 : at(random)});

    return out;
}

/// What frames that went on air did against the calibration: the share of expected receptions lost (to collisions and to
/// the sender's queue), and per size class the share received over links that carry 90 % or more at idle.
struct Loss {
    double collision = 0;
    std::array<double, buckets> good_links{};
    std::array<double, kinds> by_kind{}; ///< Collision loss of each kind of frame alone.
};

/// Frames each device sent, by kind and size class.
using Sent = std::vector<std::array<std::array<std::size_t, buckets>, kinds>>;

Loss loss(Field& field, const Calibration& calibration, const std::vector<std::array<std::size_t, buckets>>& sent,
          const Sent& sent_kind) {
    const auto n = field.size();
    double expected = 0, received = 0;
    std::array<double, buckets> good_sent{}, good_heard{};

    for (std::size_t s = 0; s < n; ++s) {
        for (std::size_t b = 0; b < buckets; ++b) {
            for (std::size_t d = 0; d < n; ++d) {
                if (d == s)
                    continue;

                expected += static_cast<double>(sent[s][b]) * calibration[s][d][b];
                received += static_cast<double>(field.heard[s][d][b]);

                if (calibration[s][d][b] >= 0.9) {
                    good_sent[b] += static_cast<double>(sent[s][b]);
                    good_heard[b] += static_cast<double>(field.heard[s][d][b]);
                }
            }
        }
    }

    Loss out{.collision = expected > 0 ? 1 - received / expected : NAN};

    for (std::size_t b = 0; b < buckets; ++b)
        out.good_links[b] = good_sent[b] > 0 ? good_heard[b] / good_sent[b] : NAN;

    for (std::size_t k = 0; k < kinds; ++k) {
        double expected_k = 0, received_k = 0;

        for (std::size_t s = 0; s < n; ++s) {
            for (std::size_t d = 0; d < n; ++d) {
                if (d == s)
                    continue;

                for (std::size_t b = 0; b < buckets; ++b)
                    expected_k += static_cast<double>(sent_kind[s][k][b]) * calibration[s][d][b];

                received_k += static_cast<double>(field.heard_kind[s][d][k]);
            }
        }

        out.by_kind[k] = expected_k > 0 ? 1 - received_k / expected_k : NAN;
    }

    return out;
}

std::vector<std::uint64_t> seeds_of(int argc, char** argv) {
    std::vector<std::uint64_t> out;

    for (int i = 2; i < argc; ++i)
        out.push_back(std::stoull(argv[i]));

    return out.empty() ? std::vector<std::uint64_t>{1, 2, 3} : out;
}

/// The value each device holds for each owner's component: `known[device][owner]`, 0 if none.
std::vector<std::vector<std::uint32_t>> known_values(Field& field) {
    std::vector<std::vector<std::uint32_t>> known(field.size(), std::vector<std::uint32_t>(field.size()));

    for (std::size_t i = 0; i < field.size(); ++i) {
        const auto& table = field.device(i).carrier.lvars();

        for (std::size_t k = 0; k < table.size(); ++k) {
            const auto entry = table.entry(k);
            const auto owner = static_cast<std::size_t>(entry.owner - mac(0));

            if (owner < field.size())
                known[i][owner] = entry.value;
        }
    }

    return known;
}

/// Tracks updates until every device of the origin's component holds them.
struct Spread {
    struct Write {
        std::size_t origin;
        std::uint32_t value;
        std::uint64_t at;
        std::vector<std::size_t> members;
        std::optional<double> done;
    };

    std::vector<Write> writes;

    /// Notes the writes made since the last look.
    void note(Field& field, const Calibration& calibration, const std::vector<bool>& present,
              std::vector<std::uint32_t>& seen_count, std::uint64_t until_ms) {
        for (std::size_t i = 0; i < field.size(); ++i) {
            auto& d = field.device(i);

            for (; seen_count[i] < d.count; ++seen_count[i]) {
                // The simulation time of the device's poll that made the write.
                const auto at = d.written[seen_count[i]];

                if (at < until_ms)
                    writes.push_back({.origin = i, .value = seen_count[i] + 1, .at = at,
                                      .members = component(calibration, i, present), .done = std::nullopt});
            }
        }
    }

    void check(Field& field, const std::vector<std::vector<std::uint32_t>>& known) {
        const auto now = static_cast<std::uint64_t>(field.now.count());

        for (auto& w : writes) {
            if (w.done)
                continue;

            const auto all = std::all_of(w.members.begin(), w.members.end(), [&](std::size_t m) {
                return m == w.origin || known[m][w.origin] >= w.value;
            });

            if (all)
                w.done = static_cast<double>(now - w.at) / 1000.0;
        }
    }
};

// ---------------------------------------------------------------------------------------------------------------- channel

void channel(const std::vector<std::uint64_t>& seeds) {
    // Play: the sources a run has (beacon every 5 s, one write per device per 30 s with its uplink event, the root's
    // acks, register and cache adverts). Budget k: the same plus a filler that spends every token left at k tokens/s,
    // in frames of 250 B (one token each).
    // Uniform k: only the filler, at k tokens/s, nothing flooded or passed on: the same budget spent without the
    // rebroadcast bursts. Large4: the filler in 1,440-byte frames (six tokens each), against budget4's 250-byte frames.
    struct Load {
        const char* name;
        std::size_t fill;
        std::uint32_t tokens;
        bool play;
    };
    const std::array<Load, 7> loads{{{"uniform1", 230, 1, false},
                                     {"uniform4", 230, 4, false},
                                     {"play", 0, 4, true},
                                     {"budget1", 230, 1, true},
                                     {"budget2", 230, 2, true},
                                     {"budget4", 230, 4, true},
                                     {"large4", 1420, 4, true}}};
    struct Layout {
        const char* name;
        double side;
    };
    const std::array<Layout, 2> layouts{{{"dense10m", 10.0}, {"spread40m", 40.0}}};
    constexpr auto warm = 10'000ms, measured = 30'000ms;

    std::printf(
        "channel: devices layout load seed | offered-air%% frames/s/dev forwarded%% collision-loss%% good-link-PDR%% "
        "by size <150/<400/<900/>=900 B | uplink-ack p50/p90 s | frames/s/dev by kind %s/%s/%s/%s/%s/%s/%s/%s | "
        "collision-loss%% by kind (same order) | re-forwarded%% of forwards, inbox-dropped%% of receptions\n",
        kind_names[0], kind_names[1], kind_names[2], kind_names[3], kind_names[4], kind_names[5], kind_names[6],
        kind_names[7]);

    for (const std::size_t n : {std::size_t{50}, std::size_t{100}}) {
        for (const auto& layout : layouts) {
            for (const auto seed : seeds) {
                const auto positions = square(n, layout.side, seed);
                const auto calibration = calibrate(positions, seed);

                for (const auto& load : loads) {
                    Options options{.count = n, .fill = load.fill, .tokens = load.tokens};
                    options.background = options.carrier = options.uplink = load.play;
                    Field field(options, positions, seed);
                    field.pass(warm);
                    const auto before = field.air();
                    std::vector<std::array<std::size_t, buckets>> sent_before(n);
                    Sent kind_before(n);
                    std::size_t received_before = 0, dropped_before = 0;

                    for (std::size_t i = 0; i < n; ++i) {
                        auto& d = field.device(i);
                        sent_before[i] = d.transport._air.by_bucket;
                        kind_before[i] = d.transport._air.by_kind;
                        received_before += d.received;
                        dropped_before += d.dropped;
                        d.ack_latency.clear();

                        for (auto& row : field.heard[i])
                            row.fill(0);

                        for (auto& row : field.heard_kind[i])
                            row.fill(0);
                    }

                    field.pass(measured);
                    const auto after = field.air();
                    std::vector<std::array<std::size_t, buckets>> sent(n);
                    Sent sent_kind(n);
                    std::array<double, kinds> kind_frames{};
                    std::vector<double> acks;
                    std::size_t received = 0, dropped = 0;

                    for (std::size_t i = 0; i < n; ++i) {
                        const auto& d = field.device(i);
                        received += d.received;
                        dropped += d.dropped;

                        for (std::size_t b = 0; b < buckets; ++b) {
                            sent[i][b] = d.transport._air.by_bucket[b] - sent_before[i][b];

                            for (std::size_t k = 0; k < kinds; ++k) {
                                sent_kind[i][k][b] = d.transport._air.by_kind[k][b] - kind_before[i][k][b];
                                kind_frames[k] += static_cast<double>(sent_kind[i][k][b]);
                            }
                        }

                        const auto& l = field.device(i).ack_latency;
                        acks.insert(acks.end(), l.begin(), l.end());
                    }

                    const auto seconds = static_cast<double>(measured.count()) / 1000.0;
                    const auto result = loss(field, calibration, sent, sent_kind);
                    const auto frames = static_cast<double>(after.frames - before.frames);
                    std::printf("channel: %zu %s %s %llu | %.1f %.2f %.0f %.1f %.1f/%.1f/%.1f/%.1f | %.2f/%.2f |", n,
                                layout.name, load.name, static_cast<unsigned long long>(seed),
                                100 * (after.us - before.us) / 1e6 / seconds, frames / static_cast<double>(n) / seconds,
                                100 * static_cast<double>(after.forwarded - before.forwarded) / frames,
                                100 * result.collision, 100 * result.good_links[0], 100 * result.good_links[1],
                                100 * result.good_links[2], 100 * result.good_links[3], percentile(acks, 0.5),
                                percentile(acks, 0.9));

                    for (std::size_t k = 0; k < kinds; ++k)
                        std::printf("%s%.2f", k ? "/" : " ", kind_frames[k] / static_cast<double>(n) / seconds);

                    std::printf(" |");

                    for (std::size_t k = 0; k < kinds; ++k)
                        std::printf("%s%.1f", k ? "/" : " ", 100 * result.by_kind[k]);

                    const auto forwards = static_cast<double>(after.forwarded - before.forwarded);
                    const auto reforwarded = static_cast<double>(after.reforwarded - before.reforwarded);
                    std::printf(" | %.2f %.2f\n", forwards > 0 ? 100 * reforwarded / forwards : 0.0,
                                100 * static_cast<double>(dropped - dropped_before) /
                                    static_cast<double>(received - received_before));
                    std::fflush(stdout);
                }
            }
        }
    }
}

// ------------------------------------------------------------------------------------------------------------------- size

void size(const std::vector<std::uint64_t>& seeds) {
    // Reception against distance with nobody else sending: one device every metre from 1 to 30 m on a line, each
    // sending 200 probes of each size class in a slot of its own; device 0's frames as the others received them.
    std::printf("size: seed | distance m: delivered %% of 80/280/650/1460-byte frames (Schwi payload bytes; a frame of "
                "250 tet bytes is 273 of them, one of 1,447 is 1,470)\n");

    for (const auto seed : seeds) {
        std::vector<schwi::Position> positions;

        for (std::size_t d = 0; d <= 30; ++d)
            positions.push_back({.x = static_cast<double>(d), .y = 0});

        const auto calibration = calibrate(positions, seed, 200);
        std::printf("size: %llu |", static_cast<unsigned long long>(seed));

        for (std::size_t d = 2; d <= 30; d += 2)
            std::printf(" %zu: %.0f/%.0f/%.0f/%.0f", d, 100 * calibration[0][d][0], 100 * calibration[0][d][1],
                        100 * calibration[0][d][2], 100 * calibration[0][d][3]);

        std::printf("\n");
        std::fflush(stdout);
    }
}

// ----------------------------------------------------------------------------------------------------------------- gossip

void gossip(const std::vector<std::uint64_t>& seeds) {
    // 50 or 100 devices at one density (100 on 60 m x 60 m): several radio hops across. Writes every 30 s per device.
    // After 120 s, ten devices reboot, 6 s apart; the refill is the time until the device holds, for every owner, at
    // least the value it held before (writes go on, so newer values count too). Checked after every 20 ms loop, so a
    // latency is exact to the loop.
    constexpr auto length = 240'000ms;
    constexpr std::uint64_t writes_until = 180'000;

    std::printf("gossip: devices period-s vector seed | update-to-component p50/p90/max s (n, unfinished) | "
                "reboot-refill p50/p90/max s (n, unfinished) | air%% frames/s/dev\n");

    for (const std::size_t n : {std::size_t{50}, std::size_t{100}})
    for (const std::uint64_t period : {1000, 2000, 4000}) {
        for (const std::uint64_t vector : {std::uint64_t{0}, std::uint64_t{5000}}) {
            for (const auto seed : seeds) {
                const auto side = 60.0 * std::sqrt(static_cast<double>(n) / 100.0);
                const auto positions = square(n, side, seed);
                const auto calibration = calibrate(positions, seed);
                Field field(Options{.count = n, .advertise_ms = period, .vector_ms = vector}, positions, seed);
                const std::vector<bool> present(n, true);
                std::vector<std::uint32_t> seen(n);
                Spread spread;
                struct Reboot {
                    std::size_t device;
                    std::uint64_t at;
                    std::vector<std::uint32_t> held; ///< By owner, what the device held before; empty until it reboots.
                    std::optional<double> done;
                };
                std::vector<Reboot> reboots;

                for (std::size_t k = 0; k < 10; ++k)
                    reboots.push_back({.device = 1 + k * (n / 10) + seed % (n / 10 - 1),
                                       .at = 120'000 + 6'000 * k,
                                       .held = {},
                                       .done = {}});

                while (field.now < length) {
                    field.pass(20ms);
                    const auto now = static_cast<std::uint64_t>(field.now.count());
                    const auto known = known_values(field);
                    spread.note(field, calibration, present, seen, writes_until);
                    spread.check(field, known);

                    for (auto& r : reboots) {
                        auto& d = field.device(r.device);

                        if (now >= r.at && r.held.empty()) {
                            r.held = known[r.device];
                            d.reboot();
                        } else if (!r.held.empty() && !r.done) {
                            bool refilled = true;

                            for (std::size_t o = 0; o < n && refilled; ++o)
                                refilled = known[r.device][o] >= r.held[o];

                            if (refilled)
                                r.done = static_cast<double>(now - r.at) / 1000.0;
                        }
                    }
                }

                std::vector<double> latency, refill;
                std::size_t open = 0, open_refill = 0;

                for (const auto& w : spread.writes)
                    w.done ? latency.push_back(*w.done) : void(++open);

                for (const auto& r : reboots)
                    r.done ? refill.push_back(*r.done) : void(++open_refill);

                const auto air = field.air();
                const auto seconds = static_cast<double>(length.count()) / 1000.0;
                std::printf("gossip: %zu %.0f %s %llu | %.2f/%.2f/%.2f (%zu, %zu) | %.2f/%.2f/%.2f (%zu, %zu) | %.1f %.2f\n",
                            n, static_cast<double>(period) / 1000, vector ? "on" : "off",
                            static_cast<unsigned long long>(seed), percentile(latency, 0.5), percentile(latency, 0.9),
                            percentile(latency, 1.0), latency.size(), open, percentile(refill, 0.5),
                            percentile(refill, 0.9), percentile(refill, 1.0), refill.size(), open_refill,
                            100 * air.us / 1e6 / seconds, static_cast<double>(air.frames) / n / seconds);
                std::fflush(stdout);
            }
        }
    }
}

// -------------------------------------------------------------------------------------------------------------- reconnect

void reconnect(const std::vector<std::uint64_t>& seeds) {
    // 50 or 100 devices at gossip's density, the root at the centre. The devices in the half with the larger x (not
    // the root) leave for 120 s while everyone keeps writing, then come back. Convergence: every device holds every
    // device's latest value.

    std::printf("reconnect: devices period-s vector seed | all-converged s | 90%%-of-devices-converged s | entries missing at "
                "return\n");

    for (const std::size_t n : {std::size_t{50}, std::size_t{100}})
    for (const std::uint64_t period : {2000}) {
        for (const std::uint64_t vector : {std::uint64_t{0}, std::uint64_t{5000}}) {
            for (const auto seed : seeds) {
                const auto side = 60.0 * std::sqrt(static_cast<double>(n) / 100.0);
                const auto positions = square(n, side, seed);
                Field field(Options{.count = n, .advertise_ms = period, .vector_ms = vector}, positions, seed);
                std::vector<std::size_t> away;

                for (std::size_t i = 1; i < n; ++i) {
                    if (positions[i].x > side / 2)
                        away.push_back(i);
                }

                field.pass(30'000ms);

                for (const auto i : away)
                    field.move(i, {.x = positions[i].x + 2000, .y = positions[i].y});

                field.pass(120'000ms);

                // Writes stop at the return, so convergence has a fixed target.
                for (std::size_t i = 0; i < n; ++i)
                    field.device(i).next_write = UINT64_MAX;

                for (const auto i : away)
                    field.move(i, positions[i]);

                const auto converged = [&](std::size_t i) {
                    std::size_t missing = 0;

                    for (std::size_t o = 0; o < n; ++o)
                        missing += field.device(i).knows(o) != field.device(o).count;

                    return missing;
                };
                std::size_t missing = 0;

                for (std::size_t i = 0; i < n; ++i)
                    missing += converged(i);

                std::optional<double> all, most;
                const auto from = field.now;

                while (!all && field.now - from < 180'000ms) {
                    field.pass(500ms);
                    std::size_t done = 0;

                    for (std::size_t i = 0; i < n; ++i)
                        done += converged(i) == 0;

                    const auto t = static_cast<double>((field.now - from).count()) / 1000.0;

                    if (!most && done >= 9 * n / 10)
                        most = t;

                    if (done == n)
                        all = t;
                }

                std::printf("reconnect: %zu %.0f %s %llu | %s | %s | %zu of %zu\n", n, static_cast<double>(period) / 1000,
                            vector ? "on" : "off", static_cast<unsigned long long>(seed),
                            all ? std::to_string(*all).substr(0, 5).c_str() : ">180",
                            most ? std::to_string(*most).substr(0, 5).c_str() : ">180", missing, n * n);
                std::fflush(stdout);
            }
        }
    }
}

// ------------------------------------------------------------------------------------------------------------------ flood

void flood(const std::vector<std::uint64_t>& seeds) {
    // A line of 7 clusters 14 m apart (adjacent clusters hear about 88 % of small frames, two apart about 2 %), `width`
    // devices a cluster within 3 m. The root (cluster 0) floods an 80-byte frame every 2 s with TTL 10, and the device
    // in cluster 6 sends one towards it every 2 s, 1 s after the root's, under the play load. Delivery is counted at 4,
    // 5 and 6 clusters.
    constexpr std::size_t clusters = 7, frames = 60;
    constexpr double spacing = 14.0;

    std::printf("flood: width rebroadcast seed | root->hop4/5/6 delivered%% | hop6->root delivered%% | air%%\n");

    for (const std::size_t width : {std::size_t{1}, std::size_t{3}}) {
        for (const bool redundant : {false, true}) {
            for (const auto seed : seeds) {
                std::mt19937_64 random(seed);
                std::vector<schwi::Position> positions;
                std::vector<std::size_t> cluster;

                for (std::size_t c = 0; c < clusters; ++c) {
                    for (std::size_t k = 0; k < width; ++k) {
                        const auto jitter = [&] { return std::uniform_real_distribution<>(-1.5, 1.5)(random); };
                        positions.push_back({.x = spacing * static_cast<double>(c) + (k ? jitter() : 0),
                                             .y = (k ? jitter() : 0)});
                        cluster.push_back(c);
                    }
                }

                const auto n = positions.size();
                Options options{.count = n, .write_ms = 30'000, .redundant = redundant};
                Field field(options, positions, seed);
                const auto far = n - width; // The first device of the last cluster.
                // Probes: tag 0xdd, origin, number. Counted by every device on arrival.
                std::vector<std::vector<bool>> arrived(n, std::vector<bool>(2 * frames));

                for (std::size_t i = 0; i < n; ++i) {
                    auto& d = field.device(i);
                    d.router->register_callback([&d, &arrived, i](Packet packet) {
                        if (!packet.payload.empty() && packet.payload[0] == 0xdd) {
                            arrived[i][packet.payload[1]] = true;
                            return;
                        }

                        d.receive(packet);
                    });
                }

                field.pass(10'000ms);

                // The far device's probe goes 1 s after the root's, so the two floods don't meet on the line.
                for (std::size_t k = 0; k < frames; ++k) {
                    for (const auto [origin, number] : {std::pair{std::size_t{0}, k}, std::pair{far, frames + k}}) {
                        auto& d = field.device(origin);
                        std::vector<std::uint8_t> probe(80, 0);
                        probe[0] = 0xdd;
                        probe[1] = static_cast<std::uint8_t>(number);
                        field.sim.at(schwi::Simulation::TimePoint{field.now + (origin ? 1001ms : 1ms)},
                                     field.handles[origin],
                                     Act{.run = [&d, probe] { d.router->send(Device::packet(probe), 10); }});
                    }

                    field.pass(2'000ms);
                }

                field.pass(5'000ms);
                std::array<double, clusters> down{};

                for (std::size_t i = 0; i < n; ++i) {
                    if (i % width == 0) // The cluster's first device, on the line.
                        down[cluster[i]] = static_cast<double>(std::count(arrived[i].begin(), arrived[i].begin() + frames, true)) / frames;
                }

                const auto up = static_cast<double>(std::count(arrived[0].begin() + frames, arrived[0].end(), true)) / frames;
                const auto seconds = static_cast<double>(field.now.count()) / 1000.0;
                std::printf("flood: %zu %s %llu | %.0f/%.0f/%.0f | %.0f | %.1f\n", width, redundant ? "redundant" : "single",
                            static_cast<unsigned long long>(seed), 100 * down[4], 100 * down[5], 100 * down[6], 100 * up,
                            100 * field.air().us / 1e6 / seconds);
                std::fflush(stdout);
            }
        }
    }
}

// ------------------------------------------------------------------------------------------------------------------ sizes

void sizes() {
    // Entry encoding: what the carrier's frames hold with the 6-byte owner id the code uses, and with a 2-byte index.
    const auto header = partial::beacon_fixed_bytes;
    const auto six = partial::StateFrame::component_bytes; // id 6 + slot 1 + u32 4
    const auto two = six - tet::device_id_bytes + 2;
    std::printf("sizes: entry bytes (u32 counter) 6-byte id %zu, 2-byte index %zu\n", six, two);

    for (const std::size_t frame : {std::size_t{250}, tet::frame_bytes}) {
        std::printf("sizes: a %zu-byte frame holds %zu entries with 6-byte ids, %zu with 2-byte indexes (a %zu-byte "
                    "header, beacon of 8 B)\n",
                    frame, (frame - header - 8) / six, (frame - header - 8) / two, header);
    }

    // A full rotation: every owner's entry once, in frames of at most a datagram, each with the header and beacon.
    struct Rotation {
        std::size_t frames = 0, bytes = 0, tokens = 0;
        double ms = 0;
    };

    const auto rotation = [&](std::size_t owners, std::size_t entry) {
        const auto per_frame = (tet::frame_bytes - header - 8) / entry;
        Rotation out;

        for (std::size_t left = owners; left > 0;) {
            const auto taken = std::min(left, per_frame);
            const auto bytes = header + 8 + taken * entry;
            ++out.frames;
            out.bytes += bytes;
            out.tokens += (bytes + 249) / 250;
            out.ms += air_us(bytes) / 1000;
            left -= taken;
        }

        return out;
    };

    for (const std::size_t owners : {std::size_t{50}, std::size_t{100}, std::size_t{200}}) {
        const auto r6 = rotation(owners, six);
        const auto r2 = rotation(owners, two);
        std::printf("sizes: a full rotation of %zu owners: 6-byte ids %zu B in %zu frame(s), %.1f ms on air, %zu tokens; "
                    "2-byte indexes %zu B in %zu frame(s), %.1f ms, %zu tokens\n",
                    owners, r6.bytes, r6.frames, r6.ms, r6.tokens, r2.bytes, r2.frames, r2.ms, r2.tokens);
    }

    // A partial root's tables, measured on this host (64-bit): the types' own size plus the heap they hold once
    // `devices` devices have each sent a request and written `slots` LVar slots. A 32-bit board's pointers and size_t
    // are half; the entries hold a 64-bit id, so they shrink little.
    for (const std::size_t devices : {std::size_t{50}, std::size_t{100}, std::size_t{200}}) {
        for (const std::size_t lvars : {std::size_t{1}, std::size_t{4}}) {
            std::vector<partial::LvarTable::Slot> slot_list;

            for (std::size_t k = 0; k < lvars; ++k)
                slot_list.push_back({.code = static_cast<std::uint32_t>(k + 1), .key = 1,
                                     .kind = tet::bayou::LvarKind::Counter, .max = UINT32_MAX});

            const auto before = live_heap;
            auto table = std::make_unique<partial::LvarTable>(slot_list);
            const auto table_empty = live_heap - before;

            for (std::size_t d = 0; d < devices; ++d) {
                for (std::size_t k = 0; k < lvars; ++k)
                    table->join({.owner = mac(d), .slot = static_cast<std::uint8_t>(k), .value = 1});
            }

            const auto table_full = live_heap - before;
            const auto before_last = live_heap;
            auto last = std::make_unique<tet::PerDevice<std::uint32_t>>();
            auto acks = std::make_unique<tet::AckBatch>();
            acks->open(run_id);

            for (std::size_t d = 0; d < devices; ++d) {
                last->at(mac(d)) = 1;
                acks->add(mac(d), 1);
            }

            const auto per_device = live_heap - before_last;
            std::printf("sizes: partial root, %zu devices x %zu LVar slot(s): LVar table %zu B (%zu B empty), last "
                        "sequences + ack batch with every device pending %zu B; %.0f B per device in all\n",
                        devices, lvars, table_full, table_empty, per_device,
                        static_cast<double>(table_full - table_empty + per_device) / static_cast<double>(devices));
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    require(argc >= 2, "usage: shared_state_measurements channel|size|gossip|reconnect|flood|sizes [seed...]");
    const std::string what = argv[1];
    const auto seeds = seeds_of(argc, argv);

    if (what == "channel")
        channel(seeds);
    else if (what == "gossip")
        gossip(seeds);
    else if (what == "reconnect")
        reconnect(seeds);
    else if (what == "flood")
        flood(seeds);
    else if (what == "size")
        size(seeds);
    else if (what == "sizes")
        sizes();
    else
        require(false, "unknown experiment");
}
