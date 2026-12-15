// Experiment driver included after the real flag-race fixture and EvalField definition.
// The scheduler only introduces hardware inputs and mobility, and observes public runtime state.
struct PropagationTarget {
    double x, y;
};

struct PropagationStage {
    std::string name;
    int start_s, end_s;
    double start_spread, end_spread;
};

struct PropagationOp {
    unsigned id;
    std::string kind, phase;
    std::size_t source, target;
    long long issued, deadline;
    double distance;
    bool accepted;
    std::uint32_t sequence;
    std::uint64_t register_seq;
    std::optional<long long> observed;
};

std::vector<PropagationTarget> spread_positions(std::size_t count, bool grid) {
    std::vector<PropagationTarget> positions{{0, 0}};
    for (std::size_t i = 1; i < count; ++i) {
        if (!grid) {
            positions.push_back({12.0 * i, 0});
            continue;
        }
        // Five rows per column. Root occupies row 2 in column 0.
        const auto cell = i < 3 ? i-1 : i;
        positions.push_back({12.0 * (cell/5), 12.0 * (static_cast<int>(cell%5) - 2)});
    }
    return positions;
}

std::vector<PropagationStage> propagation_stages(bool moving, int seconds) {
    if (!moving) return {{"static", 0, seconds, 1, 1}};
    // At nominal duration: 480 s cooling, 120 s walk, 480 s spread,
    // 120 s return, 840 s cooling (14 downward probes from TTL 16).
    const int a = 480 * seconds / 2040, b = 600 * seconds / 2040;
    const int d = 1080 * seconds / 2040, e = 1200 * seconds / 2040;
    return {{"gather",0,a,0,0},{"walk_out",a,b,0,1},{"spread",b,d,1,1},
            {"walk_back",d,e,1,0},{"return",e,seconds,0,0}};
}

void run_ttl(const EvalConfig& c) {
    const bool mobile = c.layout == "moving";
    const bool grid = c.layout == "grid";
    if (!mobile && !grid && c.layout != "line")
        throw std::runtime_error("expected layout line, grid, or moving");
    const bool ttl_study = c.scenario == "ttl";
    const int seconds = c.duration_s > 0 ? c.duration_s : mobile ? 2040 : ttl_study ? 600 : 150;
    if (c.devices < 2 || seconds < (mobile ? 20 : 6))
        throw std::runtime_error("experiment needs at least two devices and time for phases and drain");
    const auto stages = propagation_stages(mobile, seconds);
    const auto spread = spread_positions(c.devices, grid);
    EvalField f(c);
    f.prepare();
    const auto t0 = f.now.count();
    std::ofstream locations(c.out/"locations.csv"), phase_file(c.out/"phases.csv"), output(c.out/"operations.csv");
    output << "id,kind,phase,source,target,issued_ms,distance_m,accepted,sequence,register_seq,observed_ms,deadline_ms\n";
    locations << "phase,t_ms,device,x_m,y_m\n";
    phase_file << "phase,start_ms,end_ms\n";
    for (const auto& stage : stages)
        phase_file << stage.name << ',' << t0+1000LL*stage.start_s << ',' << t0+1000LL*stage.end_s << '\n';
    std::vector<PropagationTarget> position(spread.size());
    const auto place = [&](const PropagationStage& stage, int s) {
        const double progress = double(s - stage.start_s) / (stage.end_s - stage.start_s);
        const double fraction = std::lerp(stage.start_spread, stage.end_spread, progress);
        for (std::size_t i = 0; i < position.size(); ++i) {
            const double angle = 2*std::numbers::pi * i / position.size();
            const double x = i ? std::lerp(2.4*std::cos(angle), spread[i].x, fraction) : 0.;
            const double y = i ? std::lerp(2.4*std::sin(angle), spread[i].y, fraction) : 0.;
            position[i] = {x, y};
            f.place(i, x, y);
            locations << stage.name << ',' << f.now.count() << ',' << i << ',' << x << ',' << y << '\n';
        }
    };
    const int deadline_s = std::min(60, seconds/3);
    const int claim_period = ttl_study ? 4 : 1;
    const int award_period = ttl_study ? 40 : 20;
    std::vector<std::size_t> order;
    for (std::size_t i=1; i<f.count; ++i) order.push_back(i);
    std::mt19937_64 actions(0x743135ULL + static_cast<unsigned>(c.seed));
    unsigned claim_no=0, id=0;
    std::vector<PropagationOp> ops;
    std::vector<std::size_t> pending;
    const auto append = [&](const std::string& kind, const std::string& phase, std::size_t source,
                            std::size_t target, std::size_t player, bool accepted,
                            std::uint32_t sequence, std::uint64_t reg) {
        const auto now = f.now.count();
        ops.push_back({id,kind,phase,source,target,now,now+1000LL*deadline_s,
                       std::hypot(position[player].x,position[player].y),accepted,sequence,reg,{}});
        if (accepted) pending.push_back(ops.size()-1);
    };
    const auto observe = [&] {
        const auto now = f.now.count();
        std::erase_if(pending,[&](std::size_t index) {
            auto& op = ops[index];
            if (now > op.deadline) return true;
            const auto holds = op.kind == "award" ? f.timeline_events(op.target) >= op.sequence :
                op.kind == "request" ? f.referee().applied(mac(op.source)) >= op.sequence :
                f.run(op.source).outbox().acked() >= op.sequence;
            if (holds) op.observed = now;
            return holds;
        });
    };
    std::size_t stage_index = 0;
    for (int s=0; s<seconds; ++s) {
        while (stages[stage_index].end_s <= s) ++stage_index;
        const auto& stage = stages[stage_index];
        if (stage.start_s == s || stage.start_spread != stage.end_spread) place(stage, s);
        if (s == 0) f.sample(stage.name);
        // Final deadline-length quiet period preserves the same follow-up for every issued action.
        if (s < seconds-deadline_s) {
            if (s % award_period == 0) {
                ++id;
                const auto before = f.referee().timeline_events();
                const bool accepted = f.award_now((s/award_period)%2 ? Blue : Red)
                                   && f.referee().timeline_events() > before;
                const auto sequence = accepted ? f.referee().timeline_events() : 0;
                const auto reg = accepted ? f.node(0).device().state().seq : 0;
                for (std::size_t i=1; i<f.count; ++i)
                    append("award",stage.name,0,i,i,accepted,sequence,reg);
            }
            if (s % claim_period == 0) {
                if (claim_no % order.size() == 0) std::shuffle(order.begin(),order.end(),actions);
                const auto i = order[claim_no++ % order.size()];
                ++id;
                const auto before = f.run(i).outbox().made();
                const bool accepted = f.claim(i) && f.run(i).outbox().made() > before;
                const auto sequence = accepted ? f.run(i).outbox().made() : 0;
                append("request", stage.name, i, 0, i, accepted, sequence, 0);
                append("ack", stage.name, i, i, i, accepted, sequence, 0);
            }
        }
        for (int tick=0; tick<50; ++tick) {
            f.pass(20ms);
            observe();
        }
        f.sample(stage.name);
    }
    for (const auto& op : ops) {
        output << op.id << ',' << op.kind << ',' << op.phase << ',' << op.source << ',' << op.target << ','
               << op.issued << ',' << op.distance << ',' << op.accepted << ',' << op.sequence << ','
               << op.register_seq << ',';
        if (op.observed) output << *op.observed;
        output << ',' << op.deadline << '\n';
    }
    if (!output || !locations || !phase_file)
        throw std::runtime_error("could not write propagation measurements");
}
