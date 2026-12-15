// One image for every board: a device plays the class the organizer stored on it (`linked`), else its setup row's, else
// the one it declares (`class`, both kept in NVS). Inputs, outputs and root commands go over the serial console, one command per line: the
// console is the board's `Hardware` (docs/porting.md), the first one, for the bench.
#include "bricks/buttons/idf.hpp"
#include "bricks/disnet/esp_now.hpp"
#include "bricks/disnet/mesh.hpp"
#include "bricks/disnet/radio_link.hpp"
#include "bricks/tet/radio/filtered_radio.hpp"
#include "bricks/tet/radio/firmware_mesh.hpp"
#include "bricks/tet/console_library.hpp"
#include "bricks/tet/console_linking.hpp"
#include "bricks/tet/console_params.hpp"
#include "bricks/tet/console_views.hpp"
#include "bricks/tet/failure_log.hpp"
#include "bricks/tet/node.hpp"
#include "bricks/tet/render_api.hpp"
#include "bricks/tet/root_role.hpp"
#include "bricks/tet/words.hpp"
#include "../../common/corrections_console.hpp"
#include "../../common/gateway_mode.hpp"
#include "../../common/library_files.hpp"
#include "../../common/marker_console.hpp"
#include "../../common/session_console.hpp"
#include "../../common/radio_power.hpp"
#include "../../common/recovery.hpp"
#include "lamps.hpp"

#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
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
#include <utility>
#include <vector>

namespace {

using Transport = bricks::disnet::esp_now::EspNow;
using Radio = bricks::tet::FilteredRadio<Transport>;
using Mesh = bricks::disnet::mesh::Mesh;
// ESP-NOW v2 (ESP-IDF 6.1 sends up to 1470 bytes per frame without configuration): every tet frame fits one datagram.
static_assert(Radio::max_raw_bytes >= bricks::disnet::mesh::datagram_bytes);
static_assert(bricks::disnet::mesh::payload_bytes == bricks::tet::bayou::max_datagram_bytes);
using bricks::tet::Device;

constexpr const char* device_type = "semaphore";
/// The semaphore's 12 LEDs, on the pin of its earlier firmwares.
using Leds = bricks::tet::semaphore::Lamps;
constexpr gpio_num_t leds_pin = GPIO_NUM_8;
constexpr std::uint8_t radio_channel = 6;
/// Radio, console and `Node::tick` each pass; the renderer runs only when `Node` says it is due.
constexpr TickType_t loop_period = pdMS_TO_TICKS(bricks::tet::firmware_loop_ms);

/// Guards `reach`, which the ESP-NOW callback reads.
std::mutex reach_mutex;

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

/// Test aids: pretend that some boards are out of reach, or that the radio loses packets. Kept in RAM only: a restart or
/// a new image hears everyone again.
struct Reach {
    std::set<std::uint64_t> allowed; ///< Empty for everyone.
    bool isolated = false;
    unsigned loss_percent = 0;

    bool hears(std::uint64_t mac) const {
        return !isolated && (allowed.empty() || allowed.contains(mac)) && esp_random() % 100 >= loss_percent;
    }

    /// Whom it hears, for `status`: `all`, `none`, or their addresses.
    std::string text() const {
        if (isolated)
            return "none";

        if (allowed.empty())
            return "all";

        std::string out;

        for (const auto mac : allowed) {
            char hex[16];
            std::snprintf(hex, sizeof(hex), "%s%012llx", out.empty() ? "" : ",", static_cast<unsigned long long>(mac));
            out += hex;
        }

        return out;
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
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    wifi_init_config_t wifi = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wifi));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_set_channel(radio_channel, WIFI_SECOND_CHAN_NONE));
    ESP_ERROR_CHECK(esp_wifi_set_max_tx_power(bricks::tet::radio_power));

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

/// The radio's power as set, in whole dBm: 20 for games, 2 on the bench (radio_power.hpp).
int radio_dbm() {
    std::int8_t quarters = 0;
    esp_wifi_get_max_tx_power(&quarters);
    return quarters / 4;
}

const esp_partition_t* find_partition(const char* label) {
    const auto* partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, label);

    if (!partition)
        throw std::runtime_error(std::string("missing partition ") + label);

    return partition;
}

/// A root journals the archive of every device's records in `tet_root_journal` where the partition table has one
/// (docs/full-root.md), else in
/// the device's `tet_journal`. External flash or an SD card to hold it is not built.
bricks::tet::NodeStorage storage(bool is_root) {
    const auto* root_journal =
        is_root ? esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "tet_root_journal")
                : nullptr;

    if (!root_journal)
        return {.journal = find_partition("tet_journal"),
                .library = &bricks::tet::devices::library_files()};

    return {.journal = root_journal,
            .library = &bricks::tet::devices::library_files(),
            .device_journal = find_partition("tet_journal")};
}

/// Found once at boot, so recording a failure later allocates nothing. `wipe` keeps it; a full log overwrites its oldest.
bricks::tet::FailureLog& failures() {
    static bricks::tet::FailureLog log(find_partition("tet_failures"));
    return log;
}

void print_failure(const char* tag, const bricks::tet::FailureLog::Failure& failure) {
    const std::string_view detail(failure.detail.data(), strnlen(failure.detail.data(), failure.detail.size()));
    printf("%s %.*s session=%llx uptime=%lu %.*s\n", tag, static_cast<int>(name(failure.error).size()),
           name(failure.error).data(), static_cast<unsigned long long>(failure.session),
           static_cast<unsigned long>(failure.uptime_ms), static_cast<int>(detail.size()), detail.data());
}

/// Erases the partitions named; `tet_root_journal`, which a partition table may leave out, only where it is.
void erase_partitions(std::initializer_list<const char*> labels) {
    for (const auto* label : labels) {
        const auto* partition =
            std::string_view(label) == "tet_root_journal"
                ? esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, label)
                : find_partition(label);

        if (partition)
            ESP_ERROR_CHECK(esp_partition_erase_range(partition, 0, partition->size));
    }
}

bricks::tet::RootSetting load_root_setting() {
    nvs_handle_t nvs;
    std::uint8_t value = 0;

    if (nvs_open("tet", NVS_READONLY, &nvs) == ESP_OK) {
        nvs_get_u8(nvs, "root", &value);
        nvs_close(nvs);
    }

    return value > 2 ? bricks::tet::RootSetting::Root : static_cast<bricks::tet::RootSetting>(value);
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


void store_text(const char* key, const std::string& name) {
    if (load_text(key) == name)
        return;

    nvs_handle_t nvs;
    ESP_ERROR_CHECK(nvs_open("tet", NVS_READWRITE, &nvs));
    ESP_ERROR_CHECK(nvs_set_str(nvs, key, name.c_str()));
    ESP_ERROR_CHECK(nvs_commit(nvs));
    nvs_close(nvs);
}

void store_root_setting(bricks::tet::RootSetting setting) {
    nvs_handle_t nvs;
    ESP_ERROR_CHECK(nvs_open("tet", NVS_READWRITE, &nvs));
    ESP_ERROR_CHECK(nvs_set_u8(nvs, "root", static_cast<std::uint8_t>(setting)));
    ESP_ERROR_CHECK(nvs_commit(nvs));
    nvs_close(nvs);
}

/// The console's events, by the names the `semaphore` device adapters know.
struct Tap {
    static constexpr std::string_view name = "tap";
};

struct Light {
    static constexpr std::string_view name = "light";
};

/// A click of both buttons together, in place of their clicks (bricks buttons' `ChordClicked`). Its parameter `buttons`
/// is their mask, bit 0 SW1 and bit 1 SW2: always 0b11, the one chord of two buttons.
struct Chord {
    static constexpr std::string_view name = "chord";
    static constexpr bricks::buttons::Mask both = 0b11;

    bricks::buttons::Mask _buttons = 0;

    std::array<bricks::tet::EventParameter, 1> parameters() const {
        return {bricks::tet::EventParameter{._name = "buttons", ._value = _buttons}};
    }
};

/// A gesture of SW1 (`Button` 0) or SW2 (1) as the game's event, `sw1_clicked` for a click of SW1 (bricks buttons).
template <std::size_t Button, typename Gesture>
struct SwitchEvent {
  private:
    static constexpr auto text = [] {
        std::array<char, 4 + Gesture::name.size()> out{'s', 'w', static_cast<char>('1' + Button), '_'};
        std::copy(Gesture::name.begin(), Gesture::name.end(), out.begin() + 4);
        return out;
    }();

  public:
    static constexpr std::string_view name{text.data(), text.size()};
};

template <std::size_t Button>
using SwitchEvents = bricks::utility::type_list::type<
    SwitchEvent<Button, bricks::buttons::Pressed>, SwitchEvent<Button, bricks::buttons::Released>,
    SwitchEvent<Button, bricks::buttons::Clicked>, SwitchEvent<Button, bricks::buttons::DoubleClicked>,
    SwitchEvent<Button, bricks::buttons::HoldStarted>, SwitchEvent<Button, bricks::buttons::HoldEnded>>;

/**
 * The serial console and the two buttons as the board's hardware. The buttons' gestures are events (`sw1_clicked`,
 * `chord` with its mask `buttons`, ...) and their statuses readings (`sw1`, `sw2`: 0 released, 1 pressed, 2 held past half
 * a second); `in <event> [<buttons>]` posts any event by its name, a chord with its mask in hex. Its render API
 * (`bind`) is `leds.set(i, colour)` and `leds.fill(colour)`, which set the game's colours under the board's own
 * indications (`Lamps`), and `text(s)`, printed as `TET OUTPUT <ms> <text>` when it changes (`null` when a run ends); a
 * hard error is printed as `TET ERROR <Name>` when it starts or changes, and turns the LEDs red until it is over. A `battery`
 * percentage (from 100) is a placeholder a bench script sets with `set battery <value>`, until a board reads its battery.
 */
class ConsoleHardware {
  public:
    using Events = bricks::utility::type_list::concat_t<bricks::utility::type_list::type<Tap, Light>, SwitchEvents<0>,
                                                      SwitchEvents<1>,
                                                      bricks::utility::type_list::type<Chord>>;
    explicit ConsoleHardware(Leds& leds) : m_leds(leds) {}

    template <typename Event>
    void on(std::function<void(const Event&)> handler) {
        m_handlers[Event::name] = [handler = std::move(handler)](bricks::buttons::Mask buttons) {
            if constexpr (bricks::tet::ParameterizedEvent<Event>)
                handler(Event{._buttons = buttons});
            else
                handler(Event{});
        };
    }

    /// Posts the event named `name`, a chord with the mask `buttons`; false if the hardware has none of that name, or
    /// the mask is not both buttons.
    bool post(std::string_view name, std::uint32_t buttons = 0) {
        const auto found = m_handlers.find(name);

        if (found == m_handlers.end() || !found->second || (name == Chord::name && buttons != Chord::both))
            return false;

        found->second(static_cast<bricks::buttons::Mask>(buttons));
        return true;
    }

    /// A gesture of the buttons, as the event of its button.
    template <typename Gesture>
    void gesture(const Gesture& gesture) {
        if constexpr (std::is_same_v<Gesture, bricks::buttons::ChordClicked>)
            post(Chord::name, gesture._buttons);
        else
            post(gesture._button == 0 ? SwitchEvent<0, Gesture>::name : SwitchEvent<1, Gesture>::name);
    }

    /// The buttons' statuses, for their readings.
    void buttons(bricks::buttons::Statuses statuses) {
        if (statuses == m_buttons)
            return;

        m_buttons = statuses;
        ++m_version;
    }

    /// The semaphore's render API, written out by hand (docs/screens.md#the-semaphore).
    void bind(bricks::tet::RenderApi& api) {
        api.method("text", [this](std::string text) { show(text); });
        api.group("leds")
            .method("set", [this](double index, double colour) { m_leds.set(index, colour); })
            .method("fill", [this](double colour) { m_leds.fill(colour); });
    }

    /// A run ends or begins: the game's colours go dark, and its text is none.
    void reset() {
        m_leds.game({});
        show("null");
    }

    /// The console has no card reader.
    std::optional<bricks::tet::GuestType> guest() const {
        return std::nullopt;
    }

    /// Sets placeholder reading `name`, and says so (`update`); false if the console has none of that name.
    bool set(std::string_view name, std::int32_t value) {
        if (name != "battery")
            return false;

        m_battery = value;
        ++m_version;
        return true;
    }

    std::optional<std::int32_t> reading(std::string_view name) const {
        if (name == "sw1" || name == "sw2")
            return static_cast<std::int32_t>(m_buttons[name == "sw1" ? 0 : 1]);

        return name == "battery" ? std::optional(m_battery) : std::nullopt;
    }

    std::uint32_t physical_version() const {
        return m_version;
    }

    /// A warning beside the game, such as a setup that is not the root's; empty when it is over.
    void warning(std::string_view text) {
        printf("TET WARNING %.*s\n", static_cast<int>(text.size()), text.data());
        fflush(stdout);
    }

    void error(std::optional<bricks::tet::Error> error) {
        if (m_error == error)
            return;

        m_error = error;
        m_leds.error(error.has_value());

        if (error) {
            printf("TET ERROR %s\n", std::string(bricks::tet::name(*error)).c_str());
            fflush(stdout);
        }
    }

  private:
    void show(const std::string& text) {
        if (text == m_shown)
            return;

        m_shown = text;
        printf("TET OUTPUT %llu %s\n", now_ms(), text.c_str());
        fflush(stdout);
    }

    /// By the event's name; a chord's is given its mask.
    std::map<std::string_view, std::function<void(bricks::buttons::Mask)>, std::less<>> m_handlers;
    Leds& m_leds;
    std::string m_shown = "?"; ///< The text last printed.
    std::optional<bricks::tet::Error> m_error;
    bricks::buttons::Statuses m_buttons{};
    std::int32_t m_battery = 100;
    std::uint32_t m_version = 0; ///< Raised by every `set` and change of the buttons, as a board's `update()` would be.
};

using Node = bricks::tet::Node<ConsoleHardware>;

/// Makes this device the root (docs/devices.md#one-of-them-is-the-root). Its own journal as the root begins anew, unless
/// it is still the root and only listening for another at boot.
void make_root() {
    if (load_root_setting() != bricks::tet::RootSetting::Root)
        Node::clear_root_journal(find_partition("tet_root_journal"));

    store_root_setting(bricks::tet::RootSetting::Root);
}

/**
 * The board's two buttons, SW1 at GPIO 1 and SW2 at GPIO 0, to ground when pressed (the board's own firmware, SemiSemafor's
 * pinout.hpp). Neither is a strapping pin of the ESP32-C3 (2, 8 and 9), so holding them at reset changes nothing of its
 * boot. Their gestures come from a bricks `buttons::Group<2>` through a bricks event loop without a task of its own, which
 * `poll` runs on the main loop, so that they reach the node on the task that owns it.
 */
class Switches {
  public:
    explicit Switches(ConsoleHardware& hardware)
        : m_pair(m_pins.held(), now_ms()),
          m_loop(Loop::create_basic(loop_args())),
          m_sender(m_loop, 0),
          m_hardware(hardware) {
        listen(static_cast<bricks::buttons::Events*>(nullptr));
    }

    /// Every pass of the main loop.
    void poll(std::uint64_t now) {
        m_pair.tick(now, m_pins.held(), m_sender);
        m_loop.run(0);
        m_hardware.buttons(m_pair.status());
    }

    /// Both held, debounced, also since switching on: they make the device the root.
    bool both_held() const {
        const auto held = m_pair.held();
        return held[0] && held[1];
    }

  private:
    using Loop = bricks::events::EventLoopManaged<bricks::buttons::EventBase>;

    /// No task of its own: `poll` runs it. Room for more than a pass's events.
    static esp_event_loop_args_t loop_args() {
        esp_event_loop_args_t args{};
        args.queue_size = 16;
        args.task_name = nullptr;
        return args;
    }

    bricks::buttons::GpioGroup<2> m_pins{GPIO_NUM_1, GPIO_NUM_0};
    bricks::buttons::Group<2> m_pair;
    Loop m_loop;
    bricks::buttons::LoopSender<Loop> m_sender;
    ConsoleHardware& m_hardware;

    template <typename... Gestures>
    void listen(bricks::utility::type_list::type<Gestures...>*) {
        (m_loop.on<Gestures>([this](const Gestures& gesture) {
            // A press in the first seconds may be the start of the root's buttons: it is not the game's.
            if (gesture._start >= bricks::tet::RootHold::window_ms)
                m_hardware.gesture(gesture);
        }),
         ...);
    }
};

void restart() {
    printf("TET RESTARTING\n");
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
}

void print_status(Node& node, bool is_root) {
    auto& device = node.device();
    const auto& state = device.state();

    printf("TET STATUS mac=%012llx root=%d capability=partial format=%u seq=%llu session=%08lx setup=%04x game=%016llx timeline=%u/%uB running=%d started=%d provisioning=%d "
           "clock=%d time=%llu items=%u received=%u overflowed=%u error=%s ttl=%u radio=%d hear=%s loss=%u sent=",
           device_mac(), is_root, static_cast<unsigned>(bricks::tet::format_version), state.seq,
           static_cast<unsigned long>(state.session),
           static_cast<unsigned>(state.setup), static_cast<unsigned long long>(state.game),
           static_cast<unsigned>(state.timeline._entries.size()), static_cast<unsigned>(state.timeline.bytes()),
           device.timeline_running(), state.timeline.boundaries() != 0, device.provisioning(), device.clock()._synchronized, device.clock().now(now_ms()),
           static_cast<unsigned>(node.library().items().size()), stats.received, stats.overflowed,
           node.error() ? std::string(bricks::tet::name(*node.error())).c_str() : "none",
           static_cast<unsigned>(node.airtime().flood().ttl()), radio_dbm(), reach.text().c_str(), reach.loss_percent);

    for (const auto& [kind, count] : stats.sent)
        printf("%02x:%u,", kind, count);

    printf(" heap=%u minheap=%u block=%u stack=%u loop_us=%lld uptime=%llu reset=%d failures=%u dropped=%lu "
           "%sproblem=\"%s\" warning=\"%s\" "
           "node_us=%lld tick_us=%lld command_us=%lld\n",
           static_cast<unsigned>(esp_get_free_heap_size()), static_cast<unsigned>(esp_get_minimum_free_heap_size()),
           static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)),
           static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)), stats.longest_loop_us, now_ms(),
           static_cast<int>(esp_reset_reason()), static_cast<unsigned>(failures().used()),
           static_cast<unsigned long>(failures().dropped()), bricks::tet::gateway_mode::status_field().c_str(),
           node.problem().c_str(), node.warning().c_str(),
           stats.longest_node_us, stats.longest_tick_us, stats.command_us);
    fflush(stdout);
    stats.longest_loop_us = stats.longest_node_us = stats.longest_tick_us = 0;
}

/// BENCH ONLY: prints `TET PARTIAL made=… acked=… events=…` whenever a partial-root session's requests made, requests the
/// root acknowledged, or timeline events (applied on a device, emitted on the root) change, so a bench script can time
/// them.
class PartialWatch {
  public:
    void poll(const Node& node) {
        const auto* session = node.partial();

        if (!session)
            return;

        const auto timeline_events = session->root()    ? session->root()->timeline_events()
                                     : session->local() ? session->local()->timeline_events()
                                                    : 0;
        const std::array<std::uint32_t, 3> now{session->outbox().made(), session->outbox().acked(), timeline_events};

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
    explicit Console(ConsoleHardware& hardware) : m_hardware(hardware) {}

    /// The node to command, again each time the device changes its role.
    void attach(Node& node, bool is_root) {
        m_node = &node;
        m_is_root = is_root;
        m_becoming_root = false;
    }

    /// `root 1 now` asked this ordinary device to become the root; the next lines wait for the root's node.
    bool becoming_root() const {
        return m_becoming_root;
    }

    void poll() {
        // What came after `root 1 now`, for the root's node.
        for (std::size_t i = 0; i < m_pending.size(); ++i) {
            if (m_pending[i] != '\n') {
                m_line += m_pending[i];
                continue;
            }

            execute();
            m_line.clear();

            if (m_becoming_root) {
                m_pending.erase(0, i + 1);
                return;
            }
        }

        m_pending.clear();
        char buffer[64];
        int count;

        while ((count = usb_serial_jtag_read_bytes(buffer, sizeof(buffer), 0)) > 0) {
            for (int i = 0; i < count; ++i) {
                if (buffer[i] != '\n') {
                    m_line += buffer[i];
                    continue;
                }

                execute();
                m_line.clear();

                if (m_becoming_root) {
                    m_pending.assign(buffer + i + 1, buffer + count);
                    return;
                }
            }
        }
    }

  private:
    Node* m_node = nullptr;
    ConsoleHardware& m_hardware;
    bool m_is_root = false;
    bool m_becoming_root = false;
    std::string m_line;
    std::string m_pending;
    std::vector<std::uint8_t> m_data;

    void execute() {
        // A gateway that plays: the computer's lines are the gateway's, and `root` is refused.
        if (bricks::tet::gateway_mode::playing && bricks::tet::gateway_mode::playing->command(m_line, now_ms())) {
            fflush(stdout);
            return;
        }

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

        if (auto query = bricks::tet::library_query(m_node->library(), m_line)) {
            printf("%s\n", query->c_str());
            return;
        }

        if (auto query = bricks::tet::views_query(m_node->partial(), device_mac(), m_line, now_ms())) {
            printf("%s\n", query->c_str());
            return;
        }

        if (auto reply = bricks::tet::linking_command(*m_node, m_line, now_ms())) {
            printf("%s\n", reply->c_str());
            return;
        }

        if (auto reply = bricks::tet::params_command(*m_node, m_line, now_ms())) {
            printf("%s\n", reply->c_str());
            return;
        }

        if (name == "status") {
            print_status(*m_node, m_is_root);
            return;
        }

        if (name == "state") {
            printf("TET STATE %s\n", m_node->state_text().c_str());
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
            result = m_node->library().put(data);
        } else if (name == "failures") {
            failures().each([](const auto& failure) { print_failure("TET FAILURE", failure); });
            result = failures().used();
        } else if (name == "has") {
            result = m_node->library().contains(read_hex(in));
        } else if (name == "create") {
            result = m_node->create_session(static_cast<std::uint16_t>(read_hex(in)), now_ms());
        } else if (name == "start" || name == "pause") {
            result = session_console::boundary(*m_node, name == "start", in, now_ms());
        } else if (name == "cancel") {
            session_console::cancel(*m_node, in, now_ms());
        } else if (name == "timeline") {
            result = session_console::list(*m_node);
        } else if (name == "schedule") {
            result = session_console::steps(*m_node, now_ms());
        } else if (name == "next") {
            result = session_console::expedite(*m_node, now_ms());
        } else if (name == "end") {
            result = session_console::end(*m_node, in, now_ms());
        } else if (name == "skip") {
            session_console::skip(*m_node, in, now_ms());
        } else if (name == "provision") {
            corrections_console::provision(*m_node, in, now_ms());
        } else if (name == "correct") {
            result = corrections_console::correct(*m_node, read_hex(in), in, now_ms());
        } else if (name == "corrections") {
            result = corrections_console::list(*m_node);
        } else if (name == "conflicts") {
            result = corrections_console::conflicts(*m_node, in, now_ms());
        } else if (name == "share") {
            result = corrections_console::share(*m_node, in, now_ms());
        } else if (name == "in") {
            // Answers whether the event became an event of the game; a chord's mask follows its name: `in chord 3`.
            std::string event;
            std::string buttons;
            in >> event >> buttons;
            const auto before = m_node->_events;

            if (!m_hardware.post(event, std::strtoul(buttons.c_str(), nullptr, 16)))
                throw std::runtime_error("unknown event, or a mask that is no chord");

            result = m_node->_events - before;
        } else if (name == "set") {
            // A placeholder physical reading: `set battery 40`.
            std::string reading;
            std::int32_t value = 0;
            in >> reading >> value;

            if (!m_hardware.set(reading, value))
                throw std::runtime_error("unknown reading");
        } else if (name == "gateway") {
            // A gateway from the next boot, which is now (devices/common/gateway_mode.hpp).
            bricks::tet::gateway_mode::store(bricks::tet::gateway_mode::mode(read_hex(in)));
            printf("TET OK gateway 0\n");
            restart();
        } else if (name == "root") {
            // `root 1` from the next restart, `root 1 now` at once, `root 0` from the next restart.
            const bool root = read_hex(in) != 0;
            // Answered with the setting asked for: `TET OK root 1`.
            result = root;
            std::string when;
            in >> when;

            if (when == "now" && root)
                m_becoming_root = !m_is_root;
            else if (!when.empty())
                throw std::runtime_error("only root 1 takes now");
            else if (!root)
                store_root_setting(bricks::tet::RootSetting::Device);
            else if (m_is_root)
                store_root_setting(bricks::tet::RootSetting::Root);
            else if (load_root_setting() != bricks::tet::RootSetting::Root) {
                Node::clear_root_journal(find_partition("tet_root_journal"));
                store_root_setting(bricks::tet::RootSetting::Made);
            }
        } else if (name == "class") {
            std::string class_name;
            in >> class_name;

            // load_text reads at most 255 bytes back.
            if (class_name.size() > 255)
                throw std::runtime_error("class name over 255 bytes");

            store_text("linked", "");
            store_text("class", class_name);
        } else if (name == "marker") {
            // `marker <colour> <marking>` keeps the device's own colour and marking, by which setups may link it.
            marker_console::command(*m_node, in);
        } else if (name == "label") {
            // `label <colour> <marking>` labels each card the reader reads next; `label off` ends it.
            corrections_console::label(*m_node, in);
        } else if (name == "isolate") {
            reach.isolated = read_hex(in) != 0;
        } else if (name == "hear") {
            // Together with the radio callback, which reads this.
            std::lock_guard lock(reach_mutex);
            reach.allowed.clear();
            std::uint64_t mac;

            while ((mac = read_hex(in)) != 0)
                reach.allowed.insert(mac);
        } else if (name == "loss") {
            reach.loss_percent = static_cast<unsigned>(read_hex(in));
        } else if (name == "wipe") {
            bricks::tet::recovery::unwatch();
            erase_partitions({"tet_journal", "tet_root_journal", "tet_lib"});
            restart();
        } else if (name == "wipelib") {
            bricks::tet::recovery::unwatch();
            erase_partitions({"tet_lib"});
            restart();
        } else if (name == "peers") {
            for (const auto& [mac, peer] : m_node->replicator()._peers)
                printf("TET PEER %012llx %s root=%d %llu ms ago\n", mac, peer.device_type.c_str(), peer.is_root,
                       now_ms() - peer.heard_ms);

            result = m_node->replicator()._peers.size();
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
    Radio radio(transport, [](const Transport::Address& source) {
        std::lock_guard lock(reach_mutex);
        return reach.hears(to_u64(source.data()));
    });
    bricks::disnet::mesh::RadioLink link(radio, now_ms, {.queue = bricks::tet::firmware_radio_queue});
    std::array<bricks::disnet::mesh::Link*, 1> links{&link};
    // Each pass reads every frame heard since the last.
    // A gateway's mesh also sends from its alias, the identity of the root on the computer.
    const auto gateway = bricks::tet::gateway_mode::stored();
    const auto alias = gateway == bricks::tet::gateway_mode::Mode::Device ? bricks::disnet::mesh::StationId{}
                                                                          : bricks::tet::gateway_mode::alias(device_mac());
    Mesh mesh(bricks::tet::firmware_mesh(transport.my_address(), static_cast<std::uint16_t>(esp_random()), alias), links);

    if (gateway == bricks::tet::gateway_mode::Mode::Gateway)
        bricks::tet::gateway_mode::run_with_reach(
            mesh, link,
            bricks::tet::gateway_mode::Board<Reach>{reach, reach_mutex, device_mac(), device_type, now_ms,
                                                    [](char* buffer, int size) { return static_cast<int>(usb_serial_jtag_read_bytes(buffer, size, 0)); }, radio_dbm, restart});

    // A gateway that also plays: an ordinary device, beside the root's messages (devices/common/gateway_mode.hpp).
    std::optional<bricks::tet::gateway_mode::Play> play;

    if (gateway == bricks::tet::gateway_mode::Mode::Playing) {
        play.emplace(mesh, reach.isolated, device_mac(), device_type, [&link] {
            const auto heard = link.heard();
            return bricks::tet::AirHeard{.frames = heard.frames, .bytes = heard.bytes};
        });
        bricks::tet::gateway_mode::playing = &*play;
    }

    const auto setting = play ? bricks::tet::RootSetting::Device : load_root_setting();

    if (setting == bricks::tet::RootSetting::Made)
        store_root_setting(bricks::tet::RootSetting::Root);

    bricks::tet::RootRole role(setting, now_ms());
    Leds leds(leds_pin);
    // On the heap, off the 24 KiB main task; a loaded session (relay ring included) is a further heap allocation.
    const auto console_hardware = std::make_unique<ConsoleHardware>(leds);
    Console console(*console_hardware);
    Switches switches(*console_hardware);
    PartialWatch watch;
    bool booted = false;

    bricks::tet::recovery::watch();

    // A node for each role: becoming the root starts it again, as the root, without a restart.
    while (true) {
        const bool is_root = role.is_root();
        const auto owned = std::make_unique<Node>(*console_hardware, storage(is_root), device_mac(), device_type,
                                                  load_text("class"), bricks::disnet::mesh::payload_bytes, is_root,
                                                  random_u64);
        auto& node = *owned;

        node.send = [&](const bricks::disnet::mesh::SendOptions& options, std::span<const std::uint8_t> bytes) {
            // The root on the computer hears the device it plays over the line, cut too while isolated.
            if (play)
                play->own(options, bytes, now_ms());

            if (reach.isolated)
                return bricks::disnet::mesh::SendResult::Queued;

            ++stats.sent[bytes[0]];
            return mesh.send(options, bytes);
        };
        node.writable = [&](std::uint8_t priority) { return mesh.writable(priority); };
        node.air = [&] {
            const auto heard = link.heard();
            return bricks::tet::AirHeard{.frames = heard.frames, .bytes = heard.bytes};
        };
        node.on_failure = [](bricks::tet::Error error, std::uint64_t session, std::string_view problem) {
            failures().record(error, session, static_cast<std::uint32_t>(now_ms()), problem);
        };
        node.set_stored_class(load_text("linked"));
        node.set_marker(marker_console::load());
        node.on_link = [](const std::string& class_name) { store_text("linked", class_name); };
        node.on_blink = [&leds] {
            leds.start(now_ms());
            printf("TET BLINK\n");
            fflush(stdout);
        };

        console.attach(node, is_root);

        if (play)
            play->attach(node);

        leds.root(is_root);

        if (!std::exchange(booted, true))
            printf("TET READY %012llx root=%d reset=%d radio=%d\n", device_mac(), is_root,
                   static_cast<int>(esp_reset_reason()), radio_dbm());
        else
            printf("TET ROLE root=%d\n", is_root);

        fflush(stdout);

        for (bool again = false; !again;) {
            const auto began = esp_timer_get_time();
            bricks::tet::recovery::feed();

            try {
                mesh.poll(now_ms(), [&](const bricks::disnet::mesh::Received& message) {
                    ++stats.received;
                    // The signal strength comes only with a message heard straight from its sender.
                    node.receive(message);

                    if (play)
                        play->heard(message);
                });
                stats.overflowed = static_cast<unsigned>(link.overflow());

                if (play)
                    play->poll(now_ms());

                node.poll(now_ms());

                stats.longest_node_us = std::max(stats.longest_node_us, esp_timer_get_time() - began);
                console.poll();
                const auto ticking = esp_timer_get_time();
                node.tick(now_ms());
                stats.longest_tick_us = std::max(stats.longest_tick_us, esp_timer_get_time() - ticking);
                watch.poll(node);

                switches.poll(now_ms());
                const auto since = role.listening_since();
                const auto change = role.poll(now_ms(), now_ms(), since && node.heard_root(*since), !play && switches.both_held(),
                                              console.becoming_root());

                if (role.confirmed())
                    leds.confirm(now_ms());

                if (change == bricks::tet::RootRole::Change::Root) {
                    make_root();
                    again = true;
                } else if (change == bricks::tet::RootRole::Change::Device) {
                    store_root_setting(bricks::tet::RootSetting::Device);
                    printf("TET ROLE root=0\n");
                    fflush(stdout);
                }

                leds.poll(now_ms());
            } catch (...) {
                bricks::tet::recovery::failed(node, std::current_exception());
                vTaskDelay(pdMS_TO_TICKS(500));
            }

            stats.longest_loop_us = std::max(stats.longest_loop_us, esp_timer_get_time() - began);
            vTaskDelay(loop_period);
        }
    }
}

void recovery_command(const std::string& name) {
    try {
        if (name == "clearlegacy") {
            const bool root = load_root_setting() != bricks::tet::RootSetting::Device;
            Node::clear_legacy_session_control(storage(root), root);
            restart();
        } else if (name == "wipe") {
            erase_partitions({"tet_journal", "tet_root_journal", "tet_lib"});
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

/// Boot failed, for example on session-control storage of older firmware. Storage is never cleared on its own:
/// `clearlegacy` clears a device journal of older firmware and keeps the library, `wipe` erases everything.
[[noreturn]] void recover_boot(const std::string& reason) {
    bricks::tet::recovery::unwatch();
    std::string line;
    std::uint64_t next_report = 0;

    while (true) {
        if (now_ms() >= next_report) {
            printf("TET FAIL boot: %s\n", reason.c_str());
            fflush(stdout);
            next_report = now_ms() + 1000;
        }

        char buffer[64];
        const int count = usb_serial_jtag_read_bytes(buffer, sizeof(buffer), pdMS_TO_TICKS(100));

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
    usb_serial_jtag_driver_config_t usb = {.tx_buffer_size = 4096, .rx_buffer_size = 2048};
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&usb));
    bricks::tet::recovery::init_nvs();

    try {
        if (const auto last = failures().newest())
            print_failure("TET LASTFAIL", *last);

        run();
    } catch (const std::exception& error) {
        recover_boot(error.what());
    }
}
