#include "support/flag_race_field.hpp"
#include "radio_observer.hpp"

#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <set>
#include <stdexcept>
#include <string_view>

#ifndef TET_SCHWI_NS3
#error The network evaluation requires Schwi's ns-3 ESP-NOW backend
#endif

namespace {

struct EvalConfig {
    std::string scenario, layout = "grid", policy = "adaptive", load = "ordinary", management = "current";
    int devices = 50, seed = 1, duration_s = 0;
    bool observer = true;
    std::filesystem::path packages, out;
};

tet_eval_radio::RadioObserver* radio_trace = nullptr;

// Real Tet Node instances backed by the flag-race game's compiled package. The additions here
// schedule input without advancing time, observe service at the mesh boundary, and set test policies.
struct EvalField : Field {
    const EvalConfig& cfg;
    std::vector<std::size_t> blank_nodes;
    std::vector<std::pair<double,double>> xy;
    std::ofstream counters;
    std::chrono::milliseconds origin{0};

    explicit EvalField(const EvalConfig& config, std::vector<std::size_t> blank = {})
        : Field((config.devices - 1) / 2, config.devices - 1 - (config.devices - 1) / 2, blank),
          cfg(config), blank_nodes(std::move(blank)), xy(count), counters(cfg.out / "counters.csv") {
        counters.exceptions(std::ios::badbit | std::ios::failbit);
        counters << "time_ms,phase,node,x_m,y_m,ttl,offered_frames,offered_us,raw_rx,local,forwarded,dropped_expiry,dropped_pool,dropped_egress,dropped_radio,application_submits,duplicate_rx,evicted,seen_evicted,packet_high_water,arena_high_water_bytes,queued_mesh,queued_mesh_bytes,queued_radio\n";
        // Place the devices on the fixture's assembly circle. Blank arrivals wait outside radio range.
        for (std::size_t i = 0; i < count; ++i) {
            cluster(i);
            if (std::find(blank_nodes.begin(), blank_nodes.end(), i) != blank_nodes.end())
                away(i);
            auto& resident_node = resident(i);
            resident_node.network->receive = [this, i](const bricks::disnet::mesh::Received& m) {
                if (cfg.observer)
                    radio_trace->deliver(std::chrono::duration<double, std::milli>(sim.now().time_since_epoch()).count(), i, m);
                node(i).receive(m);
            };
        }
    }

    void place(std::size_t i, double x, double y = 0) {
        Field::place(i, x, y);
        xy.at(i) = {x, y};
    }

    void cluster(std::size_t i) {
        const double a = 2 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(count);
        place(i, 2.4 * std::cos(a), 2.4 * std::sin(a));
    }

    void away(std::size_t i) {
        place(i, 1000. * (i + 1));
    }

    void action(std::size_t i, std::function<void(Node&,std::uint64_t)> callback) {
        sim.at(now, nodes.at(i), Act{.run = [&, i](std::uint64_t local){ callback(node(i), local); }});
        sim.run_until(schwi::Simulation::TimePoint{now});
    }

    bool claim(std::size_t i) {
        auto& n = node(i);
        const auto before = n.partial() ? n.partial()->outbox().made() : 0;
        action(i, [](Node& player, std::uint64_t) { player.hardware().post<Claim>(); });
        return n.partial() && n.partial()->outbox().made() > before;
    }

    bool award_now(int team_number) {
        bool ok = false;
        action(root, [&](Node& n, std::uint64_t local) {
            ok = n.input(team_number == Red ? "award-red" : "award-blue", local);
        });
        return ok;
    }

    void prepare() {
        action(root, [this](Node& n, std::uint64_t local) { n.create_session(setup, local); });
        pass(3000ms);
        action(root, [](Node& n, std::uint64_t local) { n.start(local); });
        pass(8000ms);
        for (int k = 0; k < 4; ++k) {
            if (!award_now(k % 2))
                throw std::runtime_error("preconditioning award was refused");
            pass(1000ms);
        }
        pass(5000ms);
        std::ofstream log(cfg.out / "acquisition.csv");
        log << "node,sim_ms,scheduled_arrival_later,loaded,active,team_points,root_admitted,self_admitted,owner\n";
        bool ready = true;
        for (std::size_t i = 0; i < count; ++i) {
            const bool blank = std::find(blank_nodes.begin(), blank_nodes.end(), i) != blank_nodes.end();
            const auto loaded = node(i).status() == Status::Loaded;
            const auto active = node(i).device().active();
            const auto points = loaded ? lvar(i, static_cast<std::uint8_t>(team(i))) : 0;
            const auto* at_root = node(root).device().state().admission(mac(i));
            const auto* at_player = node(i).device().state().admission(mac(i));
            const auto owner = at_root ? at_root->owner : 0;
            log << i << ',' << now.count() << ',' << blank << ',' << loaded << ',' << active << ',' << points << ',' << bool(at_root) << ',' << bool(at_player) << ',' << owner << '\n';
            if (!blank && (!loaded || !active || points < 10 || (i != root && (!at_root || !at_player))))
                ready = false;
        }
        if (!ready)
            throw std::runtime_error("session preparation did not finish in common 20 s window; see acquisition.csv");
        if (cfg.policy != "adapted" && cfg.policy != "adaptive") {
            flood_ttl = static_cast<std::uint8_t>(std::stoi(cfg.policy));
            fix_join_ttl = true;
        }
        radio_trace->attach_phy();
        reset_window();
    }

    void reset_window() {
        origin = now;
        std::ofstream(cfg.out / "window.csv") << "sim_origin_ms\n" << origin.count() << '\n';
    }

    auto elapsed_ms() const { return (now - origin).count(); }

    void sample(std::string_view phase_name) {
        for (std::size_t i = 0; i < count; ++i) {
            auto& r = resident(i);
            const auto& s = r.network->mesh().stats();
            const auto& a = r.air;
            const auto ttl = flood_ttl ? flood_ttl : node(i).airtime().flood().ttl();
            counters << std::setprecision(15) << elapsed_ms() << ',' << phase_name << ',' << i << ','
                     << xy[i].first << ',' << xy[i].second << ',' << int(ttl) << ',' << a._sent << ',' << a._air
                     << ',' << r.network->air_heard().frames << ',' << a._local << ',' << a._sent - a._local
                     << ',' << s.expired << ',' << s.pool_dropped << ',' << s.egress_dropped << ','
                     << r.network->link().overflow() << ',' << r.frames << ',' << s.duplicates << ',' << s.evicted
                     << ',' << s.seen_evicted << ',' << s.packet_high_water << ',' << s.arena_high_water << ',' << r.network->mesh().evaluation_pending() << ','
                     << r.network->mesh().evaluation_pending_bytes() << ',' << r.network->link().evaluation_pending() << '\n';
        }
    }

    ~EvalField() {
        if (std::uncaught_exceptions() == 0) {
            radio_trace->write(now.count());
            std::ofstream(cfg.out / "window.csv") << "sim_origin_ms,sim_end_ms\n"
                                                  << origin.count() << ',' << now.count() << '\n';
        }
    }
};

#include "ttl.inc"
#include "scale.inc"
#include "traffic.inc"

EvalConfig arguments(int argc, char** argv) {
    EvalConfig c;
    for (int i = 1; i < argc; i += 2) {
        if (i + 1 == argc)
            throw std::invalid_argument("missing value for " + std::string(argv[i]));
        const std::string key = argv[i], value = argv[i+1];
        if (key == "--scenario") c.scenario = value;
        else if (key == "--devices") c.devices = std::stoi(value);
        else if (key == "--seed") c.seed = std::stoi(value);
        else if (key == "--duration-s") c.duration_s = std::stoi(value);
        else if (key == "--layout") c.layout = value;
        else if (key == "--policy") c.policy = value;
        else if (key == "--load") c.load = value;
        else if (key == "--management") c.management = value;
        else if (key == "--packages") c.packages = value;
        else if (key == "--out") c.out = value;
        else if (key == "--observer" && (value == "off" || value == "on")) c.observer = value == "on";
        else throw std::invalid_argument("unknown option or value: " + key + " " + value);
    }
    const std::set<std::string> policies{"adaptive","adapted","3","6","10","16"};
    if (c.devices < 3 || c.devices > 100 || c.seed < 1 || c.duration_s < 0 || !policies.contains(c.policy)
        || c.out.empty() || c.packages.empty() || !std::set<std::string>{"propagation","ttl","scale","traffic"}.contains(c.scenario))
        throw std::invalid_argument("invalid scenario, population, policy, seed, duration, package or output path");
    return c;
}

} // namespace

int main(int argc, char** argv) {
    try {
        const auto c = arguments(argc, argv);
        std::filesystem::create_directories(c.out);
        std::ofstream config(c.out / "config.csv");
        config << "key,value\nscenario," << c.scenario << "\nlayout," << c.layout << "\npolicy," << c.policy
               << "\nload," << c.load << "\nmanagement," << c.management << "\ndevices," << c.devices
               << "\nseed," << c.seed << "\nduration_s," << c.duration_s << "\nobserver," << c.observer
               << "\npackages," << std::quoted(c.packages.string()) << '\n';
        config.close();
        use_ns3 = true;
        measurement_seed = c.seed;
        queue_at_reception = true;
        package = read_package(c.packages.string(), "flag-race");
        tet_eval_radio::RadioObserver trace(c.devices, c.seed, c.out, c.observer);
        radio_trace = &trace;
        configure_simulation = [&](schwi::Config& config) { config.radio_backend_factory = trace.factory(); };
        if (c.scenario == "scale") run_scale(c);
        else if (c.scenario == "traffic") run_traffic(c);
        else run_ttl(c);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "tet_network_eval: " << e.what() << '\n';
        return 1;
    }
}
