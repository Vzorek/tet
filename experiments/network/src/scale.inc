// Dense-network workload, included after the real flag-race fixture and EvalField.
struct DenseOperation {
    enum Kind { Score, Request, Award } kind;
    std::size_t source, target;
    std::uint32_t sequence;
    std::int64_t issued;
    bool admitted;
    std::int64_t root_at = -1, finished = -1;
};

// LvarTable entries retain their position and only grow. An observation for one
// writer cannot be satisfied by a concurrent point scored by its teammate.
std::uint32_t dense_component(const partial::LvarTable& table, tet::DeviceId owner, std::uint8_t slot) {
    for (std::size_t k = 0; k < table.size(); ++k) {
        const auto e = table.entry(k);
        if (e.owner == owner && e.slot == slot)
            return e.value;
    }
    return 0;
}

void run_scale(const EvalConfig& c) {
    const bool idle = c.load == "idle", burst = c.load == "burst", heavy = c.load == "heavy";
    require(idle || burst || heavy || c.load == "ordinary", "scale load must be idle, burst, ordinary, or heavy");
    const auto duration = (c.duration_s > 0 ? c.duration_s : 45) * 1000;
    require(duration >= 12'000, "dense gameplay must last at least 12 seconds");
    const auto drain = 10'000;
    EvalField f(c);
    f.prepare();
    std::mt19937_64 layout(std::uint64_t(c.seed) * 1000 + 101);
    std::uniform_real_distribution<double> metre(0.0, 10.0);
    f.place(0, 5, 5);
    std::ofstream setup(c.out / "scale_setup.csv");
    setup << "node,x_m,y_m,ready,team_points,own_initial_score,window_start_sim_ms,window_ms,drain_ms\n";
    std::vector<std::pair<double,double>> coords(f.count, {5.,5.});
    for (std::size_t i = 1; i < f.count; ++i) {
        const double x = metre(layout), y = metre(layout);
        f.place(i, x, y);
        coords[i] = {x, y};
        f.action(i, [](Node& n, std::uint64_t){ n.hardware().post<Pick>(); });
    }
    f.pass(10'000ms);
    const auto start = f.now;
    for (std::size_t i = 0; i < f.count; ++i) {
        const auto slot = static_cast<std::uint8_t>(i ? f.team(i) : 0);
        const auto points = f.lvar(i, slot);
        const bool ready = f.node(i).status() == Status::Loaded && f.node(i).device().active();
        setup << i << ',' << coords[i].first << ',' << coords[i].second << ',' << ready << ',' << points << ','
              << dense_component(f.run(i).carrier()->lvars(), mac(i), slot) << ',' << start.count() << ','
              << duration << ',' << drain << '\n';
        require(ready && (!i || points >= 10), "dense player not ready for game or claim");
    }
    setup.close();
    struct Event {
        int at;
        std::size_t player;
        DenseOperation::Kind kind;
    };
    std::vector<Event> schedule;
    const auto period = heavy ? 5000 : 30'000;
    const auto finish = duration - 5000;
    for (std::size_t i = 1; i < f.count; ++i) {
        std::mt19937_64 actor(std::uint64_t(c.seed) * 1'000'000 + 900'000 + i);
        const unsigned score_phase = static_cast<unsigned>(actor() % 30'000);
        const auto claim_at = finish + 20 * static_cast<int>(actor() % 200);
        if (idle) continue;
        if (burst) {
            schedule.push_back({5000, i, DenseOperation::Request});
        } else {
            for (int at = static_cast<int>(score_phase % period / 20) * 20; at < finish; at += period)
                schedule.push_back({at, i, DenseOperation::Score});
            schedule.push_back({claim_at, i, DenseOperation::Request});
        }
    }
    if (!idle) {
        // Place the first organizer award exactly on the crowd burst.
        for (int at = 5000; at < duration; at += 10000)
            schedule.push_back({at, 0, DenseOperation::Award});
    }
    std::stable_sort(schedule.begin(), schedule.end(), [](const auto& a, const auto& b){ return a.at < b.at; });
    std::vector<DenseOperation> ops;
    std::vector<std::size_t> pending;
    auto append = [&](DenseOperation op) {
        if (op.admitted) pending.push_back(ops.size());
        ops.push_back(op);
    };
    auto issue = [&](const Event& e) {
        const auto i = e.player;
        if (e.kind == DenseOperation::Award) {
            const auto prior = f.referee().timeline_events();
            const auto accepted = f.award_now((e.at / 10000) % 2);
            const auto seq = f.referee().timeline_events();
            for (std::size_t j = 1; j < f.count; ++j)
                append({e.kind, 0, j, seq, e.at, accepted && seq == prior + 1, accepted ? e.at : -1});
        } else if (e.kind == DenseOperation::Request) {
            const auto prior = f.run(i).outbox().made();
            f.claim(i);
            const auto seq = f.run(i).outbox().made();
            append({e.kind, i, i, seq, e.at, seq == prior + 1});
        } else {
            const auto slot = static_cast<std::uint8_t>(f.team(i));
            const auto& table = f.run(i).carrier()->lvars();
            const auto prior = dense_component(table, mac(i), slot);
            f.action(i, [](Node& n, std::uint64_t){ n.hardware().post<Score>(); });
            const auto seq = dense_component(table, mac(i), slot);
            append({e.kind, i, 0, seq, e.at, seq == prior + 1});
        }
    };
    std::size_t next = 0;
    std::vector<std::uint32_t> scores(f.count, 0);
    std::vector<std::size_t> component_indices(f.count, std::numeric_limits<std::size_t>::max());
    std::size_t indexed = 0;
    auto observe = [&](int now) {
        if (pending.empty()) return;
        const auto& table = f.run(0).carrier()->lvars();
        for (; indexed < table.size(); ++indexed) {
            const auto entry = table.entry(indexed);
            if (entry.owner > mac(0) && entry.owner < mac(f.count)) {
                const auto i = static_cast<std::size_t>(entry.owner - mac(0));
                if (f.team(i) == entry.slot) component_indices[i] = indexed;
            }
        }
        for (std::size_t i = 1; i < f.count; ++i)
            if (component_indices[i] < table.size()) scores[i] = table.entry(component_indices[i]).value;
        std::erase_if(pending, [&](std::size_t k){
            auto& op = ops[k];
            if (op.kind == DenseOperation::Score && scores[op.source] >= op.sequence)
                op.root_at = op.finished = now;
            if (op.kind == DenseOperation::Request) {
                if (op.root_at < 0 && f.referee().applied(mac(op.source)) >= op.sequence) op.root_at = now;
                if (f.run(op.source).outbox().acked() >= op.sequence) op.finished = now;
            }
            if (op.kind == DenseOperation::Award && f.timeline_events(op.target) >= op.sequence) op.finished = now;
            return op.finished >= 0;
        });
    };
    f.reset_window();
    f.sample("baseline");
    for (int t = 0; t < duration + drain; t += 20) {
        while (next < schedule.size() && schedule[next].at == t) issue(schedule[next++]);
        f.pass(20ms);
        observe(t+20);
        if ((t+20) % 1000 == 0) f.sample(t+20 <= duration ? "measurement" : "drain");
    }
    require(next == schedule.size(), "all planned dense actions issued");
    std::ofstream out(c.out / "operations.csv");
    out << "kind,source,target,sequence,issue_ms,admitted,root_ms,completed_ms,window_end_ms\n";
    for (const auto& op : ops) {
        out << (op.kind == DenseOperation::Award ? "award" : op.kind == DenseOperation::Request ? "request" : "score")
            << ',' << op.source << ',' << op.target << ',' << op.sequence << ',' << op.issued << ',' << op.admitted << ',';
        if (op.root_at >= 0) out << op.root_at;
        out << ',';
        if (op.finished >= 0) out << op.finished;
        out << ',' << duration + drain << '\n';
    }
}
