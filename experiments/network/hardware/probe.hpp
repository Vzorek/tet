#pragma once
#include "bricks/disnet/network.hpp"
#include <array>
#include <algorithm>
#include <cstdint>
#include <limits>

// This application is shared verbatim by the board and Schwi builds.
namespace benchprobe {
namespace mesh = bricks::disnet::mesh;
using Station = mesh::StationId;
constexpr size_t capacity = 192;
constexpr uint32_t missing = std::numeric_limits<uint32_t>::max();
constexpr uint32_t window_ms = 6000, deadline_ms = 2000;
struct Sample {
    uint32_t offer_ms = missing, request_ms = missing, ack_ms = missing;
    int admission = -1, ack_admission = -1, request_hops = 0, ack_hops = 0;
};
struct Trial {
    std::array<Sample, capacity> samples{};
    uint32_t token = 0, interval = 0, start_ms = 0;
    size_t index = 0;
    int role = 0; // 0 issuer, 1 relay, 2 echoer
    Station peer{};
    bool armed = false;
    size_t count() const { return (window_ms + interval - 1) / interval; }
    void reset(uint32_t t, int r, uint32_t step, Station target) {
        token = t; role = r; interval = step; peer = target;
        index = 0; armed = false; samples.fill(Sample{});
    }
    void start(uint32_t now) { start_ms = now; armed = true; }

    template<class Send> void issue(uint32_t now, Send&& send) {
        if (!armed || role != 0) return;
        while (index < count() && now - start_ms >= interval * index) {
            auto& row = samples[index];
            std::array<uint8_t,32> bytes{0xab, 0x31};
            mesh::wire::put(bytes, 2, token, 4);
            mesh::wire::put(bytes, 6, index, 2);
            row.offer_ms = now;
            row.admission = static_cast<int>(send(options(), bytes));
            ++index;
        }
    }
    template<class Send> void receive(const mesh::Received& m, uint32_t now, Send&& send) {
        const auto p = m.payload;
        if (p.size()!=32 || p[0]!=0xab || mesh::wire::get(p,2,4)!=token || !interval) return;
        auto id = mesh::wire::get(p,6,2);
        if (id >= count() || id >= capacity || m.id.origin != peer) return;
        auto& row = samples[id];
        if (role == 2 && p[1] == 0x31 && row.request_ms == missing) {
            row.request_ms = now; row.request_hops = 3-m.ttl;
            std::array<uint8_t,32> reply;
            std::copy(p.begin(), p.end(), reply.begin()); reply[1] = 0x32;
            row.ack_admission = static_cast<int>(send(options(), reply));
        } else if (role == 0 && p[1] == 0x32 && row.ack_ms == missing) {
            row.ack_ms = now; row.ack_hops = 3-m.ttl;
        }
    }
    mesh::SendOptions options() const {
        return {.kind=mesh::Kind::Flood,.ttl=3,.targets=std::span(&peer,1),.priority=4};
    }
};
}
