#include "probe.hpp"
#include "bricks/schwi/ns3_radio.hpp"
#include "bricks/tet/radio/firmware_mesh.hpp"
#include "bricks/disnet/radio_link.hpp"
#include "support/schwi_transport.hpp"
#include <iostream>
#include <memory>
#include <random>
#include <string>
using namespace benchprobe;
using namespace bricks;
using namespace std::chrono_literals;
namespace {
Station mac(int i) {return {{2,0,0,0,0,uint8_t(i+1)}};}
struct Node {
    uint32_t now = 0;
    disnet::test::SchwiRadio radio;
    mesh::RadioLink<disnet::test::SchwiRadio> link;
    std::array<mesh::Link*,1> links;
    mesh::Mesh network;
    Trial trial;
    explicit Node(int i) : radio(mac(i)), link(radio,[this](){return now;},{.queue=tet::firmware_radio_queue}),
                           links{&link}, network(tet::firmware_mesh(mac(i),100+i),links) {}
};
struct Tick{};
}
int main(int argc, char** argv) {
    if(argc != 4) return 2;
    const int seed=std::stoi(argv[1]), interval=std::stoi(argv[3]);
    const bool relay=std::string(argv[2])=="relay";
    if(seed <= 0 || (interval != 40 && interval != 500) || (!relay && std::string(argv[2])!="direct")) return 2;
    const uint32_t token=100*seed+10*relay+(interval==40);
    schwi::Config config{.seed=static_cast<uint64_t>(seed),.record=schwi::Config::Record::Off};
    config.radio_backend_factory=schwi::ns3_radio({.channel=6,.tx_power_dbm=2,.rng_run=static_cast<uint64_t>(seed)});
    schwi::Simulation sim(config);
    const auto type=sim.add_device_class([i=0]() mutable{return std::make_unique<Node>(i++);},
        schwi::on<schwi::PacketReceived>([&](schwi::Context& ctx,auto& n,const schwi::PacketReceived& e){
            int src=e.source.value, dst=n->trial.role;
            if(relay ? std::abs(src-dst)!=1 : (src==1 || dst==1)) return;
            n->now=std::chrono::duration_cast<std::chrono::milliseconds>(ctx.now().time_since_epoch()).count();
            n->radio.bind(ctx);
            n->radio.handle_radio_receive(mac(src),e.payload,static_cast<int8_t>(std::clamp(e.rssi,-128.,127.)));
        }),
        schwi::on<Tick>([&](schwi::Context& ctx,auto& n,const Tick&){
            n->now=std::chrono::duration_cast<std::chrono::milliseconds>(ctx.now().time_since_epoch()).count();
            n->radio.bind(ctx);
            auto send=[&](auto options,auto bytes){return n->network.send(options,bytes);};
            n->network.poll(n->now,[&](const mesh::Received& m){n->trial.receive(m,n->now,send);});
            if(n->trial.role==0 && !n->trial.armed && n->now>=3000) n->trial.start(n->now);
            n->trial.issue(n->now,send);
        }));
    std::array<schwi::TypedDeviceHandle<std::unique_ptr<Node>>,3> nodes;
    std::mt19937 rng(seed);
    for(int i=0;i<3;i++) {
        nodes[i]=sim.add_device(type); sim.set_position(nodes[i],{double(i),0});
        sim.state(nodes[i])->trial.reset(token,i,interval,mac(i==0?2:0));
        auto phase=std::chrono::microseconds(1+rng()%19999);
        for(auto at=phase;at<12s;at+=20ms) sim.at(at,nodes[i],Tick{});
    }
    sim.run_until(schwi::Simulation::TimePoint{12s});
    for(int i=0;i<3;i++) {
        const auto& node=*sim.state(nodes[i]);
        const auto& s=node.network.stats();
        std::cerr<<"STATS "<<i<<" "<<s.sent<<" "<<s.egress_dropped<<" "<<s.pool_dropped<<" "<<s.expired
                 <<" "<<s.duplicates<<" "<<s.packet_high_water<<" "<<node.link.overflow()<<" "<<node.link.heard().frames<<"\n";
    }
    for(int i:{0,2}) {
        auto& t=sim.state(nodes[i])->trial;
        for(size_t seq=0;seq<t.count();++seq) {
            auto& r=t.samples[seq];
            std::cout<<"ROW "<<t.token<<" "<<seq<<" "<<i<<" "<<r.offer_ms<<" "<<r.admission<<" "<<r.request_ms
                     <<" "<<r.ack_admission<<" "<<r.request_hops<<" "<<r.ack_ms<<" "<<r.ack_hops<<"\n";
        }
    }
}
