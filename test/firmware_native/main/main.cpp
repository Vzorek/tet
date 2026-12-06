#include "bricks/disnet/esp_now.hpp"
#include "bricks/disnet/flood.hpp"
#include "bricks/tet/bayou/delta.hpp"
#include "bricks/tet/bayou/journal.hpp"
#include "game.hpp"
#define tet_generated_game tet_survival_game
#include "survival/game.hpp"
#undef tet_generated_game

#include "driver/usb_serial_jtag.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_netif.h"
#include "esp_partition.h"
#include "esp_private/esp_clk.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>

namespace {

namespace bayou = bricks::tet::bayou;
namespace generated = tet_generated_game;
using Transport = bricks::disnet::esp_now::EspNow;
using Router = bricks::disnet::Flood<Transport>;
using Mac = Transport::Address;
using Packet = bricks::disnet::TransportPacket<Mac>;
using Chronicler = bricks::chronicler::Chronicler;
constexpr std::size_t members = 4;
using Journal = bayou::NativeJournal<members, 1, 2048>;
using Scheduler = bayou::DeltaScheduler<members, 1, members - 1>;
using Codec = bayou::PacketCodec<members, 1>;
using GameState = decltype(generated::game.initial);
using Replica = bayou::Replica<GameState, std::array<std::uint8_t, 1>, members, 16, 2>;

constexpr bayou::Epoch<members> epoch{43, {1, 2, 3, 4}, 0};
constexpr bayou::DeltaTiming timing{180, 1600, 40};
constexpr auto application = bayou::game_application<generated::game>();
constexpr auto factory = static_cast<bayou::Target>(generated::target_factory - 1);
constexpr auto visits = static_cast<bayou::Target>(generated::target_visits - 1);
constexpr std::uint32_t commit_timeout_ms = 900;
constexpr std::uint8_t channel = 6;
constexpr std::int8_t power = 8; // 2 dBm on the bench.
constexpr std::uint32_t heap_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr std::size_t queue_size = 4;
constexpr std::size_t radio_bytes = 192;
constexpr std::size_t esp_now_overhead = 16;
constexpr std::size_t application_bytes = radio_bytes - esp_now_overhead - Router::s_header_size;
constexpr char config_name[] = "bayou_hw";
constexpr char config_key[] = "roster4";
constexpr std::size_t mac_bytes = sizeof(Mac::m_data);
static_assert(Scheduler::max_packet_bytes <= application_bytes);

void run_survival_benchmark() {
    namespace survival = tet_survival_game::class_player;
    static constexpr std::array<bayou::SetupEntry, 1> root_row{{{2, 4}}};
    static constexpr std::array<bayou::SetupEntry, 1> player_row{{{3, 5}}};
    constexpr bayou::SetupContext root_setup{{0, 0, 0, 0, 0, 1}, 43, root_row};
    constexpr bayou::SetupContext player_setup{{0, 0, 0, 0, 0, 2}, 43, player_row};
    const auto environment = tet_survival_game::resolve_environment(root_setup);
    const auto initial = environment ? survival::resolve_initial(player_setup, *environment) : std::nullopt;
    const auto exploration =
        survival::pack_event_payload(survival::operation_explore, std::array<std::uint64_t, 3>{1, 3, 4});
    if (!initial || !exploration) {
        puts("BAYOU ERROR survival setup");
        return;
    }

    constexpr std::size_t actions = 16;
    using SurvivalReplica =
        bayou::Replica<survival::GameDefinition::State, survival::EventPayload, 2, actions, survival::targets.size()>;
    using SurvivalCodec = bayou::PacketCodec<2, survival::event_payload_bytes>;
    constexpr bayou::Epoch<2> owner_epoch{43, {1, 2}, 0};
    constexpr bayou::CommitPolicy policy{bayou::CommitPolicy::timeout_only, 0};
    const auto application = survival::bind_application(*initial);
    const auto heap_before = heap_caps_get_free_size(heap_caps);
    auto authority = std::make_unique<SurvivalReplica>(owner_epoch, 0, application, survival::targets, policy);
    auto mirror = std::make_unique<SurvivalReplica>(owner_epoch, 1, application, survival::targets, policy);
    const auto heap_used = heap_before - heap_caps_get_free_size(heap_caps);
    if (!authority->initialize(application.initial, initial->targets) ||
        !mirror->initialize(application.initial, initial->targets)) {
        puts("BAYOU ERROR survival initialization");
        return;
    }

    const SurvivalCodec codec(owner_epoch.epoch, application.resolve_stable);
    std::array<std::uint8_t, SurvivalCodec::max_packet_bytes> bytes{};
    std::size_t payload_peak = 0;
    auto transfer = [&](const auto& record, std::uint32_t now) {
        const auto size = codec.encode(record, bytes);
        if (!size)
            return false;

        payload_peak = std::max(payload_peak, *size);
        const auto packet = codec.decode(std::span(bytes).first(*size));
        if (!packet)
            return false;

        const auto* decoded = std::get_if<std::decay_t<decltype(record)>>(&*packet);
        return decoded && mirror->receive(*decoded, now) == bayou::Result::Applied;
    };

    const auto start = esp_timer_get_time();
    for (std::uint32_t i = 1; i <= actions; ++i) {
        const auto payload = i % 2 == 0 ? *exploration : survival::EventPayload{survival::operation_refuel};
        if (authority->submit(payload, i) != bayou::Result::Applied || !transfer(*authority->operation({0, i}), i)) {
            puts("BAYOU ERROR survival operation");
            return;
        }
    }

    const auto submit_us = esp_timer_get_time() - start;
    const auto commit_start = esp_timer_get_time();
    for (std::uint32_t i = 0; i < actions; ++i) {
        bayou::Commit commit{};
        if (authority->commit(actions + i, &commit) != bayou::Result::Applied || !transfer(commit, actions + i)) {
            puts("BAYOU ERROR survival commit");
            return;
        }
    }

    const auto commit_us = esp_timer_get_time() - commit_start;
    const auto& state = mirror->committed_view();
    const auto ore = static_cast<std::uint32_t>(survival::field_value(state, survival::state::field_ore));
    const auto supplies = static_cast<std::uint32_t>(survival::field_value(state, survival::state::field_campSupplies));
    if (authority->progress().committed != actions || mirror->progress().committed != actions ||
        authority->committed_view() != state || mirror->view() != state || supplies != 56 || ore < 16 || ore > 48 ||
        authority->submit(*exploration, 100) != bayou::Result::Full) {
        puts("BAYOU ERROR survival outcome");
        return;
    }

    printf("BAYOU OK survival actions=%zu submit_us=%" PRId64 " commit_us=%" PRId64
           " replica_bytes=%zu pair_heap_used=%zu payload_peak=%zu ore=%" PRIu32 " supplies=%" PRIu32 "\n",
           actions, submit_us, commit_us, sizeof(SurvivalReplica), heap_used, payload_peak, ore, supplies);
}

struct Settings {
    bayou::Origin origin;
    std::array<Mac, members> roster;
};

struct Received {
    Mac source;
    std::uint16_t size;
    std::array<std::uint8_t, application_bytes> data;
};

std::uint64_t boot_millis() {
    return static_cast<std::uint64_t>(esp_timer_get_time() / 1000);
}

bool radio_running = false;
std::int8_t actual_power = 0;

void radio_start() {
    if (radio_running)
        return;

    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_max_tx_power(power));
    ESP_ERROR_CHECK(esp_wifi_get_max_tx_power(&actual_power));
    if (actual_power != power)
        std::abort();

    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE));
    radio_running = true;
    printf("BAYOU POWER tx_power_qdbm=%d cpu_mhz=%d radio_on=1\n", actual_power, esp_clk_cpu_freq() / 1000000);
}

void radio_stop() {
    if (!radio_running)
        return;

    ESP_ERROR_CHECK(esp_wifi_stop());
    radio_running = false;
}

void radio_init() {
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    wifi_init_config_t wifi = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wifi));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    radio_start();
    ESP_ERROR_CHECK(esp_now_init());
    // Quiet boot: never resume old-session radio traffic without the driver.
    radio_stop();
}

std::optional<Settings> load_settings() {
    nvs_handle_t nvs{};
    if (nvs_open(config_name, NVS_READONLY, &nvs) != ESP_OK)
        return std::nullopt;

    std::array<std::uint8_t, 1 + members * mac_bytes> bytes{};
    auto size = bytes.size();
    const auto result = nvs_get_blob(nvs, config_key, bytes.data(), &size);
    nvs_close(nvs);
    if (result != ESP_OK || size != bytes.size() || bytes[0] >= members)
        return std::nullopt;

    Settings settings{.origin = bytes[0], .roster = {}};
    for (std::size_t origin = 0; origin < members; ++origin)
        std::memcpy(settings.roster[origin].data(), bytes.data() + 1 + origin * mac_bytes, mac_bytes);

    return settings;
}

bool save_settings(Settings settings) {
    nvs_handle_t nvs{};
    if (nvs_open(config_name, NVS_READWRITE, &nvs) != ESP_OK)
        return false;

    std::array<std::uint8_t, 1 + members * mac_bytes> bytes{settings.origin};
    for (std::size_t origin = 0; origin < members; ++origin)
        std::memcpy(bytes.data() + 1 + origin * mac_bytes, settings.roster[origin].data(), mac_bytes);

    const bool saved = nvs_set_blob(nvs, config_key, bytes.data(), bytes.size()) == ESP_OK && nvs_commit(nvs) == ESP_OK;
    nvs_close(nvs);
    return saved;
}

bool clear_settings() {
    nvs_handle_t nvs{};
    if (nvs_open(config_name, NVS_READWRITE, &nvs) != ESP_OK)
        return false;

    const auto result = nvs_erase_key(nvs, config_key);
    const bool erased = (result == ESP_OK || result == ESP_ERR_NVS_NOT_FOUND) && nvs_commit(nvs) == ESP_OK;
    nvs_close(nvs);
    return erased;
}

const esp_partition_t* journal_flash() {
    return esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "tet_log");
}

bool blank(const esp_partition_t* flash) {
    std::array<std::uint8_t, 256> scratch{};
    for (std::size_t offset = 0; offset < flash->size; offset += scratch.size()) {
        const auto size = std::min<std::size_t>(scratch.size(), flash->size - offset);
        if (esp_partition_read(flash, offset, scratch.data(), size) != ESP_OK ||
            !std::all_of(scratch.begin(), scratch.begin() + size, [](auto byte) { return byte == 0xff; }))
            return false;
    }

    return true;
}

std::optional<std::uint32_t> number(std::string_view text, int base = 10) {
    if (text.empty())
        return std::nullopt;

    std::uint32_t value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value, base);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size())
        return std::nullopt;

    return value;
}

std::optional<Mac> mac_address(std::string_view text) {
    const bool separated = text.size() == 17;
    if (!separated && text.size() != 12)
        return std::nullopt;

    Mac mac{};
    for (std::size_t i = 0; i < mac_bytes; ++i) {
        const auto offset = i * (separated ? 3 : 2);
        if (separated && i != 0 && text[offset - 1] != ':')
            return std::nullopt;

        const auto byte = number(text.substr(offset, 2), 16);
        if (!byte)
            return std::nullopt;

        mac.data()[i] = static_cast<std::uint8_t>(*byte);
    }

    return mac;
}

std::optional<Settings> parse_settings(std::string_view arguments, const Mac& local) {
    const auto split = arguments.find(' ');
    const auto origin = number(arguments.substr(0, split));
    if (!origin || *origin >= members || split == std::string_view::npos)
        return std::nullopt;

    arguments.remove_prefix(split + 1);
    Settings settings{.origin = static_cast<bayou::Origin>(*origin), .roster = {}};
    for (auto& address : settings.roster) {
        const auto end = arguments.find(' ');
        const auto mac = mac_address(arguments.substr(0, end));
        if (!mac || (mac->data()[0] & 1) || *mac == Mac{})
            return std::nullopt;

        address = *mac;
        arguments.remove_prefix(end == std::string_view::npos ? arguments.size() : end + 1);
    }

    auto sorted = settings.roster;
    std::sort(sorted.begin(), sorted.end());
    if (!arguments.empty() || settings.roster[*origin] != local ||
        std::adjacent_find(sorted.begin(), sorted.end()) != sorted.end())
        return std::nullopt;

    return settings;
}

const char* result_name(bayou::Result result) {
    switch (result) {
    case bayou::Result::Applied:
        return "applied";
    case bayou::Result::Duplicate:
        return "duplicate";
    case bayou::Result::Invalid:
        return "invalid";
    case bayou::Result::Full:
        return "full";
    case bayou::Result::Waiting:
        return "waiting";
    case bayou::Result::NotAuthority:
        return "not_authority";
    case bayou::Result::JournalFault:
        return "journal_fault";
    case bayou::Result::Obsolete:
        return "obsolete";
    }

    return "invalid";
}

void reboot() {
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(120));
    esp_restart();
}

class Firmware {
  public:
    Firmware(std::size_t before_radio, std::size_t radio_minimum)
        : m_transport(Transport::singleton()), m_router(m_transport), m_before_radio(before_radio),
          m_radio_minimum(radio_minimum) {}

    void run() {
        m_queue = xQueueCreateStatic(queue_size, sizeof(Received), m_queue_data.data(), &m_queue_control);
        if (!m_queue)
            std::abort();

        m_router.register_callback([this](Packet packet) {
            if (packet.payload.size() > application_bytes)
                return;

            Received received{
                .source = packet.source, .size = static_cast<std::uint16_t>(packet.payload.size()), .data = {}};
            std::copy(packet.payload.begin(), packet.payload.end(), received.data.begin());
            xQueueSend(m_queue, &received, 0);
        });
        m_transport.register_callback([this](Packet packet) {
            if (packet.payload.size() <= application_bytes + Router::s_header_size)
                m_router.handle_packet(packet);
        });
        m_baseline = heap_caps_get_free_size(heap_caps);
        ESP_ERROR_CHECK(heap_caps_monitor_local_minimum_free_size_start());
        if (const auto settings = load_settings())
            boot_replica(*settings);

        status();
        for (;;) {
            read_console();
            service_radio();
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }

  private:
    Transport& m_transport;
    Router m_router;
    std::optional<Chronicler> m_storage;
    std::optional<Journal> m_journal;
    std::optional<Replica> m_replica;
    std::optional<Scheduler> m_scheduler;
    std::optional<Settings> m_settings;
    StaticQueue_t m_queue_control{};
    alignas(Received) std::array<std::uint8_t, queue_size * sizeof(Received)> m_queue_data{};
    QueueHandle_t m_queue = nullptr;
    std::array<char, 96> m_line{};
    std::size_t m_line_size = 0;
    bool m_line_overflow = false;
    std::uint32_t m_time_base = 0;
    std::uint64_t m_base_boot_time = 0;
    bool m_connected = false;
    std::size_t m_baseline = 0;
    std::size_t m_before_radio;
    std::size_t m_radio_minimum;
    std::uint32_t m_sent = 0;
    std::uint32_t m_received = 0;
    std::uint32_t m_duplicates = 0;
    std::optional<std::uint32_t> m_retry;
    std::optional<std::uint32_t> m_last_transmit;
    std::size_t m_peak_datagram = 0;

    static void report(const char* operation, bayou::Result result) {
        printf("BAYOU %s %s result=%s\n", result == bayou::Result::Applied ? "OK" : "ERROR", operation,
               result_name(result));
        fflush(stdout);
    }

    std::uint32_t now() const {
        const auto value = m_time_base + boot_millis() - m_base_boot_time;
        return static_cast<std::uint32_t>(std::min<std::uint64_t>(std::numeric_limits<std::uint32_t>::max(), value));
    }

    void boot_replica(Settings settings) {
        const auto* flash = journal_flash();
        if (!flash) {
            puts("BAYOU ERROR setup missing_tet_log");
            return;
        }

        try {
            auto storage = Chronicler::load(flash, 1, false);
            if (storage)
                m_storage.emplace(std::move(*storage));
            else if (blank(flash))
                m_storage.emplace(Chronicler::create(flash, 1, false));
            else
                throw std::runtime_error("unrecognized journal");

            m_journal.emplace(*m_storage, epoch.epoch);
            m_replica.emplace(epoch, settings.origin, application, generated::targets,
                              bayou::CommitPolicy{bayou::CommitPolicy::timeout_only, commit_timeout_ms},
                              &Journal::persist, &*m_journal);
            if (!m_journal->recover(*m_replica))
                throw std::runtime_error("journal recovery failed");

            m_time_base = m_journal->last_record_time();
            m_base_boot_time = boot_millis();
            m_scheduler.emplace(epoch.epoch, settings.origin, timing, application.resolve_stable);
            for (bayou::Origin origin = 0; origin < members; ++origin) {
                if (origin == settings.origin)
                    continue;

                if (!m_scheduler->observe(origin))
                    throw std::runtime_error("invalid peer");

                esp_now_peer_info_t peer{};
                std::memcpy(peer.peer_addr, settings.roster[origin].data(), mac_bytes);
                peer.channel = channel;
                peer.ifidx = WIFI_IF_STA;
                const auto result = esp_now_add_peer(&peer);
                if (result != ESP_OK && result != ESP_ERR_ESPNOW_EXIST)
                    throw std::runtime_error("adding ESP-NOW peer failed");
            }

            m_settings = settings;
            puts("BAYOU OK setup");
        } catch (const std::exception& error) {
            printf("BAYOU ERROR setup %s\n", error.what());
            m_scheduler.reset();
            m_replica.reset();
            m_journal.reset();
            m_storage.reset();
        }

        fflush(stdout);
    }

    void status() const {
        const auto mac = m_transport.my_address();
        const auto progress = m_replica ? m_replica->progress() : bayou::Progress<members>{};
        const auto view = m_replica ? m_replica->view() : generated::game.initial;
        const auto committed = m_replica ? m_replica->committed_view() : generated::game.initial;
        const auto free = heap_caps_get_free_size(heap_caps);
        const auto minimum = heap_caps_get_minimum_free_size(heap_caps);
        const auto active_heap = m_baseline > minimum ? m_baseline - minimum : 0;
        const auto whole_minimum = std::min(m_radio_minimum, minimum);
        const auto system_heap = m_before_radio > whole_minimum ? m_before_radio - whole_minimum : 0;
        const std::size_t stack_free = uxTaskGetStackHighWaterMark(nullptr);
        const std::size_t stack_used =
            CONFIG_ESP_MAIN_TASK_STACK_SIZE > stack_free ? CONFIG_ESP_MAIN_TASK_STACK_SIZE - stack_free : 0;
        printf("BAYOU STATUS mac=%02x:%02x:%02x:%02x:%02x:%02x role=%d online=%d time=%" PRIu32 " uptime=%" PRIu64
               " recv0=%" PRIu32 " recv1=%" PRIu32 " recv2=%" PRIu32 " recv3=%" PRIu32 " committed=%" PRIu32
               " seal0=%" PRIu32 " seal1=%" PRIu32 " seal2=%" PRIu32 " seal3=%" PRIu32 " purchases=%" PRIu32
               " rejected=%" PRIu32 " resources=%" PRIu32 " committed_rejected=%" PRIu32 " factory=%" PRIu32
               " visits=%" PRIu32 " sent=%" PRIu32 " received=%" PRIu32 " duplicates=%" PRIu32
               " image=%zu radio_peak=%zu heap_baseline=%zu heap_free=%zu heap_min=%zu stack_used=%zu fixed=%zu "
               "runtime_peak=%zu"
               " pre_radio_heap=%zu overall_heap_min=%zu runtime_wifi_peak=%zu"
               " radio_on=%d tx_power_qdbm=%d cpu_mhz=%d\n",
               mac.data()[0], mac.data()[1], mac.data()[2], mac.data()[3], mac.data()[4], mac.data()[5],
               m_settings ? m_settings->origin : -1, m_connected, now(), boot_millis(), progress.received[0],
               progress.received[1], progress.received[2], progress.received[3], progress.committed, progress.sealed[0],
               progress.sealed[1], progress.sealed[2], progress.sealed[3],
               static_cast<std::uint32_t>(generated::field_value(view, generated::field_purchases)),
               static_cast<std::uint32_t>(generated::field_value(view, generated::field_rejected)),
               static_cast<std::uint32_t>(generated::field_value(view, generated::field_resources)),
               static_cast<std::uint32_t>(generated::field_value(committed, generated::field_rejected)),
               m_replica ? m_replica->stable_value(factory).value_or(0) : 0,
               m_replica ? m_replica->stable_value(visits).value_or(0) : 0, m_sent, m_received, m_duplicates,
               m_journal ? m_journal->image_bytes() : 0, m_peak_datagram, m_baseline, free, minimum, stack_used,
               sizeof(Firmware), sizeof(Firmware) + stack_used + active_heap, m_before_radio, whole_minimum,
               sizeof(Firmware) + stack_used + system_heap, radio_running, actual_power, esp_clk_cpu_freq() / 1000000);
        fflush(stdout);
    }

    void service_radio() {
        Received received{};
        const Codec codec(epoch.epoch, application.resolve_stable);
        while (xQueueReceive(m_queue, &received, 0) == pdTRUE) {
            if (!m_settings || !m_connected)
                continue;

            const auto& roster = m_settings->roster;
            const auto source = std::find(roster.begin(), roster.end(), received.source);
            if (source == roster.end())
                continue;

            const auto peer = static_cast<bayou::Origin>(source - roster.begin());
            const auto data = std::span(received.data).first(received.size);
            const auto packet = codec.decode(data);
            const auto* operation = packet ? std::get_if<Codec::Record>(&*packet) : nullptr;
            const bool known = operation && m_replica->operation(operation->id);
            if (m_scheduler->receive(*m_replica, peer, now(), data)) {
                ++m_received;
                if (known)
                    ++m_duplicates;
            }
        }

        if (!m_settings || !m_connected)
            return;

        const auto time = now();
        if (m_last_transmit && time - *m_last_transmit < timing.minimum_ms)
            return;

        std::array<std::uint8_t, Scheduler::max_packet_bytes> scratch{};
        if (m_retry) {
            const auto* record = m_replica->operation({m_settings->origin, *m_retry});
            m_retry.reset();
            if (record) {
                if (const auto size = codec.encode(*record, scratch)) {
                    const auto peer = static_cast<bayou::Origin>((m_settings->origin + 1) % members);
                    transmit(peer, std::span(scratch).first(*size), time);
                    return;
                }
            }
        }

        if (const auto packet = m_scheduler->poll(*m_replica, time, scratch))
            transmit(packet->peer, std::span(scratch).first(packet->bytes), time);
    }

    void transmit(bayou::Origin peer, std::span<const std::uint8_t> data, std::uint32_t time) {
        m_last_transmit = time;
        ++m_sent;
        m_peak_datagram = std::max(m_peak_datagram, data.size() + esp_now_overhead + Router::s_header_size);
        m_router.send(
            {.source = {}, .target = m_settings->roster[peer], .source_seq = 0, .payload = {data.begin(), data.end()}},
            0);
    }

    void read_console() {
        std::array<std::uint8_t, 64> input{};
        for (int count; (count = usb_serial_jtag_read_bytes(input.data(), input.size(), 0)) > 0;) {
            for (int index = 0; index < count; ++index) {
                const auto c = static_cast<char>(input[index]);
                if (c == '\r')
                    continue;

                if (c == '\n') {
                    if (m_line_overflow)
                        puts("BAYOU ERROR line_too_long");
                    else
                        execute(std::string_view(m_line.data(), m_line_size));

                    m_line_size = 0;
                    m_line_overflow = false;
                } else if (m_line_size != m_line.size()) {
                    m_line[m_line_size++] = c;
                } else {
                    m_line_overflow = true;
                }
            }
        }
    }

    void execute(std::string_view line) {
        const auto separator = line.find(' ');
        const auto command = line.substr(0, separator);
        const auto argument = separator == std::string_view::npos ? std::string_view{} : line.substr(separator + 1);
        if (command == "status") {
            status();
        } else if (command == "survival") {
            run_survival_benchmark();
        } else if (command == "setup") {
            const auto settings = parse_settings(argument, m_transport.my_address());
            if (!settings) {
                puts("BAYOU ERROR setup expected_origin_and_four_roster_macs");
            } else if (m_settings || load_settings()) {
                puts("BAYOU ERROR setup already_configured");
            } else {
                if (save_settings(*settings))
                    boot_replica(*settings);
                else
                    puts("BAYOU ERROR setup nvs_write");
            }
        } else if (command == "reboot") {
            puts("BAYOU OK reboot");
            reboot();
        } else if (command == "wipe") {
            const auto* flash = journal_flash();
            if (flash && esp_partition_erase_range(flash, 0, flash->size) == ESP_OK && clear_settings()) {
                puts("BAYOU OK wipe");
                reboot();
            } else {
                puts("BAYOU ERROR wipe");
            }
        } else if (command == "down" || command == "up") {
            m_connected = command == "up";
            if (m_connected)
                radio_start();
            else
                radio_stop();

            printf("BAYOU OK %.*s\n", static_cast<int>(command.size()), command.data());
        } else if (command.empty()) {
            return;
        } else if (!m_settings) {
            puts("BAYOU ERROR setup_required");
        } else if (command == "duplicate") {
            const auto sequence = number(argument);
            if (!sequence || !m_replica->operation({m_settings->origin, *sequence})) {
                puts("BAYOU ERROR duplicate unknown_sequence");
            } else if (!m_connected || m_retry) {
                puts("BAYOU ERROR duplicate unavailable");
            } else {
                m_retry = *sequence;
                puts("BAYOU OK duplicate");
            }
        } else if (command == "seal") {
            const auto value = number(argument);
            if (value)
                report("seal", m_replica->seal(*value, now()));
            else
                puts("BAYOU ERROR seal expected_u32");
        } else if (command == "checkpoint") {
            const auto result = m_journal->checkpoint(*m_replica);
            if (result == bayou::WriteResult::Accepted)
                puts("BAYOU OK checkpoint");
            else
                puts(result == bayou::WriteResult::Full ? "BAYOU ERROR checkpoint full"
                                                        : "BAYOU ERROR checkpoint fault");
        } else if (command == "commit") {
            bayou::Commit commit{};
            const auto result = m_replica->commit(now(), &commit);
            if (result == bayou::Result::Applied)
                printf("BAYOU OK commit position=%" PRIu32 " origin=%u sequence=%" PRIu32 "\n", commit.position,
                       commit.id.origin, commit.id.sequence);
            else
                report("commit", result);
        } else if (command == "spend" || command == "visit" || command == "unlock") {
            const auto code = command == "spend"   ? generated::operation_spend
                              : command == "visit" ? generated::operation_visitCamp
                                                   : generated::operation_unlockFactory;
            bayou::OperationId id{};
            const auto result = m_replica->submit({code}, now(), {}, &id);
            if (result == bayou::Result::Applied) {
                const auto* record = m_replica->operation(id);
                printf("BAYOU OK %.*s origin=%u sequence=%" PRIu32 " timestamp=%" PRIu32 "\n",
                       static_cast<int>(command.size()), command.data(), id.origin, id.sequence, record->timestamp);
            } else {
                report("submit", result);
            }
        } else {
            puts("BAYOU ERROR unknown_command");
        }

        fflush(stdout);
    }
};

static_assert(sizeof(Firmware) + CONFIG_ESP_MAIN_TASK_STACK_SIZE < 60 * 1024);

} // namespace

extern "C" void app_main() {
    usb_serial_jtag_driver_config_t usb{.tx_buffer_size = 2048, .rx_buffer_size = 512};
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&usb));
    ESP_ERROR_CHECK(nvs_flash_init());
    const auto before_radio = heap_caps_get_free_size(heap_caps);
    ESP_ERROR_CHECK(heap_caps_monitor_local_minimum_free_size_start());
    radio_init();
    const auto radio_minimum = heap_caps_get_minimum_free_size(heap_caps);
    ESP_ERROR_CHECK(heap_caps_monitor_local_minimum_free_size_stop());
    static Firmware firmware(before_radio, radio_minimum);
    firmware.run();
}
