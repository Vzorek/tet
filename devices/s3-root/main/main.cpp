// s3-root: an ESP32-S3 N16R8 that plays a device's part, or, chosen as root (`root 1`, kept in NVS), is a full root
// (tet/docs/devices.md). Inputs, outputs and root commands go over the serial console (UART0), one command per line:
// the console is the board's `Hardware` (tet/docs/runtime.md#hardware). Copied from the semaphore's main.cpp (the C3
// bench console); the shared console is to move into tet/devices/common, until then a change to one belongs in both.
#include "bricks/disnet/esp_now.hpp"
#include "bricks/disnet/flood.hpp"
#include "bricks/tet/bayou/root_services.hpp"
#include "bricks/tet/console_library.hpp"
#include "bricks/tet/console_linking.hpp"
#include "bricks/tet/console_params.hpp"
#include "bricks/tet/console_views.hpp"
#include "bricks/tet/failure_log.hpp"
#include "bricks/tet/node.hpp"
#include "bricks/tet/words.hpp"
#include "../../common/blink_leds.hpp"
#include "../../common/corrections_console.hpp"

#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_littlefs.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_psram.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace {

/// Set by ESP-IDF on any failed heap allocation, from whichever task it failed on; the main loop turns it into
/// `Error::Memory`. The callback may not allocate, so it only sets this.
std::atomic<bool> allocation_failed{false};

void on_allocation_failed(std::size_t, std::uint32_t, const char*) {
    allocation_failed.store(true);
}

using Transport = bricks::disnet::esp_now::EspNow;
using Router = bricks::disnet::Flood<Transport>;
// ESP-NOW v2 (ESP-IDF 6.1 sends up to 1470 bytes per frame without configuration): every tet frame fits one datagram.
static_assert(Router::max_payload_size == bricks::tet::bayou::max_datagram_bytes);
using Packet = bricks::disnet::TransportPacket<Transport::Address>;
using bricks::tet::Device;

constexpr const char* device_type = "s3-root";
constexpr uart_port_t console_uart = UART_NUM_0;
/// The one LED of an ESP32-S3-DevKitC-1 v1.0 (v1.1 has it on GPIO 38).
using Leds = bricks::tet::BlinkLeds<1>;
constexpr gpio_num_t leds_pin = GPIO_NUM_48;
constexpr std::uint8_t radio_channel = 6;
/// BENCH ONLY, remove for the field: the lowest power allowed (8 × 0.25 dBm = 2 dBm), because the bench hub cannot
/// power several boards transmitting at full power. Goes together with CONFIG_ESP_PHY_MAX_WIFI_TX_POWER in
/// sdkconfig.defaults.
constexpr std::int8_t radio_power = 8;
constexpr std::size_t max_queued_packets = 32;
/// Radio, console and `Node::tick` each pass; the renderer runs only when `Node` says it is due.
constexpr TickType_t loop_period = pdMS_TO_TICKS(20);

/// Packets from the ESP-NOW callback, drained by the main loop.
std::mutex incoming_mutex;
std::deque<Packet> incoming;

struct Stats {
    std::map<std::uint8_t, unsigned> sent; ///< By packet kind, its first byte.
    unsigned received = 0;
    unsigned overflowed = 0;
    std::int64_t longest_loop_us = 0;
    /// What `longest_loop_us`, which counts `status` itself, does not tell apart: the longest time that a pass's packets and
    /// `Node::poll` took, the longest `Node::tick`, and the last console command but `status`.
    std::int64_t longest_node_us = 0;
    std::int64_t longest_tick_us = 0;
    std::int64_t command_us = 0;
};

Stats stats;

/// Test aids: pretend that some boards are out of reach, or that the radio loses packets.
struct Reach {
    std::set<std::uint64_t> allowed; ///< Empty for everyone.
    bool isolated = false;
    unsigned loss_percent = 0;

    bool hears(std::uint64_t mac) const {
        return !isolated && (allowed.empty() || allowed.contains(mac)) && esp_random() % 100 >= loss_percent;
    }
};

Reach reach;

std::uint64_t to_u64(const std::uint8_t* mac) {
    std::uint64_t out = 0;

    for (int i = 0; i < 6; ++i)
        out = (out << 8) | mac[i];

    return out;
}

std::uint64_t device_mac() {
    std::uint8_t mac[6];
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_WIFI_STA));
    return to_u64(mac);
}

std::uint64_t random_u64() {
    return (std::uint64_t{esp_random()} << 32) | esp_random();
}

std::uint64_t now_ms() {
    return static_cast<std::uint64_t>(esp_timer_get_time() / 1000);
}

void init_radio() {
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    wifi_init_config_t wifi = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wifi));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_set_channel(radio_channel, WIFI_SECOND_CHAN_NONE));
    ESP_ERROR_CHECK(esp_wifi_set_max_tx_power(radio_power));

    ESP_ERROR_CHECK(esp_now_init());

    // Tet frames are up to 1447 bytes: v1's 250 would cut them.
    std::uint32_t version = 0;
    ESP_ERROR_CHECK(esp_now_get_version(&version));

    if (version < 2) {
        std::printf("TET FAIL ESP-NOW v%u; tet needs v2\n", static_cast<unsigned>(version));
        std::abort();
    }

    esp_now_peer_info_t peer{};
    std::memset(peer.peer_addr, 0xFF, sizeof(peer.peer_addr));
    peer.channel = radio_channel;
    peer.ifidx = WIFI_IF_STA;
    ESP_ERROR_CHECK(esp_now_add_peer(&peer));
}

const esp_partition_t* find_partition(const char* label) {
    const auto* partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, label);

    if (!partition)
        throw std::runtime_error(std::string("missing partition ") + label);

    return partition;
}

/// A root journals the archive of every device's records in `tet_root_journal` where the partition table has one
/// (tet/docs/neighborhood-interactions.md#storage-and-cost-on-the-root), else in
/// the device's `tet_journal`. External flash or an SD card to hold it is not built.
bricks::tet::NodeStorage storage(bool is_root) {
    const auto* root_journal =
        is_root ? esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "tet_root_journal")
                : nullptr;

    return {.journal = root_journal ? root_journal : find_partition("tet_journal"),
            .first_library = find_partition("tet_lib_a"),
            .second_library = find_partition("tet_lib_b")};
}

/// Where `tet_archive` is mounted: a full root's owner-history archive, one `RootArchiveFile` per history, for games
/// under remoteReconciliation "always" (tet/docs/devices.md#s3-root). A second store beside the journal.
constexpr const char* archive_path = "/archive";

/// Code arenas a full root may load for the classes it replays: eight, in PSRAM.
constexpr bricks::tet::bayou::LoadedGameLimits archive_memory{
    .class_arena_bytes = bricks::tet::bayou::SessionGame::arena_bytes,
    .total_arena_bytes = 8 * bricks::tet::bayou::SessionGame::arena_bytes};

/// Mounts `tet_archive` with LittleFS, formatting it when it holds none (an erased or wiped partition).
void mount_archive() {
    esp_vfs_littlefs_conf_t conf{};
    conf.base_path = archive_path;
    conf.partition_label = "tet_archive";
    conf.format_if_mount_failed = true;

    if (const auto result = esp_vfs_littlefs_register(&conf); result != ESP_OK)
        throw std::runtime_error(std::string("mount tet_archive: ") + esp_err_to_name(result));
}

struct ArchiveUse {
    std::size_t _files = 0;
    std::size_t _bytes = 0;
    /// As LittleFS counts them, in whole 4 KiB blocks.
    std::size_t _used = 0;
    std::size_t _total = 0;
};

/// The archive's files and their bytes, and the partition's used and total bytes.
ArchiveUse archive_use() {
    ArchiveUse use;
    esp_littlefs_info("tet_archive", &use._total, &use._used);

    std::error_code error;

    for (const auto& entry : std::filesystem::directory_iterator(archive_path, error)) {
        ++use._files;
        use._bytes += entry.file_size(error);
    }

    return use;
}

/// Found once at boot, so recording a failure later allocates nothing. Never erased by the firmware.
bricks::tet::FailureLog& failures() {
    static bricks::tet::FailureLog log(find_partition("tet_failures"));
    return log;
}

void print_failure(const char* tag, const bricks::tet::FailureLog::Failure& failure) {
    const std::string_view detail(failure.detail.data(), strnlen(failure.detail.data(), failure.detail.size()));
    printf("%s %.*s run=%llx uptime=%lu %.*s\n", tag, static_cast<int>(name(failure.error).size()),
           name(failure.error).data(), static_cast<unsigned long long>(failure.run),
           static_cast<unsigned long>(failure.uptime_ms), static_cast<int>(detail.size()), detail.data());
}

/// A full failure log stops the boot here; only a PC clears it, e.g. `parttool.py erase_partition
/// --partition-name tet_failures`.
[[noreturn]] void failures_full() {
    while (true) {
        printf("TET FAILURES FULL %u records; erase partition tet_failures from a PC\n",
               static_cast<unsigned>(failures().used()));
        fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

/// Erases the partitions named; `tet_root_journal`, which a partition table may leave out, only where it is. Of
/// `tet_archive` only LittleFS's superblock pair (its first two 4 KiB blocks), so the next boot formats it: erasing all
/// of it takes longer than the bench waits for a restart.
void erase_partitions(std::initializer_list<const char*> labels) {
    for (const auto* label : labels) {
        const std::string_view name(label);
        const auto* partition = name == "tet_root_journal"
                                    ? esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, label)
                                    : find_partition(label);

        if (partition)
            ESP_ERROR_CHECK(
                esp_partition_erase_range(partition, 0, name == "tet_archive" ? 2 * 4096 : partition->size));
    }
}

bool load_is_root() {
    nvs_handle_t nvs;
    std::uint8_t value = 0;

    if (nvs_open("tet", NVS_READONLY, &nvs) == ESP_OK) {
        nvs_get_u8(nvs, "root", &value);
        nvs_close(nvs);
    }

    return value != 0;
}

/// A text kept in NVS; empty: none.
std::string load_text(const char* key) {
    nvs_handle_t nvs;
    char text[256] = "";
    std::size_t size = sizeof(text);

    if (nvs_open("tet", NVS_READONLY, &nvs) == ESP_OK) {
        if (nvs_get_str(nvs, key, text, &size) != ESP_OK)
            text[0] = 0;

        nvs_close(nvs);
    }

    return text;
}

/// The class the organizer linked to this device, else the one it declares (`class`); empty: none.
std::string load_class() {
    const auto linked = load_text("linked");
    return linked.empty() ? load_text("class") : linked;
}

void store_text(const char* key, const std::string& name) {
    if (load_text(key) == name)
        return;

    nvs_handle_t nvs;
    ESP_ERROR_CHECK(nvs_open("tet", NVS_READWRITE, &nvs));
    ESP_ERROR_CHECK(nvs_set_str(nvs, key, name.c_str()));
    ESP_ERROR_CHECK(nvs_commit(nvs));
    nvs_close(nvs);
}

void store_is_root(bool is_root) {
    nvs_handle_t nvs;
    ESP_ERROR_CHECK(nvs_open("tet", NVS_READWRITE, &nvs));
    ESP_ERROR_CHECK(nvs_set_u8(nvs, "root", is_root));
    ESP_ERROR_CHECK(nvs_commit(nvs));
    nvs_close(nvs);
}

/// BENCH ONLY: whom to hear survives restarts, so that a restarted board never hears boards outside the test.
/// An image flashed without erasing NVS keeps it too; `hear` without addresses clears it.
void load_allowed() {
    nvs_handle_t nvs;

    if (nvs_open("tet", NVS_READONLY, &nvs) != ESP_OK)
        return;

    std::uint64_t macs[32];
    std::size_t size = sizeof(macs);

    if (nvs_get_blob(nvs, "hear", macs, &size) == ESP_OK)
        reach.allowed.insert(macs, macs + size / sizeof(macs[0]));

    nvs_close(nvs);
}

void store_allowed() {
    std::vector<std::uint64_t> macs(reach.allowed.begin(), reach.allowed.end());
    macs.resize(std::min<std::size_t>(macs.size(), 32));

    nvs_handle_t nvs;
    ESP_ERROR_CHECK(nvs_open("tet", NVS_READWRITE, &nvs));

    if (macs.empty())
        nvs_erase_key(nvs, "hear");
    else
        ESP_ERROR_CHECK(nvs_set_blob(nvs, "hear", macs.data(), macs.size() * sizeof(macs[0])));

    ESP_ERROR_CHECK(nvs_commit(nvs));
    nvs_close(nvs);
}

/// The console's events, by the names the `s3-root` device adapters know.
struct Tap {
    static constexpr std::string_view name = "tap";
};

struct Light {
    static constexpr std::string_view name = "light";
};

/**
 * The serial console as the board's hardware. `in <event>` posts a named event; each render tick's result is printed
 * as `TET OUTPUT <ms> <output>` when it changes, and a hard error as `TET ERROR <Name>` when it starts or changes,
 * instead of the output. Its physical readings are placeholders a bench script sets with `set <reading> <value>`: a
 * `button` (0 or 1, from 0) and a `battery` percentage (from 100), until a board reads a real button and battery.
 */
class ConsoleHardware {
  public:
    using Events = bricks::utility::type_list::type<Tap, Light>;
    using State = std::optional<std::string>;

    template <typename Event>
    void on(std::function<void(const Event&)> handler) {
        std::get<std::function<void(const Event&)>>(m_handlers) = std::move(handler);
    }

    /// Posts the event named `name`; false if the console has none of that name.
    bool post(std::string_view name) {
        return post<Tap>(name) || post<Light>(name);
    }

    void apply(const State& state) {
        const auto output = state.value_or("null");

        if (!m_error && output == m_shown)
            return;

        m_error.reset();
        m_shown = output;
        printf("TET OUTPUT %llu %s\n", now_ms(), output.c_str());
        fflush(stdout);
    }

    /// The console has no card reader.
    std::optional<bricks::tet::GuestType> guest() const {
        return std::nullopt;
    }

    /// Sets placeholder reading `name`, and says so (`update`); false if the console has none of that name.
    bool set(std::string_view name, std::int32_t value) {
        auto* reading = name == "button" ? &m_button : name == "battery" ? &m_battery : nullptr;

        if (!reading)
            return false;

        *reading = value;
        ++m_version;
        return true;
    }

    std::optional<std::int32_t> reading(std::string_view name) const {
        if (name == "button")
            return m_button;

        return name == "battery" ? std::optional(m_battery) : std::nullopt;
    }

    std::uint32_t physical_version() const {
        return m_version;
    }

    void error(bricks::tet::Error error) {
        if (m_error == error)
            return;

        m_error = error;
        printf("TET ERROR %s\n", std::string(bricks::tet::name(error)).c_str());
        fflush(stdout);
    }

  private:
    std::tuple<std::function<void(const Tap&)>, std::function<void(const Light&)>> m_handlers;
    std::string m_shown = "?";
    std::optional<bricks::tet::Error> m_error;
    std::int32_t m_button = 0;
    std::int32_t m_battery = 100;
    std::uint32_t m_version = 0; ///< Raised by every `set`, as a board's `update()` would be.

    template <typename Event>
    bool post(std::string_view name) {
        const auto& handler = std::get<std::function<void(const Event&)>>(m_handlers);

        if (name != Event::name || !handler)
            return false;

        handler(Event{});
        return true;
    }
};

using Node = bricks::tet::Node<ConsoleHardware>;

void restart() {
    printf("TET RESTARTING\n");
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
}

/// The device journal's records in this run and their bytes (Chronicler keeps no byte total). Only those new since the
/// last call are counted, as counting all takes longer and longer.
std::pair<std::size_t, std::size_t> journal_use(Node& node) {
    static std::pair<std::size_t, std::size_t> use;
    static std::uint32_t first = 0;
    auto& [records, bytes] = use;
    auto& log = node.device().journal().log();
    const auto size = log.size();
    const auto id = size ? log.entry_id(0) : 0;

    if (id != first || size < records) {
        use = {};
        log.iterate(
            [](const auto&, std::span<const std::uint8_t> record, void*) {
                ++use.first;
                use.second += record.size();
                return true;
            },
            nullptr);
    }

    first = id;

    for (; records < size; ++records)
        bytes += log.entry_size(records);

    return use;
}

void print_status(Node& node, bool is_root) {
    auto& device = node.device();
    const auto& state = device.state();

    const auto [records, journal_bytes] = journal_use(node);
    const auto archive = archive_use();

    printf("TET STATUS mac=%012llx root=%d seq=%llu session=%016llx run=%016llx timeline=%u/%uB running=%d "
           "clock=%d time=%llu items=%u received=%u overflowed=%u error=%s ttl=%u sent=",
           device_mac(), is_root, state.seq, state.session, state.run,
           static_cast<unsigned>(state.timeline._entries.size()), static_cast<unsigned>(state.timeline.bytes()),
           state.timeline.running(), device.clock()._synchronized, device.clock().now(now_ms()),
           static_cast<unsigned>(node.library().items().size()), stats.received, stats.overflowed,
           node.error() ? std::string(bricks::tet::name(*node.error())).c_str() : "none",
           static_cast<unsigned>(node.airtime().flood().ttl()));

    for (const auto& [kind, count] : stats.sent)
        printf("%02x:%u,", kind, count);

    printf(" heap=%u minheap=%u block=%u internal=%u mininternal=%u psram=%u/%u journal=%u/%uB stack=%u loop_us=%lld "
           "archive=%u/%uB archived=%u/%uB uptime=%llu reset=%d problem=\"%s\" warning=\"%s\" "
           "node_us=%lld tick_us=%lld command_us=%lld output=%s\n",
           static_cast<unsigned>(esp_get_free_heap_size()), static_cast<unsigned>(esp_get_minimum_free_heap_size()),
           static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)),
           static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
           static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)),
           static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
           static_cast<unsigned>(heap_caps_get_total_size(MALLOC_CAP_SPIRAM)), static_cast<unsigned>(records),
           static_cast<unsigned>(journal_bytes),
           static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)), stats.longest_loop_us,
           static_cast<unsigned>(archive._used), static_cast<unsigned>(archive._total),
           static_cast<unsigned>(archive._files), static_cast<unsigned>(archive._bytes), now_ms(),
           static_cast<int>(esp_reset_reason()), node.problem().c_str(), node.warning().c_str(),
           stats.longest_node_us, stats.longest_tick_us, stats.command_us,
           node.render(now_ms()).value_or("null").c_str());
    fflush(stdout);
    stats.longest_loop_us = stats.longest_node_us = stats.longest_tick_us = 0;
}

/// BENCH ONLY: prints `TET PARTIAL made=… acked=… events=…` whenever a partial-root run's requests made, requests the
/// root acknowledged, or timeline events (applied on a device, emitted on the root) change, so a bench script can time
/// them.
class PartialWatch {
  public:
    void poll(const Node& node) {
        const auto* run = node.partial();

        if (!run)
            return;

        const auto timeline_events = run->root()    ? run->root()->timeline_events()
                                     : run->local() ? run->local()->timeline_events()
                                                    : 0;
        const std::array<std::uint32_t, 3> now{run->outbox().made(), run->outbox().acked(), timeline_events};

        if (now == m_shown)
            return;

        m_shown = now;
        printf("TET PARTIAL %llu made=%lu acked=%lu events=%lu\n", now_ms(), static_cast<unsigned long>(now[0]),
               static_cast<unsigned long>(now[1]), static_cast<unsigned long>(now[2]));
        fflush(stdout);
    }

  private:
    std::array<std::uint32_t, 3> m_shown{};
};

/// Console commands. Every one is answered with a line starting with TET OK, or TET ERROR.
class Console {
  public:
    Console(Node& node, ConsoleHardware& hardware, bool is_root) : m_node(node), m_hardware(hardware), m_is_root(is_root) {}

    void poll() {
        char buffer[64];
        int count;

        while ((count = uart_read_bytes(console_uart, buffer, sizeof(buffer), 0)) > 0) {
            for (int i = 0; i < count; ++i) {
                if (buffer[i] != '\n') {
                    m_line += buffer[i];
                    continue;
                }

                execute();
                m_line.clear();
            }
        }
    }

  private:
    Node& m_node;
    ConsoleHardware& m_hardware;
    bool m_is_root;
    std::string m_line;
    std::vector<std::uint8_t> m_data;

    void execute() {
        bricks::tet::Words in(m_line);
        std::string name;
        in >> name;
        const auto began = esp_timer_get_time();

        try {
            run(name, in);
        } catch (const std::exception& error) {
            printf("TET ERROR %s: %s\n", name.c_str(), error.what());
        }

        fflush(stdout);

        if (name != "status")
            stats.command_us = esp_timer_get_time() - began;
    }

    static std::uint64_t read_hex(bricks::tet::Words& in) {
        std::string text;
        in >> text;
        return std::strtoull(text.c_str(), nullptr, 16);
    }

    void run(const std::string& name, bricks::tet::Words& in) {
        std::uint64_t result = 0;

        if (name.empty())
            return;

        if (auto query = bricks::tet::library_query(m_node.library(), m_line)) {
            printf("%s\n", query->c_str());
            return;
        }

        if (auto query = bricks::tet::views_query(m_node.partial(), device_mac(), m_line, now_ms())) {
            printf("%s\n", query->c_str());
            return;
        }

        if (auto reply = bricks::tet::linking_command(m_node, m_line, now_ms())) {
            printf("%s\n", reply->c_str());
            return;
        }

        if (auto reply = bricks::tet::params_command(m_node, m_line, now_ms())) {
            printf("%s\n", reply->c_str());
            return;
        }

        if (name == "status") {
            print_status(m_node, m_is_root);
            return;
        }

        if (name == "data") {
            std::string hex;
            in >> hex;

            for (std::size_t i = 0; i + 1 < hex.size(); i += 2)
                m_data.push_back(static_cast<std::uint8_t>(std::strtoul(hex.substr(i, 2).c_str(), nullptr, 16)));

            result = m_data.size();
        } else if (name == "drop") {
            // Before an upload: what one cut off left.
            m_data.clear();
        } else if (name == "put") {
            const auto data = std::move(m_data);
            m_data.clear();
            result = m_node.library().put(data);
        } else if (name == "failures") {
            failures().each([](const auto& failure) { print_failure("TET FAILURE", failure); });
            result = failures().used();
        } else if (name == "has") {
            result = m_node.library().contains(read_hex(in));
        } else if (name == "create") {
            result = m_node.create_session(read_hex(in), now_ms());
        } else if (name == "load") {
            m_node.load_session(read_hex(in), now_ms());
        } else if (name == "start") {
            m_node.start(now_ms());
        } else if (name == "pause") {
            m_node.pause(now_ms());
        } else if (name == "correct") {
            result = corrections_console::correct(m_node, read_hex(in), in, now_ms());
        } else if (name == "corrections") {
            result = corrections_console::list(m_node);
        } else if (name == "conflicts") {
            result = corrections_console::conflicts(m_node, in, now_ms());
        } else if (name == "share") {
            result = corrections_console::share(m_node, in, now_ms());
        } else if (name == "in") {
            // Answers whether the event became an event of the game.
            std::string event;
            in >> event;
            const auto before = m_node._events;

            if (!m_hardware.post(event))
                throw std::runtime_error("unknown event");

            result = m_node._events - before;
        } else if (name == "set") {
            // A placeholder physical reading: `set button 1`.
            std::string reading;
            std::int32_t value = 0;
            in >> reading >> value;

            if (!m_hardware.set(reading, value))
                throw std::runtime_error("unknown reading");
        } else if (name == "checkpoint") {
            result = m_node.checkpoint();
        } else if (name == "root") {
            store_is_root(read_hex(in) != 0);
        } else if (name == "class") {
            std::string class_name;
            in >> class_name;

            // load_text reads at most 255 bytes back.
            if (class_name.size() > 255)
                throw std::runtime_error("class name over 255 bytes");

            store_text("linked", "");
            store_text("class", class_name);
        } else if (name == "label") {
            // `label <colour> <marking>` labels each card the reader reads next; `label off` ends it.
            std::string colour;
            unsigned marking = 0;
            in >> colour >> marking;

            if (colour == "off")
                m_node.label(std::nullopt);
            else
                m_node.label(bricks::tet::bayou::CardLabel{.colour = static_cast<std::uint8_t>(std::stoul(colour)),
                                                           .marking = static_cast<std::uint16_t>(marking)});
        } else if (name == "isolate") {
            reach.isolated = read_hex(in) != 0;
        } else if (name == "hear") {
            // Together with the radio callback, which reads this.
            std::lock_guard lock(incoming_mutex);
            reach.allowed.clear();
            std::uint64_t mac;

            while ((mac = read_hex(in)) != 0)
                reach.allowed.insert(mac);

            store_allowed();
        } else if (name == "loss") {
            reach.loss_percent = static_cast<unsigned>(read_hex(in));
        } else if (name == "wipe") {
            erase_partitions({"tet_journal", "tet_root_journal", "tet_lib_a", "tet_lib_b", "tet_archive"});
            restart();
        } else if (name == "wipelib") {
            erase_partitions({"tet_lib_a", "tet_lib_b"});
            restart();
        } else if (name == "peers") {
            for (const auto& [mac, peer] : m_node.replicator()._peers)
                printf("TET PEER %012llx %s root=%d %llu ms ago\n", mac, peer.device_type.c_str(), peer.is_root,
                       now_ms() - peer.heard_ms);

            result = m_node.replicator()._peers.size();
        } else if (name == "restart") {
            restart();
        } else if (name == "crash") {
            abort();
        } else {
            throw std::runtime_error("unknown command");
        }

        printf("TET OK %s %llx\n", name.c_str(), result);
    }
};

[[noreturn]] void run() {
    init_radio();

    auto& transport = Transport::singleton();
    // Every frame by Flood carries the TTL `Airtime::flood` gives it; the router's own is never used.
    Router router(transport, Router::Config{.ttl = bricks::tet::fixed_flood_ttl});
    transport.register_callback([](Packet packet) {
        std::lock_guard lock(incoming_mutex);

        if (!reach.hears(to_u64(packet.source.data())))
            return;

        if (incoming.size() < max_queued_packets)
            incoming.push_back(std::move(packet));
        else
            ++stats.overflowed;
    });

    const bool is_root = load_is_root();
    // On the heap, off the 24 KiB main task; a loaded run (relay ring included) is a further heap allocation.
    const auto console_hardware = std::make_unique<ConsoleHardware>();
    // A root's kind follows the device's power: chosen as root, an S3 is a full root.
    const auto owned =
        std::make_unique<Node>(*console_hardware, storage(is_root), device_mac(), device_type, load_class(),
                               Router::max_payload_size, is_root, random_u64, bricks::tet::RootType::Full,
                               bricks::tet::bayou::file_root_services(archive_path, archive_memory));
    auto& node = *owned;

    const auto send = [&](const std::vector<std::uint8_t>& bytes, std::uint8_t ttl) {
        if (reach.isolated)
            return;

        ++stats.sent[bytes[0]];
        router.send({.source = {}, .target = Transport::broadcast_address(), .source_seq = 0, .payload = bytes}, ttl);
    };
    node.send = send;
    node.send_nearby = [&](const std::vector<std::uint8_t>& bytes) { send(bytes, 0); };
    node.on_failure = [](bricks::tet::Error error, std::uint64_t run, std::string_view problem) {
        failures().record(error, run, static_cast<std::uint32_t>(now_ms()), problem);
    };
    node.on_link = [](const std::string& class_name) {
        store_text("linked", class_name);
        return load_class();
    };
    Leds leds(leds_pin);
    node.on_blink = [&leds] {
        leds.start(now_ms());
        printf("TET BLINK\n");
        fflush(stdout);
    };
    router.register_callback([&](Packet packet) {
        ++stats.received;
        // The signal strength reaches the node only for a frame heard straight from its sender (Flood).
        node.receive(to_u64(packet.source.data()), packet.payload, now_ms(), packet.rssi);
    });

    Console console(node, *console_hardware, is_root);
    PartialWatch watch;

    printf("TET READY %012llx root=%d reset=%d psram=%u\n", device_mac(), is_root, static_cast<int>(esp_reset_reason()),
           static_cast<unsigned>(esp_psram_get_size()));
    fflush(stdout);

    while (true) {
        const auto began = esp_timer_get_time();

        try {
            std::deque<Packet> batch;
            {
                std::lock_guard lock(incoming_mutex);
                batch.swap(incoming);
            }

            for (const auto& packet : batch)
                router.handle_packet(packet);

            node.poll(now_ms());

            if (allocation_failed.exchange(false))
                node.stop(bricks::tet::Error::Memory, "an allocation failed");

            stats.longest_node_us = std::max(stats.longest_node_us, esp_timer_get_time() - began);
            console.poll();
            const auto ticking = esp_timer_get_time();
            node.tick(now_ms());
            stats.longest_tick_us = std::max(stats.longest_tick_us, esp_timer_get_time() - ticking);
            watch.poll(node);
            leds.poll(now_ms());
        } catch (const std::exception& error) {
            printf("TET FAIL %s\n", error.what());
            fflush(stdout);
            vTaskDelay(pdMS_TO_TICKS(500));
        }

        stats.longest_loop_us = std::max(stats.longest_loop_us, esp_timer_get_time() - began);
        vTaskDelay(loop_period);
    }
}

void recovery_command(const std::string& name) {
    try {
        if (name == "clearlegacy") {
            Node::clear_legacy_run_control(storage(load_is_root()), load_is_root());
            restart();
        } else if (name == "wipe") {
            erase_partitions({"tet_journal", "tet_root_journal", "tet_lib_a", "tet_lib_b", "tet_archive"});
            restart();
        } else if (name == "restart") {
            restart();
        } else if (!name.empty()) {
            throw std::runtime_error("unknown command; boot failed, so only clearlegacy, wipe and restart work");
        }
    } catch (const std::exception& error) {
        printf("TET ERROR %s: %s\n", name.c_str(), error.what());
        fflush(stdout);
    }
}

/// Boot failed, for example on run-control storage of older firmware. Storage is never cleared on its own:
/// `clearlegacy` clears a device journal of older firmware and keeps the library, `wipe` erases everything.
[[noreturn]] void recover_boot(const std::string& reason) {
    std::string line;
    std::uint64_t next_report = 0;

    while (true) {
        if (now_ms() >= next_report) {
            printf("TET FAIL boot: %s\n", reason.c_str());
            fflush(stdout);
            next_report = now_ms() + 1000;
        }

        char buffer[64];
        const int count = uart_read_bytes(console_uart, buffer, sizeof(buffer), pdMS_TO_TICKS(100));

        for (int i = 0; i < count; ++i) {
            if (buffer[i] != '\n') {
                line += buffer[i];
                continue;
            }

            recovery_command(line);
            line.clear();
        }
    }
}

} // namespace

extern "C" void app_main() {
    ESP_ERROR_CHECK(uart_driver_install(console_uart, 2048, 4096, 0, nullptr, 0));
    uart_vfs_dev_use_driver(console_uart);
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(heap_caps_register_failed_alloc_callback(on_allocation_failed));
    load_allowed();

    try {
        if (failures().full())
            failures_full();

        if (const auto last = failures().newest())
            print_failure("TET LASTFAIL", *last);

        const auto mounting = esp_timer_get_time();
        mount_archive();
        printf("TET ARCHIVE mounted in %lld ms\n", (esp_timer_get_time() - mounting) / 1000);

        run();
    } catch (const std::exception& error) {
        recover_boot(error.what());
    }
}
