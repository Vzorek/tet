#pragma once
// A board as the radio of a full root on a computer (`gateway 1`, kept in NVS; docs/full-root.md#on-a-computer): it runs no
// Node, keeps its mesh, and carries the root's messages over its serial console (bricks/tet/radio/gateway.hpp). Shared by
// every firmware, through `run_with_reach`; `run` takes any console, test aids and status fields. A gateway that also
// plays (`gateway 2`) runs the firmware's own loop with a `Play` beside its Node. Either sends the root's messages from
// the mesh's alias, the root's identity (`gateway::root_identity`).
#include "bricks/tet/format.hpp"
#include "bricks/tet/radio/gateway.hpp"
#include "bricks/tet/radio/firmware_mesh.hpp"
#include "bricks/tet/words.hpp"
#include "recovery.hpp"

#include "esp_heap_caps.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace bricks::tet::gateway_mode {

/// What `gateway` on the console asks: 0 an ordinary device, 1 a gateway, 2 a gateway that also plays.
enum class Mode : std::uint8_t { Device = 0, Gateway = 1, Playing = 2 };

/// The mode `gateway <n>` asks for. @throws std::runtime_error For another number.
inline Mode mode(std::uint64_t number) {
    if (number > 2)
        throw std::runtime_error("gateway 0, 1 or 2");

    return static_cast<Mode>(number);
}

/// The mesh's alias for a board in a gateway mode: the identity of the root on the computer.
inline disnet::mesh::StationId alias(std::uint64_t mac) {
    return gateway::station(gateway::root_identity(mac));
}

/// The board's mesh as the root on the computer sends: from the alias, and nothing while the board is isolated
/// (`isolate 1`), as the device's own sends do not.
template <class Mesh> struct Gated {
    Mesh& mesh;
    const bool& isolated;

    bool writable(std::uint8_t priority) const {
        return mesh.writable(priority);
    }

    disnet::mesh::SendResult send(const disnet::mesh::SendOptions& options, std::span<const std::uint8_t> bytes) {
        return isolated ? disnet::mesh::SendResult::Queued : mesh.send(options, bytes, Mesh::From::Alias);
    }

    template <class Handler> void poll(std::uint64_t now, Handler&& handler) {
        mesh.poll(now, std::forward<Handler>(handler));
    }
};

/// What a firmware lends the gateway.
template <class Network> struct Parts {
    Network& network;          ///< The mesh, as the board sends: `writable(priority)`, `send`, `poll`.
    std::uint64_t mac;
    const char* type;          ///< The device type, which the root on the computer takes as its own.
    std::function<std::uint64_t()> now_ms;
    std::function<AirHeard()> air;
    /// Reads what the console has, without waiting: the count, or 0.
    std::function<int(char* buffer, int size)> read;
    /// Its own commands (`gateway`, `restart`, test aids): the answer's result, or nothing for a command it has not.
    std::function<std::optional<std::uint64_t>(const std::string& line)> command;
    /// `status` fields of the firmware's own, after the gateway's.
    std::function<std::string()> status;
};

/// The gateway's loop, in place of the device's: mesh, console, queue, every `firmware_loop_ms`.
template <class Network> [[noreturn]] void run(Parts<Network> parts) {
    gateway::Board<Network> board(parts.network, [](std::string_view line) {
        std::printf("%.*s\n", static_cast<int>(line.size()), line.data());
    });
    std::string line;
    unsigned received = 0;

    const auto execute = [&] {
        const auto now = parts.now_ms();

        if (board.command(line, now, {.mac = parts.mac, .type = parts.type, .air = parts.air()}))
            return;

        const auto verb = line.substr(0, line.find(' '));

        if (verb.empty())
            return;

        if (verb == "status") {
            std::printf("TET STATUS mac=%012llx root=0 gateway=1 format=%u computer=%d received=%u free=%u dropped=%llu uptime=%llu "
                        "%s\n",
                        static_cast<unsigned long long>(parts.mac), static_cast<unsigned>(format_version),
                        board.computer(), received,
                        static_cast<unsigned>(board.free()), static_cast<unsigned long long>(board.dropped()),
                        static_cast<unsigned long long>(now), parts.status().c_str());
            return;
        }

        try {
            if (const auto result = parts.command(line))
                std::printf("TET OK %s %llx\n", verb.c_str(), static_cast<unsigned long long>(*result));
            else
                std::printf("TET ERROR %s: this board is the radio of a root on a computer (gateway 0 ends it)\n",
                            verb.c_str());
        } catch (const std::exception& error) {
            std::printf("TET ERROR %s: %s\n", verb.c_str(), error.what());
        }
    };

    recovery::watch();

    while (true) {
        recovery::feed();
        const auto now = parts.now_ms();
        parts.network.poll(now, [&](const disnet::mesh::Received& message) {
            ++received;
            board.heard(message, alias(parts.mac));
        });

        char buffer[256];
        int count;

        while ((count = parts.read(buffer, sizeof(buffer))) > 0) {
            for (int i = 0; i < count; ++i) {
                if (buffer[i] == '\n') {
                    execute();
                    line.clear();
                } else if (line.size() < gateway::line_bytes) {
                    line += buffer[i];
                }
            }
        }

        board.poll(parts.now_ms());
        std::fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(firmware_loop_ms));
    }
}

/// How the board is to boot: `gateway <n>`, kept in NVS under `tet`/`gateway`.
inline Mode stored() {
    nvs_handle_t nvs;
    std::uint8_t value = 0;

    if (nvs_open("tet", NVS_READONLY, &nvs) == ESP_OK) {
        nvs_get_u8(nvs, "gateway", &value);
        nvs_close(nvs);
    }

    return value <= 2 ? static_cast<Mode>(value) : Mode::Device;
}

inline void store(Mode mode) {
    nvs_handle_t nvs;
    ESP_ERROR_CHECK(nvs_open("tet", NVS_READWRITE, &nvs));
    ESP_ERROR_CHECK(nvs_set_u8(nvs, "gateway", static_cast<std::uint8_t>(mode)));
    ESP_ERROR_CHECK(nvs_commit(nvs));
    nvs_close(nvs);
}

/// What a firmware whose radio's test aids are a `Reach` (`isolated`, `allowed`, `loss_percent`, `text()`) lends the
/// gateway, for `run_with_reach`.
template <class Reach> struct Board {
    Reach& reach;
    std::mutex& reach_mutex;
    std::uint64_t mac;
    const char* type;
    std::uint64_t (*now_ms)();
    /// Reads what the console has, without waiting.
    int (*read)(char* buffer, int size);
    int (*radio_dbm)();
    void (*restart)();
};

/// The gateway of such a firmware, in place of its Node: `gateway`, `restart`, `isolate`, `hear` and `loss` as on its
/// console, and its radio, test aids, heap and reset in `status`.
template <class Mesh, class Link, class Reach> [[noreturn]] void run_with_reach(Mesh& mesh, const Link& link, Board<Reach> board) {
    using Network = Gated<Mesh>;
    Network network{mesh, board.reach.isolated};
    std::printf("TET READY %012llx root=0 gateway=1 reset=%d radio=%d\n", static_cast<unsigned long long>(board.mac),
                static_cast<int>(esp_reset_reason()), board.radio_dbm());
    std::fflush(stdout);
    run<Network>({
        .network = network,
        .mac = board.mac,
        .type = board.type,
        .now_ms = board.now_ms,
        .air =
            [&link] {
                const auto heard = link.heard();
                return AirHeard{.frames = heard.frames, .bytes = heard.bytes};
            },
        .read = board.read,
        .command = [board](const std::string& line) -> std::optional<std::uint64_t> {
            Words in(line);
            std::string name, word;
            in >> name;
            const auto hex = [&in, &word] { return in >> word ? std::strtoull(word.c_str(), nullptr, 16) : 0ull; };

            if (name == "gateway") {
                store(mode(hex()));
                std::printf("TET OK gateway 0\n");
                board.restart();
            }

            if (name == "restart")
                board.restart();

            if (name == "isolate") {
                board.reach.isolated = hex() != 0;
                return 0;
            }

            if (name == "hear") {
                std::lock_guard lock(board.reach_mutex);
                board.reach.allowed.clear();

                for (std::uint64_t mac; (mac = hex()) != 0;)
                    board.reach.allowed.insert(mac);

                return 0;
            }

            if (name == "loss") {
                board.reach.loss_percent = static_cast<unsigned>(hex());
                return 0;
            }

            return std::nullopt;
        },
        .status =
            [board] {
                return "radio=" + std::to_string(board.radio_dbm()) + " hear=" + board.reach.text() +
                       " loss=" + std::to_string(board.reach.loss_percent) +
                       " heap=" + std::to_string(esp_get_free_heap_size()) +
                       " reset=" + std::to_string(static_cast<int>(esp_reset_reason()));
            },
    });
}

/**
 * @brief A gateway that also plays (`gateway 2`): beside the firmware's own Node, the root's messages from the computer go
 * to the mesh from its alias and to the Node over the line, and the Node's own go to the root too.
 *
 * The firmware's loop hands it every console line first (`command`), every message its mesh delivers (`heard`), every
 * message its Node sends (`own`), and polls it each pass (`poll`); `attach` names the Node, again after it is made anew.
 * `root` is refused: the board's Node is an ordinary device, the root is on the computer.
 */
class Play {
  public:
    /// The root's side of the board's mesh: `Gated`, behind functions so that the console need not know the mesh's type.
    struct Side {
        std::function<bool(std::uint8_t)> writable;
        std::function<disnet::mesh::SendResult(const disnet::mesh::SendOptions&, std::span<const std::uint8_t>)> send;
    };

    struct Network {
        Side& side;

        bool writable(std::uint8_t priority) const {
            return side.writable(priority);
        }

        disnet::mesh::SendResult send(const disnet::mesh::SendOptions& options, std::span<const std::uint8_t> bytes) {
            return side.send(options, bytes);
        }
    };

    template <class Mesh>
    Play(Mesh& mesh, const bool& isolated, std::uint64_t mac, const char* type, std::function<AirHeard()> air)
        : m_side{.writable = [&mesh](std::uint8_t priority) { return mesh.writable(priority); },
                 .send =
                     [&mesh, &isolated](const disnet::mesh::SendOptions& options, std::span<const std::uint8_t> bytes) {
                         return Gated<Mesh>{mesh, isolated}.send(options, bytes);
                     }},
          m_network{m_side}, m_board(m_network,
                                     [](std::string_view line) {
                                         std::printf("%.*s\n", static_cast<int>(line.size()), line.data());
                                     }),
          m_mac(mac), m_type(type), m_air(std::move(air)), m_isolated(isolated) {}

    Play(const Play&) = delete;
    Play& operator=(const Play&) = delete;

    /// The Node the board plays as: it hears the root over the line.
    template <class Node> void attach(Node& node) {
        m_board.play(
            m_mac, gateway::root_identity(m_mac),
            [&node](const disnet::mesh::Received& message) { node.receive(message); },
            [this] { return m_isolated; });
    }

    /// A console line: true if it was the gateway's (`tx`, `hb`) or a refused `root`, answered here.
    bool command(const std::string& line, std::uint64_t now) {
        if (m_board.command(line, now, {.mac = m_mac, .type = m_type, .air = m_air()}))
            return true;

        if (line.substr(0, line.find(' ')) != "root")
            return false;

        std::printf("TET ERROR root: this board plays beside a root on a computer (gateway 0 ends it)\n");
        return true;
    }

    void heard(const disnet::mesh::Received& message) {
        m_board.heard(message, alias(m_mac));
    }

    void own(const disnet::mesh::SendOptions& options, std::span<const std::uint8_t> bytes, std::uint64_t now) {
        m_board.own(options, bytes, now);
    }

    void poll(std::uint64_t now) {
        m_board.poll(now);
    }

    /// `status` fields of the gateway's, after the device's own.
    std::string status() const {
        return "gateway=2 computer=" + std::to_string(m_board.computer()) + " free=" + std::to_string(m_board.free()) +
               " dropped=" + std::to_string(m_board.dropped());
    }

  private:
    Side m_side;
    Network m_network;
    gateway::Board<Network> m_board;
    std::uint64_t m_mac;
    const char* m_type;
    std::function<AirHeard()> m_air;
    const bool& m_isolated; ///< `isolate 1`: the line to the root is cut too.
};

/// The board's Play while it is a gateway that plays, for its console: null otherwise.
inline Play* playing = nullptr;

/// `status` fields of a gateway that plays, each followed by a space; empty otherwise.
inline std::string status_field() {
    return playing ? playing->status() + " " : "";
}

} // namespace bricks::tet::gateway_mode
