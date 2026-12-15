// One transmitter, many completely silent receivers, no competing traffic or relaying.
#include "bricks/disnet/mesh_protocol.hpp"
#include "bricks/schwi.hpp"
#include "bricks/schwi/ns3_radio.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <span>
#include <stdexcept>
#include <vector>

namespace schwi = bricks::schwi;
namespace mesh = bricks::disnet::mesh;
using namespace std::chrono_literals;

struct Send { std::size_t index; };
struct Receiver { std::vector<std::uint8_t> heard; };

int main(int argc, char** argv) {
    if (argc < 6) {
        std::cerr << "usage: isolated_link RNG_RUN ATTEMPTS INTERVAL_MS ENCODED_BYTES DISTANCE_M ...\n";
        return 2;
    }
    const auto run = std::stoull(argv[1]);
    const auto attempts = std::stoul(argv[2]);
    const auto interval = std::chrono::milliseconds(std::stoul(argv[3]));
    const auto size = std::stoul(argv[4]);
    if (attempts == 0 || attempts > UINT32_MAX || interval < 15ms ||
        size < mesh::header_bytes || size > mesh::datagram_bytes - mesh::target_bytes)
        throw std::invalid_argument("invalid calibration count, interval or encoded size");

    const auto radio = schwi::ns3_radio({.mode = schwi::Ns3RadioMode::EspNow,
                                         .esp_now_version = schwi::EspNowVersion::V2,
                                         .channel = 1, .tx_power_dbm = 20,
                                         .rng_run = run, .path_loss_exponent = 4.7, .fading_m = 1});
    const bool audit = std::getenv("CALIBRATION_RSSI_AUDIT") != nullptr;
    schwi::Simulation simulation({.seed = 202612, .radio_backend_factory = radio,
                                  .record = audit ? schwi::Config::Record::Ram : schwi::Config::Record::Off});
    const std::vector<std::uint8_t> body(size - mesh::header_bytes, 0x5a);
    const auto devices = simulation.add_device_class(
        [attempts] { return Receiver{std::vector<std::uint8_t>(attempts, 0)}; },
        schwi::on<Send>([&](schwi::Context& context, Receiver&, const Send& event) {
            mesh::Packet packet{.id = {.origin = {{2, 0, 0, 0, 0, 1}}, .boot = 1,
                                       .sequence = static_cast<std::uint32_t>(event.index)},
                                .ttl = 1, .kind = mesh::Kind::Neighborhood, .payload = body};
            std::vector<std::uint8_t> encoded(size);
            if (mesh::encode(packet, encoded) != size) throw std::runtime_error("mesh encode failed");
            const auto view = std::as_bytes(std::span(encoded));
            context.broadcast(std::vector<std::byte>(view.begin(), view.end()));
        }),
        schwi::on<schwi::PacketReceived>([&](schwi::Context&, Receiver& receiver, const schwi::PacketReceived& event) {
            const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(event.payload.data()), event.payload.size());
            const auto packet = mesh::decode(bytes);
            if (!packet || bytes.size() != size || receiver.heard.at(packet->id.sequence)++)
                throw std::runtime_error("invalid, duplicate or wrong-sized calibration reception");
        }));
    const auto source = simulation.add_device(devices);
    simulation.set_position(source, {0, 0});
    std::vector<schwi::DeviceHandle> listeners;
    for (int i = 5; i < argc; ++i) {
        const double metres = std::stod(argv[i]);
        if (!(metres > 0) || !std::isfinite(metres)) throw std::invalid_argument("invalid distance");
        const auto device = simulation.add_device(devices);
        simulation.set_position(device, {metres, 0});
        listeners.emplace_back(device);
    }
    for (std::size_t i = 0; i < attempts; ++i)
        simulation.at(1s + interval * i, source, Send{i});
    simulation.run_until(schwi::Simulation::TimePoint{1s + interval * attempts + 1s});
    if (audit) {
        // Diagnostic rerun. Check whether each isolated outcome agrees with the ns-3
        // preamble detection threshold. The ordinary calibration disables Schwi logging.
        std::array<std::size_t, 4> tally{};
        for (const auto& event : simulation.log()) {
            using Kind = schwi::LogEntry::Kind;
            if (event.kind == Kind::PacketDropped || event.kind == Kind::PacketDelivered) {
                const auto received = event.kind == Kind::PacketDelivered;
                ++tally[2 * (event.rssi >= -82.) + received];
            }
        }
        if (std::accumulate(tally.begin(), tally.end(), std::size_t{0}) != attempts * listeners.size())
            throw std::runtime_error("RSSI audit did not see every attempt");
        std::cerr << run << ',' << size;
        for (auto count : tally) std::cerr << ',' << count;
        std::cerr << '\n';
    }
    for (std::size_t i = 0; i < listeners.size(); ++i) {
        const auto& heard = simulation.state<Receiver>(listeners[i]).heard;
        const auto received = std::count(heard.begin(), heard.end(), 1);
        std::cout << run << ',' << size << ',' << argv[5+i] << ',' << attempts << ',' << received << ',';
        for (auto rx : heard) std::cout << unsigned(rx);
        std::cout << '\n';
    }
}
