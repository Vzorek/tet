#include "bricks/disnet/esp_now.hpp"
#include "bricks/disnet/flood.hpp"
#include "bricks/tet/gossip.hpp"
#include "bricks/tet/package.hpp"
#include "bricks/tet/runner.hpp"
#include "package.hpp"

#include "driver/usb_serial_jtag.h"
#include "esp_event.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <string_view>

namespace {

using Transport = bricks::disnet::esp_now::EspNow;
using Router = bricks::disnet::Flood<Transport>;
using Packet = bricks::disnet::TransportPacket<Transport::Address>;

constexpr std::uint8_t radio_channel = 6;
constexpr std::size_t max_queued_packets = 32;
constexpr std::uint64_t run_id = 20261113;
constexpr auto tet_log_subtype = static_cast<esp_partition_subtype_t>(0x40);
constexpr TickType_t loop_period = pdMS_TO_TICKS(20);

/**
 * @brief One device of the button-door test, as a setup entry will describe it.
 */
struct Role {
    const char* id;
    const char* class_name;
    const char* hardware;
    const char* choices;
};

constexpr Role roles[] = {
    {"north-station", "station", "example-button", R"({"button":"north"})"},
    {"south-station", "station", "example-button", R"({"button":"south"})"},
    {"west-station", "station", "example-button", R"({"button":"west"})"},
    {"entrance", "door", "example-lock", "{}"},
};

consteval Role find_role(std::string_view id) {
    for (const auto& role : roles)
        if (id == role.id)
            return role;

    throw "unknown TET_ROLE";
}

/// Chosen per image until devices load their role from a setup.
constexpr Role role = find_role(TET_ROLE);

/// Packets from the ESP-NOW callback, drained by the main loop.
std::mutex incoming_mutex;
std::deque<Packet> incoming;

struct Stats {
    std::size_t accepted = 0;
    std::size_t duplicates = 0;
    std::size_t rejected = 0;

    void count(bricks::tet::Runner::Receive result) {
        switch (result) {
        case bricks::tet::Runner::Receive::Accepted:
            ++accepted;
            break;

        case bricks::tet::Runner::Receive::Duplicate:
            ++duplicates;
            break;

        case bricks::tet::Runner::Receive::Rejected:
            ++rejected;
            break;
        }
    }
};

void init_radio() {
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    wifi_init_config_t wifi = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wifi));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_set_channel(radio_channel, WIFI_SECOND_CHAN_NONE));

    ESP_ERROR_CHECK(esp_now_init());
    esp_now_peer_info_t peer{};
    std::memset(peer.peer_addr, 0xFF, sizeof(peer.peer_addr));
    peer.channel = radio_channel;
    peer.ifidx = WIFI_IF_STA;
    ESP_ERROR_CHECK(esp_now_add_peer(&peer));
}

void init_console() {
    usb_serial_jtag_driver_config_t usb = {.tx_buffer_size = 2048, .rx_buffer_size = 256};
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&usb));
}

const esp_partition_t* find_log_partition() {
    const auto* partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, tet_log_subtype, "tet_log");

    if (!partition)
        throw std::runtime_error("missing tet_log partition");

    return partition;
}

/// The station MAC, which is also the device's writer identity.
std::uint64_t device_mac() {
    std::uint8_t mac[6];
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_WIFI_STA));

    std::uint64_t out = 0;

    for (const auto byte : mac)
        out = (out << 8) | byte;

    return out;
}

void print_status(bricks::tet::Runner& runner, std::size_t records, const Stats& stats) {
    printf("TET STATUS id=%s records=%u seq=%llu accepted=%u duplicates=%u rejected=%u checkpoint=%d replay=%u "
           "heap=%u output=%s\n",
           role.id, static_cast<unsigned>(records), static_cast<unsigned long long>(runner._sequence),
           static_cast<unsigned>(stats.accepted), static_cast<unsigned>(stats.duplicates),
           static_cast<unsigned>(stats.rejected), runner._recovered_checkpoint,
           static_cast<unsigned>(runner._recovery_batches), static_cast<unsigned>(esp_get_free_heap_size()),
           runner.render().c_str());
    fflush(stdout);
}

/**
 * @brief Main loop. Console commands: p press, s status, d/g isolate/reconnect, c checkpoint, r reboot.
 */
void run(bricks::chronicler::Chronicler& log, bricks::tet::Runner& runner, Router& router) {
    bool isolated = false;
    Stats stats;

    runner.send = [&](const std::vector<std::uint8_t>& bytes) {
        if (isolated)
            return;

        router.send({.source = {}, .target = Transport::broadcast_address(), .source_seq = 0, .payload = bytes});
    };

    bricks::tet::Gossip gossip(Router::max_payload_size,
                               [] { return (std::uint64_t{esp_random()} << 32) | esp_random(); });
    const auto now = [] { return static_cast<std::uint64_t>(esp_timer_get_time() / 1000); };
    const bricks::tet::Gossip::View view{1, run_id, true, &runner._seen,
                                         [&](const bricks::tet::Envelope::Id& id) { return runner.find(id); }};

    gossip.send_nearby = [&](const std::vector<std::uint8_t>& bytes) {
        if (isolated)
            return;

        router.send({.source = {}, .target = Transport::broadcast_address(), .source_seq = 0, .payload = bytes}, 0);
    };
    router.register_callback([&](Packet packet) {
        if (!packet.payload.empty() && bricks::tet::Gossip::handles(packet.payload[0])) {
            gossip.receive(packet.payload, now(), view);
            return;
        }

        const auto result = runner.receive(packet.payload);
        stats.count(result);

        if (result == bricks::tet::Runner::Receive::Accepted)
            gossip.changed();
    });

    const auto status = [&] { print_status(runner, log.size(), stats); };

    printf("TET READY %s\n", role.id);
    status();

    std::string last_output;

    while (true) {
        std::deque<Packet> batch;
        {
            std::lock_guard lock(incoming_mutex);
            batch.swap(incoming);
        }

        if (!isolated) {
            for (const auto& packet : batch)
                router.handle_packet(packet);
        }

        char command;

        if (usb_serial_jtag_read_bytes(&command, 1, 0) == 1) {
            switch (command) {
            case 'p':
                runner.input("buttonPressed");
                gossip.changed();
                printf("TET PRESS\n");
                status();
                break;

            case 's':
                status();
                break;

            case 'd':
                isolated = true;
                printf("TET ISOLATED\n");
                break;

            case 'g':
                isolated = false;
                printf("TET CONNECTED\n");
                break;

            case 'c':
                runner.checkpoint();
                printf("TET CHECKPOINT\n");
                status();
                break;

            case 'r':
                printf("TET RESTART\n");
                fflush(stdout);
                vTaskDelay(pdMS_TO_TICKS(100));
                esp_restart();
                break;

            default:
                break;
            }

            fflush(stdout);
        }

        gossip.poll(now(), view);

        const auto output = runner.render();

        if (output != last_output) {
            last_output = output;
            printf("TET OUTPUT %s\n", output.c_str());
            fflush(stdout);
        }

        vTaskDelay(loop_period);
    }
}

} // namespace

extern "C" void app_main() {
    try {
        init_console();
        init_radio();

        auto& transport = Transport::singleton();
        Router router(transport);
        transport.register_callback([](Packet packet) {
            std::lock_guard lock(incoming_mutex);

            if (incoming.size() < max_queued_packets)
                incoming.push_back(std::move(packet));
        });

        const auto* partition = find_log_partition();
        auto log = bricks::chronicler::Chronicler::load_or_create(partition, 1, false);
        bricks::tet::Journal journal(log, partition);

        const auto package = bricks::tet::decode_package(game_package::package);
        const auto& bundle = package.bundle(role.class_name, role.hardware);
        bricks::tet::Runner runner(journal, run_id, game_package::id, device_mac(), bundle.code, role.choices,
                                   role.class_name, Router::max_payload_size, package.paused_events);

        run(log, runner, router);
    } catch (const std::exception& error) {
        printf("TET FAIL %s\n", error.what());
        fflush(stdout);
    }
}
