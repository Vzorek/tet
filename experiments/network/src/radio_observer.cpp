#include "radio_observer.hpp"
#include "bricks/tet/radio/frames.hpp"
#include "bricks/tet/session_control.hpp"
#include <ns3/node-list.h>
#include <ns3/node.h>
#include <ns3/wifi-mpdu.h>
#include <ns3/simulator.h>
#include <ns3/txop.h>
#include <ns3/wifi-mac-queue.h>
#include <ns3/wifi-mac.h>
#include <ns3/wifi-net-device.h>
#include <ns3/wifi-phy.h>
#include <ns3/wifi-phy-state-helper.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>

namespace tet_eval_radio {
namespace sw = bricks::schwi;
namespace mesh = bricks::disnet::mesh;
namespace tet = bricks::tet;
namespace {
using Ns = std::int64_t;
constexpr Ns second = 1'000'000'000;
constexpr Ns millisecond = 1'000'000;
constexpr std::uint64_t root_mac = 0x020000000000ULL;
using Key = std::tuple<std::size_t, std::uint16_t, std::uint32_t>;

std::size_t index(std::uint64_t mac, std::size_t n) {
    if (mac < root_mac || mac - root_mac >= n)
        throw std::runtime_error("unexpected station identity in radio trace");
    return mac - root_mac;
}
std::size_t index(const mesh::StationId& mac, std::size_t n) {
    std::uint64_t num = 0;
    for (unsigned i = 0; i < 6; ++i)
        num = (num << 8) | mac.data()[i];
    return index(num, n);
}
bool selected(unsigned tag) {
    return tag == 'R' || tag == tet::UplinkFrame::tag || tag == tet::AckFrame::tag;
}
std::ofstream csv(const std::filesystem::path& dir, const char* name, const char* header) {
    std::ofstream out;
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.open(dir / name);
    out << std::setprecision(14) << header << '\n';
    return out;
}
} // namespace

struct RadioObserver::Impl {
    struct Bin {
        std::uint64_t original = 0, forwarded = 0, offered = 0, phy_tx = 0, rx = 0, missed = 0, drop = 0, expired = 0,
                      queue_peak = 0;
        Ns tx_ns = 0, rx_ns = 0, cca_ns = 0;
    };
    struct Class {
        std::size_t original = 0, forwarded = 0, bytes = 0, offered = 0;
    };
    std::size_t count;
    std::uint64_t run;
    std::filesystem::path dir;
    bool enabled;
    std::vector<std::vector<Bin>> bins;
    std::map<std::tuple<Ns, std::size_t, unsigned>, Class> classes;
    std::map<Key, unsigned> initial_ttl;
    std::ofstream messages, deliveries;
    Ns attached = -1;
    std::vector<std::pair<Ns, std::uint32_t>> queue_state;

    Impl(std::size_t n, std::uint64_t r, const std::filesystem::path& d, bool on)
        : count(n), run(r), dir(d), enabled(on), queue_state(n) {
        if (!enabled)
            return;
        messages = csv(dir, "radio_messages.csv",
                       "origin,boot,sequence,tag,t_ms,ttl,kind,session,owner,epoch,first,last,register_seq");
        deliveries = csv(dir, "radio_deliveries.csv", "origin,boot,sequence,tag,t_ms,node,ttl,traversals");
    }
    Bin& bin(Ns ns, std::size_t node) {
        const std::size_t i = ns / second;
        if (bins.size() <= i)
            bins.resize(i + 1);
        if (bins[i].empty())
            bins[i].resize(count);
        return bins[i].at(node);
    }
    void submitted(Ns t, std::size_t src, const std::vector<std::byte>& raw) {
        const auto packet = mesh::decode({reinterpret_cast<const std::uint8_t*>(raw.data()), raw.size()});
        if (!packet || packet->payload.empty())
            throw std::runtime_error("expected an encoded Tet mesh datagram");
        auto& p = *packet;
        const auto origin = index(p.id.origin, count);
        const auto tag = static_cast<unsigned>(p.payload.front());
        const auto elements = std::max<std::size_t>(1, (raw.size() + 249) / 250);
        const auto air = 192 + 8 * (24 + 4 + 8 + 7 * elements + raw.size());
        auto& b = bin(t, src);
        auto& c = classes[{t / second, src, tag}];
        b.offered += air;
        c.offered += air;
        c.bytes += raw.size();
        if (src != origin) {
            ++b.forwarded;
            ++c.forwarded;
            return;
        }
        ++b.original;
        ++c.original;
        if (!selected(tag))
            return;
        initial_ttl[{origin, p.id.boot, p.id.sequence}] = p.ttl;
        const auto prefix = [&] {
            messages << origin << ',' << p.id.boot << ',' << p.id.sequence << ',' << tag << ','
                     << static_cast<double>(t) / millisecond << ',' << unsigned(p.ttl) << ',' << unsigned(p.kind) << ',';
        };
        if (tag == 'R') {
            auto reg = tet::decode_register_packet(p.payload);
            prefix();
            messages << reg.state.session << ",,,,," << reg.state.seq << '\n';
        } else if (tag == tet::UplinkFrame::tag) {
            auto ul = tet::UplinkFrame::read(p.payload);
            if (!ul || !ul->count)
                throw std::runtime_error("invalid Tet uplink");
            prefix();
            messages << ul->session << ',' << index(ul->owner, count) << ',' << ul->epoch << ',' << ul->first << ','
                     << ul->first + ul->count - 1 << ",\n";
        } else {
            auto ack = tet::AckFrame::read(p.payload);
            if (!ack)
                throw std::runtime_error("invalid Tet acknowledgement");
            for (const auto& item : ack->entries()) {
                prefix();
                messages << ack->session << ',' << index(item.owner, count) << ',' << item.epoch << ",,"
                         << item.sequence << ",\n";
            }
        }
    }
    void received(const sw::RadioOutcome& o) {
        const Ns now = ns3::Simulator::Now().GetNanoSeconds();
        if (std::isnan(o.rssi)) {
            // Schwi reports a sender MAC rejection once for EACH destination. Pick a canonical peer.
            if (o.target.value == (o.source.value == 0 ? 1u : 0u))
                ++bin(now, o.source.value).drop;
        } else {
            auto& b = bin(now, o.target.value);
            if (o.received)
                ++b.rx;
            else
                ++b.missed;
        }
    }
    void state(std::size_t node, ns3::Time start, ns3::Time len, ns3::WifiPhyState s) {
        using State = ns3::WifiPhyState;
        if (s != State::TX && s != State::RX && s != State::CCA_BUSY)
            return;
        const auto end = (start + len).GetNanoSeconds();
        Ns t = std::max<Ns>(start.GetNanoSeconds(), attached);
        if (s == State::TX && t == start.GetNanoSeconds())
            ++bin(t, node).phy_tx;
        while (t < end) {
            auto next = std::min<Ns>(end, (t / second + 1) * second);
            auto& b = bin(t, node);
            auto& dest = s == State::TX ? b.tx_ns : s == State::RX ? b.rx_ns : b.cca_ns;
            dest += next - t;
            t = next;
        }
    }
    void queue(std::size_t node, std::uint32_t old, std::uint32_t next) {
        const Ns t = ns3::Simulator::Now().GetNanoSeconds();
        auto& last = queue_state.at(node);
        if (last.second != old)
            throw std::runtime_error("discontinuous Wi-Fi queue trace");
        // If a nonempty queue carries across bins without any event, its previous value still counts.
        if (old)
            for (Ns k = last.first / second; k * second < t; ++k) {
                auto& v = bin(k * second, node).queue_peak;
                v = std::max<std::uint64_t>(v, old);
            }
        auto& peak = bin(t, node).queue_peak;
        peak = std::max<std::uint64_t>(peak, next);
        last = {t, next};
    }
    void mac_drop(std::size_t node, ns3::WifiMacDropReason reason, ns3::Ptr<const ns3::WifiMpdu>) {
        if (reason == ns3::WIFI_MAC_DROP_EXPIRED_LIFETIME)
            ++bin(ns3::Simulator::Now().GetNanoSeconds(), node).expired;
    }
    class Backend final : public sw::RadioBackend {
        Impl& obs;
        std::unique_ptr<sw::RadioBackend> base;

      public:
        Backend(Impl& o, std::unique_ptr<sw::RadioBackend> b) : obs(o), base(std::move(b)) {}
        void initialize(std::uint64_t seed, std::function<void(sw::RadioOutcome)> cb) override {
            base->initialize(seed, [this, cb = std::move(cb)](sw::RadioOutcome o) {
                obs.received(o);
                cb(std::move(o));
            });
        }
        void set_position(TimePoint t, sw::DeviceHandle d, sw::Position pos) override {
            base->set_position(t, d, pos);
        }
        void transmit(TimePoint t, sw::DeviceHandle d, std::vector<std::byte> bytes) override {
            obs.submitted(std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count(), d.value,
                          bytes);
            base->transmit(t, d, std::move(bytes));
        }
        std::optional<TimePoint> next_event_time() const override {
            return base->next_event_time();
        }
        void dispatch_next() override {
            base->dispatch_next();
        }
        std::string_view name() const override {
            return base->name();
        }
    };
};
RadioObserver::RadioObserver(std::size_t count, std::uint64_t run, const std::filesystem::path& out, bool enabled)
    : p(std::make_unique<Impl>(count, run, out, enabled)) {}
RadioObserver::~RadioObserver() = default;
auto RadioObserver::factory() -> std::function<std::unique_ptr<sw::RadioBackend>()> {
    auto base = sw::ns3_radio({.mode = sw::Ns3RadioMode::EspNow,
                               .esp_now_version = sw::EspNowVersion::V2,
                               .channel = 1,
                               .tx_power_dbm = 20,
                               .rng_run = p->run,
                               .path_loss_exponent = 4.7,
                               .fading_m = 1.0});
    if (!p->enabled)
        return base;
    return [this, base] { return std::make_unique<Impl::Backend>(*p, base()); };
}
void RadioObserver::attach_phy() {
    if (!p->enabled)
        return;
    if (p->attached >= 0)
        throw std::logic_error("radio traces already attached");
    p->attached = ns3::Simulator::Now().GetNanoSeconds();
    std::set<std::size_t> seen;
    for (auto it = ns3::NodeList::Begin(); it != ns3::NodeList::End(); ++it) {
        for (unsigned j = 0; j < (*it)->GetNDevices(); ++j) {
            auto dev = ns3::DynamicCast<ns3::WifiNetDevice>((*it)->GetDevice(j));
            if (!dev)
                continue;
            std::uint8_t addr[6];
            ns3::Mac48Address::ConvertFrom(dev->GetAddress()).CopyTo(addr);
            const std::size_t node = (std::size_t(addr[3]) << 16) | (std::size_t(addr[4]) << 8) | addr[5];
            if (node >= p->count || !seen.insert(node).second)
                throw std::runtime_error("unrecognised ns-3 radio node");
            auto state = dev->GetPhy()->GetState();
            auto q = dev->GetMac()->GetTxop()->GetWifiMacQueue();
            p->queue_state[node] = {p->attached, q->GetNPackets()};
            p->bin(p->attached, node).queue_peak = q->GetNPackets();
            if (!state->TraceConnectWithoutContext("State", ns3::MakeCallback(&Impl::state, p.get()).Bind(node)) ||
                !q->TraceConnectWithoutContext("PacketsInQueue", ns3::MakeCallback(&Impl::queue, p.get()).Bind(node)) ||
                !dev->GetMac()->TraceConnectWithoutContext("DroppedMpdu",
                                                           ns3::MakeCallback(&Impl::mac_drop, p.get()).Bind(node)))
                throw std::runtime_error("cannot attach ns-3 measurement trace");
        }
    }
    if (seen.size() != p->count)
        throw std::runtime_error("incomplete ns-3 radio setup before trace attachment");
}
void RadioObserver::deliver(double ms, std::size_t node, const mesh::Received& m) {
    if (!p->enabled || m.payload.empty() || !selected(m.payload.front()))
        return;
    const auto origin = index(m.id.origin, p->count);
    if (node == origin)
        return; // Local loopback has no radio traversal.
    auto it = p->initial_ttl.find({origin, m.id.boot, m.id.sequence});
    if (it == p->initial_ttl.end() || it->second <= m.ttl)
        throw std::runtime_error("missing origin TTL of delivered message");
    p->deliveries << origin << ',' << m.id.boot << ',' << m.id.sequence << ',' << unsigned(m.payload.front()) << ','
                  << ms << ',' << node << ',' << unsigned(m.ttl) << ',' << it->second - m.ttl << '\n';
}
void RadioObserver::write(std::uint64_t end_ms) {
    if (!p->enabled)
        return;
    p->messages.flush();
    p->deliveries.flush();
    auto bins = csv(p->dir, "radio_bins.csv",
                    "t_ms,node,original,forwarded,offered_us,phy_tx,tx_us,rx_us,cca_us,radio_rx,radio_missed,mac_drop,"
                    "mac_expired,mac_queue_peak");
    for (std::size_t node = 0; node < p->count; ++node) {
        const auto [start, depth] = p->queue_state[node];
        if (depth)
            for (Ns k = start / second; k * 1000 < static_cast<Ns>(end_ms); ++k) {
                auto& q = p->bin(k * second, node).queue_peak;
                q = std::max<std::uint64_t>(q, depth);
            }
    }
    // Deliberately omit the partial final second from per-bin metrics. Detailed event files retain it.
    for (Ns k = 0; k < static_cast<Ns>(end_ms / 1000); ++k)
        for (std::size_t node = 0; node < p->count; ++node) {
            const auto& b = p->bin(k * second, node);
            bins << k * 1000 << ',' << node << ',' << b.original << ',' << b.forwarded << ',' << b.offered << ',';
            if (k * second >= p->attached && p->attached >= 0)
                bins << b.phy_tx << ',' << b.tx_ns / 1000. << ',' << b.rx_ns / 1000. << ',' << b.cca_ns / 1000.;
            else
                bins << ",,,";
            bins << ',' << b.rx << ',' << b.missed << ',' << b.drop << ',';
            if (k * second >= p->attached && p->attached >= 0)
                bins << b.expired << ',' << b.queue_peak;
            else
                bins << ',';
            bins << '\n';
        }
    auto classes = csv(p->dir, "radio_classes.csv", "t_ms,node,tag,original,forwarded,bytes,offered_us");
    for (const auto& [key, v] : p->classes) {
        auto [k, node, tag] = key;
        if (k < static_cast<Ns>(end_ms / 1000))
            classes << k * 1000 << ',' << node << ',' << tag << ',' << v.original << ',' << v.forwarded << ','
                    << v.bytes << ',' << v.offered << '\n';
    }
}
} // namespace tet_eval_radio
