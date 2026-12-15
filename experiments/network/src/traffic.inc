// Factorial intervention on an ongoing transfer. All four cells share an identical pre-intervention path.
void run_traffic(const EvalConfig& c) {
    const bool no_forward = c.management == "no_forward" || c.management == "neither";
    const bool no_app = c.management == "no_app" || c.management == "neither";
    require(c.management == "current" || no_forward || no_app, "unknown traffic management configuration");
    require(c.devices >= 4, "traffic scenario needs at least four devices");
    const int duration = (c.duration_s > 0 ? c.duration_s : 40) * 1000;
    require(duration >= 15000, "traffic observation needs at least 15 seconds");
    const auto downloader = static_cast<std::size_t>(c.devices - 1);
    package = tet::test::package_variant(package, {.name="flag-race-transfer", .revision=1, .padding=22'000});
    EvalField f(c, {downloader});
    f.place(downloader, 100000, 0);
    f.node(downloader).library().put(f.node(root).library().read(tet::setup_id(f.setup)));
    f.prepare();
    const auto game = f.node(root).device().state().game;
    require(!f.node(downloader).library().contains(game), "the late device must lack the package");
    const auto session = f.node(root).device().state().session;
    const auto start = f.now;
    std::ofstream events(c.out / "traffic_events.csv"), operations(c.out / "traffic_operations.csv"),
                  classes(c.out / "traffic_classes.csv");
    events << "time_ms,event,device,value\n";
    operations << "op_id,kind,device,issued_ms,received_ms,ack_ms,outcome,stimulus\n";
    classes << "time_ms,device,tag,generated\n";
    auto event = [&](int time, const char* name, std::size_t at, auto value) {
        events << time << ',' << name << ',' << at << ',' << value << '\n';
    };
    event(0, "window_start_sim_ms", root, start.count());
    std::vector<std::map<std::uint8_t, std::size_t>> initial_counts;
    for (std::size_t i = 0; i < f.count; ++i) initial_counts.push_back(f.resident(i).sent);
    auto sample_classes = [&](int t) {
        for (std::size_t i = 0; i < f.count; ++i)
            for (const auto& [tag, count] : f.resident(i).sent)
                classes << t << ',' << i << ',' << unsigned(tag) << ',' << count - initial_counts[i][tag] << '\n';
    };
    f.sample("traffic");
    struct Operation {
        std::string kind;
        std::size_t device;
        int issued;
        std::uint64_t sequence;
        bool admitted;
        int received = -1, ack = -1;
        std::string stimulus = "scheduled";
    };
    std::vector<Operation> ops;
    std::vector<std::size_t> actors;
    for (std::size_t i = 1; i < downloader; ++i) actors.push_back(i);
    std::mt19937_64 work(std::uint64_t(c.seed) * 1000 + 937);
    std::size_t cursor = actors.size();
    auto command = [&](int t, bool pause) {
        const auto before = f.node(root).device().state().seq;
        f.action(root, [pause](Node& n, std::uint64_t local) {
            if (pause) n.pause(local); else n.start(local);
        });
        const auto seq = f.node(root).device().state().seq;
        event(t, pause ? "pause_issued" : "resume_issued", root, seq);
        for (std::size_t i = 1; i < f.count; ++i)
            ops.push_back({pause ? "pause" : "resume", i, t, seq, seq > before});
    };
    auto request = [&](int t, std::size_t i, const char* stimulus) {
        const auto prior = f.run(i).outbox().made();
        f.claim(i);
        const auto seq = f.run(i).outbox().made();
        ops.push_back({"claim", i, t, seq, seq == prior + 1, -1, -1, stimulus});
    };
    auto wave = actors;
    std::shuffle(wave.begin(), wave.end(), std::mt19937_64{std::uint64_t(c.seed)*1000+953});
    auto pulse = [&](int t, int since) {
        for (int step = 0; step < 4; ++step) {
            if (since != 20 + 40*step) continue;
            const std::size_t active = c.load == "burst" ? wave.size() : std::min<std::size_t>(4, wave.size());
            for (std::size_t j = step; j < active; j += 4) request(t, wave[j], "pulse");
        }
    };
    std::uint64_t deferrals = 0;
    int treatment = -1;
    std::size_t prefix = 0;
    bool loaded = false, complete = false, resumed = false;
    for (int t = 0; t <= duration; t += 20) {
        if (t == 2000) {
            f.place(downloader, 1, 0);
            event(t, "package_begin", downloader, package.size());
        }
        if (t >= 2000 && !complete) {
            const auto& n = f.node(downloader);
            complete = f.node(downloader).library().contains(game);
            const auto received = complete ? package.size() : n.replicator().evaluation_assembled_bytes(game);
            if (prefix != received) {
                prefix = received;
                event(t, "package_progress", downloader, prefix);
            }
            if (complete) event(t, "package_complete", downloader, prefix);
            if (treatment < 0 && prefix && !complete && t <= duration - 5000) {
                treatment = t;
                f.sample("treatment_start");
                if (t % 1000) sample_classes(t);
                event(t, "treatment_started", downloader, prefix);
                event(t, "pending_game_pieces", root, f.node(root).replicator().evaluation_pending_pieces(game));
                for (std::size_t i = 0; i < f.count; ++i) {
                    const auto& resident = f.resident(i);
                    event(t, "pending_rx_frames", i, resident.inbox.size()+resident.network->link().evaluation_pending());
                    deferrals += resident.network->mesh().evaluation_forward_deferrals;
                    event(t, "pending_mesh_frames", i, resident.network->mesh().evaluation_pending());
                }
                bricks::disnet::mesh::Mesh::evaluation_unlimited = no_forward;
                tet::Airtime::evaluation_unlimited = no_app;

            }
        }
        if (treatment >= 0) {
            const auto dt = t - treatment;
            pulse(t, dt);
            if (c.load == "burst" && dt >= 3200 && dt < 11000) pulse(t, (dt-3200) % 2000);
            if (dt == 200) {
                event(t, "prefix_at_pause", downloader, prefix);
                command(t, true);
            }
        }
        if (treatment >= 0 && t == treatment + 2200) {
            command(t, false);
            resumed = true;
        }
        if (!loaded && f.node(downloader).status() == Status::Loaded) {
            loaded = true;
            event(t, "session_loaded", downloader, 1);
        }
        if (t < duration - 5000 && t % 500 == 0) {
            if (cursor == actors.size()) {
                std::shuffle(actors.begin(), actors.end(), work);
                cursor = 0;
            }
            const auto i = actors[cursor++];
            request(t, i, "scheduled");
        }
        for (auto& op : ops) {
            if (!op.admitted) continue;
            const auto i = op.device;
            if (op.kind == "claim") {
                if (op.received < 0 && f.referee().applied(mac(i)) >= op.sequence) op.received = t;
                if (op.ack < 0 && f.run(i).outbox().acked() >= op.sequence) op.ack = t;
            } else if (op.received < 0) {
                const auto& d = f.node(i).device();
                // A register arriving after resume can contain the pause, without ever stopping this player.
                if (d.state().session == session && d.state().seq >= op.sequence &&
                    d.state().timeline.running() == (op.kind == "resume")) {
                    // A later running state can supersede an earlier pause; the predicate above requires an observed pause.
                    op.received = t;
                    event(t, op.kind == "pause" ? "pause_received" : "resume_received", i, op.sequence);
                }
            }
        }
        if (t > 0 && t % 1000 == 0) {
            f.sample("traffic");
            sample_classes(t);
        }
        if (t < duration) f.pass(20ms);
    }
    if (treatment < 0 || !resumed) {
        for (std::size_t i = 1; i < f.count; ++i) {
            if (treatment < 0) ops.push_back({"pause", i, -1, 0, false});
            if (!resumed) ops.push_back({"resume", i, -1, 0, false});
        }
    }
    std::size_t id = 0;
    auto cell = [](int v){ return v < 0 ? std::string{} : std::to_string(v); };
    for (const auto& op : ops) {
        const char* outcome = op.issued < 0 ? "not_issued" : !op.admitted ? "refused" : op.received < 0 ? "pending" :
            op.kind == "claim" && op.ack < 0 ? "unacknowledged" : "complete";
        operations << ++id << ',' << op.kind << ',' << op.device << ',' << cell(op.issued) << ',' << cell(op.received)
                   << ',' << cell(op.ack) << ',' << outcome << ',' << op.stimulus << '\n';
    }
    if (treatment >= 0) {
        std::uint64_t total = 0;
        for (std::size_t i = 0; i < f.count; ++i)
            total += f.resident(i).network->mesh().evaluation_forward_deferrals;
        event(duration, "post_forward_credit_deferrals", root, total - deferrals);
    }
    event(duration, "window_end", root, duration);
    tet::Airtime::evaluation_unlimited = false;
    bricks::disnet::mesh::Mesh::evaluation_unlimited = false;
}
