#pragma once

#include "bricks/disnet/mesh.hpp"
#include "bricks/disnet/radio_link.hpp"
#include "bricks/tet/device_id.hpp"
#include "bricks/tet/radio/firmware_mesh.hpp"
#include "bricks/tet/radio/flood_ttl.hpp"
#include "support/schwi_transport.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

namespace bricks::tet::test {

/// A Tet device ID as the mesh's station ID: its six bytes, the first most significant, as a MAC is written.
inline disnet::MacAddress station(DeviceId id) {
    disnet::MacAddress out;
    const auto bytes = id_bytes(id);
    std::copy(bytes.begin(), bytes.end(), out.data());
    return out;
}

/**
 * Microseconds a radio frame of `bytes` takes on air: ESP-NOW v2 over 802.11b at 1 Mbps with a long preamble (192 µs),
 * a 24-byte MAC header, a 4-byte FCS, ESP-NOW's 8 action bytes (category, OUI, random) and 7 bytes per vendor element
 * of up to 250 bytes. The same model as Schwi's ns-3 radio; for measurements, not for scheduling.
 */
inline double frame_air_us(std::size_t bytes) {
    const auto elements = std::max<std::size_t>(1, (bytes + 249) / 250);
    return 192.0 + 8.0 * static_cast<double>(24 + 4 + 8 + 7 * elements + bytes);
}

/// What a device put on the air.
struct Air {
    std::size_t _sent = 0;  ///< Frames, forwarded ones included.
    std::size_t _local = 0; ///< Raw submissions whose mesh origin is this radio.
    std::size_t _bytes = 0; ///< Their payloads, without the mesh's header.
    double _air = 0;        ///< Their airtime, in µs (`frame_air_us`).
};

/// Schwi's raw radio, counting what goes on the air into `air`.
class CountingRadio {
  public:
    using Address = disnet::MacAddress;
    using RawCallback = disnet::test::SchwiRadio::RawCallback;
    static constexpr std::size_t max_raw_bytes = disnet::test::SchwiRadio::max_raw_bytes;

    CountingRadio(Address self, Air& air) : m_radio(self), m_air(air) {}

    Address my_address() const {
        return m_radio.my_address();
    }

    void bind(bricks::schwi::Context& ctx) {
        m_radio.bind(ctx);
    }

    bool broadcast_raw(std::span<const std::uint8_t> frame) {
        ++m_air._sent;
        // A gateway can also transmit as an alias. The radio experiments have no aliases.
        if (const auto packet = disnet::mesh::decode(frame); packet && packet->id.origin == my_address())
            ++m_air._local;
        m_air._bytes += frame.size() - std::min(frame.size(), disnet::mesh::header_bytes);
        m_air._air += frame_air_us(frame.size());
        return m_radio.broadcast_raw(frame);
    }

    void register_raw_callback(RawCallback callback) {
        m_radio.register_raw_callback(std::move(callback));
    }

    void handle_radio_receive(Address source, const std::vector<std::byte>& frame,
                              std::optional<std::int8_t> rssi) const {
        m_radio.handle_radio_receive(source, frame, rssi);
    }

  private:
    disnet::test::SchwiRadio m_radio;
    Air& m_air;
};

/// How a `MeshNetwork` is polled.
enum class Cadence {
    /// A frame heard is read at once, and one sent goes out at once, as Flood passed them on.
    PerFrame,
    /// As the firmware's loop: frames heard wait in the radio queue, and sent ones in the mesh, until the next `poll`,
    /// which the test runs once per loop pass (`firmware_loop_ms`). The mesh and its queue are the firmware's
    /// (`firmware_mesh`, `firmware_radio_queue`), so the queue overflows and the reads per poll bind as on a board.
    Firmware,
};

/**
 * @brief A device's network as its firmware has it: Schwi's radio, a radio link and disnet's mesh.
 *
 * Per frame (`Cadence::PerFrame`), a frame Schwi delivers is read at once (`heard`) and a frame the device sends goes
 * out at once (`send`); `poll`, as the firmware's loop does between ticks, sends what waited for the forwarding budget.
 * At the firmware's cadence (`Cadence::Firmware`), only `poll` reads and sends. What arrives goes to `receive`.
 */
class MeshNetwork {
  public:
    using Mesh = disnet::mesh::Mesh;
    using Handler = disnet::mesh::ReceiveHandler;

    static constexpr std::size_t payload_bytes = disnet::mesh::payload_bytes;

    Handler receive;

    /// Each network made, a device switched on, takes the next boot number, so a restarted device's messages are new.
    /// What it puts on the air is counted into `air`, if given, so that the count outlives a restart. At the
    /// firmware's cadence `config` is the firmware's.
    MeshNetwork(DeviceId mac, std::function<std::uint64_t()> clock, Mesh::Config config = {}, Air* air = nullptr,
                Cadence cadence = Cadence::PerFrame)
        : m_air_counted(air), m_radio(station(mac), air ? *air : m_air),
          m_link(m_radio, clock, link_config(cadence)), m_links{&m_link},
          m_mesh(configured(config, mac, next_boot(), cadence), m_links), m_clock(std::move(clock)),
          m_cadence(cadence) {}

    MeshNetwork(const MeshNetwork&) = delete;
    MeshNetwork& operator=(const MeshNetwork&) = delete;

    void bind(bricks::schwi::Context& ctx) {
        m_radio.bind(ctx);
    }

    /// A frame Schwi delivered from the device `from`: read now, or at the next poll at the firmware's cadence.
    void heard(DeviceId from, const std::vector<std::byte>& frame, std::optional<std::int8_t> rssi = std::nullopt) {
        m_radio.handle_radio_receive(station(from), frame, rssi);

        if (m_cadence == Cadence::PerFrame)
            poll();
    }

    /// Sends what `node` sends, and hands it what arrives.
    template <class N> void serve(N& node) {
        node.send = [this](const disnet::mesh::SendOptions& options, std::span<const std::uint8_t> payload) {
            return send(options, payload);
        };
        node.writable = [this](std::uint8_t priority) { return writable(priority); };
        node.air = [this] { return air_heard(); };
        receive = [&node](const disnet::mesh::Received& message) { node.receive(message); };
    }

    /// What its radio heard, every copy counted (`Node::air`).
    AirHeard air_heard() const {
        const auto heard = m_link.heard();
        return {.frames = heard.frames, .bytes = heard.bytes};
    }

    bool writable(std::uint8_t priority) const {
        return m_mesh.writable(priority);
    }

    /// Sends from the device's MAC, or from the mesh's alias (`Mesh::Config::alias`), as a gateway sends its root's.
    disnet::mesh::SendResult send(const disnet::mesh::SendOptions& options, std::span<const std::uint8_t> payload,
                                  Mesh::From from = Mesh::From::Self) {
        const auto result = m_mesh.send(options, payload, from);

        if (m_cadence == Cadence::PerFrame)
            poll();

        return result;
    }

    /// Called again while it hands a message to `receive`, which may send, it polls once more when that returns. The
    /// mesh's clock never goes back, even when the device's does, as after a restart that keeps the network.
    void poll() {
        if (m_polling) {
            m_again = true;
            return;
        }

        m_polling = true;

        try {
            do {
                m_again = false;
                m_now = std::max(m_now, m_clock());
                m_mesh.poll(m_now, [this](const disnet::mesh::Received& message) {
                    if (receive)
                        receive(message);
                });
            } while (m_again);
        } catch (...) {
            m_polling = false;
            throw;
        }

        m_polling = false;
    }

    /// What it put on the air.
    const Air& air() const {
        return m_air_counted ? *m_air_counted : m_air;
    }

    const Mesh& mesh() const {
        return m_mesh;
    }

    const disnet::mesh::RadioLink<CountingRadio>& link() const {
        return m_link;
    }

  private:
    Air m_air;
    Air* m_air_counted = nullptr;
    CountingRadio m_radio;
    disnet::mesh::RadioLink<CountingRadio> m_link;
    std::array<disnet::mesh::Link*, 1> m_links;
    Mesh m_mesh;
    std::function<std::uint64_t()> m_clock;
    Cadence m_cadence;
    std::uint64_t m_now = 0;
    bool m_polling = false;
    bool m_again = false;

    static std::uint16_t next_boot() {
        static std::uint16_t boot = 0;
        return ++boot;
    }

    static Mesh::Config configured(Mesh::Config config, DeviceId mac, std::uint16_t boot, Cadence cadence) {
        if (cadence == Cadence::Firmware)
            return firmware_mesh(station(mac), boot, config.alias);

        config.self = station(mac);
        config.boot = boot;
        return config;
    }

    static disnet::mesh::RadioLink<CountingRadio>::Config link_config(Cadence cadence) {
        disnet::mesh::RadioLink<CountingRadio>::Config config;

        if (cadence == Cadence::Firmware)
            config.queue = firmware_radio_queue;

        return config;
    }
};

} // namespace bricks::tet::test
