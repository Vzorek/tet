#pragma once
// A full root on a computer, such as the admin service on a laptop or phone, with a board at its USB as its radio
// (docs/full-root.md#on-a-computer). Build it with computer/flash on the include path, before bricks' chronicler/host_flash.

#include "bricks/tet/journal_sizes.hpp"
#include "bricks/tet/node.hpp"
#include "bricks/tet/radio/gateway.hpp"
#include "bricks/tet/render_api.hpp"
#include "root_console.hpp"

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

namespace bricks::tet::computer {

/**
 * @brief A partition kept in a file of its size: read whole when opened, and every write and erase written through
 * (computer/flash/esp_partition.h). `flush` makes what was written durable.
 */
class FilePartition {
  public:
    /// Opens the file at `path`, or makes one of `size` erased bytes. @throws std::runtime_error If it has another size.
    FilePartition(const std::filesystem::path& path, std::size_t size) : m_partition(size) {
        const bool existed = std::filesystem::exists(path);

        if (existed && std::filesystem::file_size(path) != size)
            throw std::runtime_error(path.string() + " has another size than a partition of " + std::to_string(size) +
                                     " bytes");

        m_partition.file = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);

        if (m_partition.file < 0)
            throw std::runtime_error("cannot open " + path.string());

        if (existed) {
            for (std::size_t done = 0; done < size;) {
                const auto n = ::pread(m_partition.file, m_partition.bytes.data() + done, size - done,
                                       static_cast<off_t>(done));
                if (n <= 0)
                    throw std::runtime_error("cannot read " + path.string());

                done += static_cast<std::size_t>(n);
            }
        } else if (esp_partition_erase_range(&m_partition, 0, size) != ESP_OK) {
            throw std::runtime_error("cannot write " + path.string());
        }

        flush();
    }

    ~FilePartition() {
        ::close(m_partition.file);
    }

    FilePartition(const FilePartition&) = delete;
    FilePartition& operator=(const FilePartition&) = delete;

    esp_partition_t* get() {
        return &m_partition;
    }

    /// What was written since the last flush reaches the disk.
    void flush() {
        if (!m_partition.dirty)
            return;

        ::fdatasync(m_partition.file);
        m_partition.dirty = false;
    }

  private:
    esp_partition_t m_partition;
};

/// A computer's hardware: no events of its own and no screen; the console's `state` shows the root's state.
class ComputerHardware {
  public:
    using Events = utility::type_list::type<>;

    template <typename Event> void on(std::function<void(const Event&)>) {}

    /// The generic render API, whose text goes nowhere.
    void bind(RenderApi& api) {
        api.method("text", [](std::string) {});
    }

    void reset() {}

    void error(std::optional<Error>) {}

    std::optional<GuestType> guest() const {
        return std::nullopt;
    }

    std::optional<std::int32_t> reading(std::string_view) const {
        return std::nullopt;
    }

    std::uint32_t physical_version() const {
        return 0;
    }
};

/**
 * @brief The full root, run on a computer, with a board's radio (`gateway::Computer`).
 *
 * The root takes its identity from the first board that is its radio: the board's MAC with the locally administered
 * bit flipped (`gateway::root_identity`), and its device type, kept in the folder's `root` file, beside the journal
 * (`journal`) and the library (the folder `library`). It refuses any other board later, as devices know their root by
 * its MAC. Until a board was its radio once, there is no root. The board keeps its own MAC for the device it plays, when
 * it plays too (`Config::plays`).
 *
 * A board that answers the gateway's heartbeat as an ordinary device is asked its `status`, for its MAC. The root's
 * `status` then says `root=0`, with the identity the root would have while there is no root yet, as an ordinary board at
 * the USB does: the organizer is asked, as for a board, whether to make it the root. `root 1 now` agrees: the board is
 * told to become a gateway (`gateway 1`, or `gateway 2` to play too), which restarts it, and `status` says `root=1` from
 * then on. A gateway in the other mode is told the mode this root wants.
 *
 * The root runs whether its radio is there or not, as a board's root does out of everyone's reach: it says nothing and
 * hears nothing while unplugged. Its console (`answer`) is a board root's, with `computer=1` and `link=up|down` in
 * `status`.
 */
class ComputerRoot {
  public:
    using Node = tet::Node<ComputerHardware>;

    struct Config {
        std::filesystem::path directory;
        /// The journal, a multiple of 4096.
        std::size_t journal_bytes = journal_sizes::computer;
        /// The library's files, counted in blocks of 4096 as on a board.
        std::size_t library_bytes = 2 * 1024 * 1024;
        /// The class the root declares, as `class` on a board's console; empty: none.
        std::string class_name;
        std::function<std::uint64_t()> random;
        /// The board also plays as an ordinary device (`gateway 2`), not only carries the root's messages (`gateway 1`).
        bool plays = false;
    };

    /// `write` sends a line to the board's port, as `gateway::Computer::Write`.
    ComputerRoot(Config config, gateway::Computer::Write write)
        : m_config(std::move(config)), m_write(std::move(write)),
          m_gateway([this](std::string_view line) { return m_write(line); }),
          m_console([this](auto run) { run(*m_node, m_now); }) {
        if (!m_config.random)
            m_config.random = [engine = std::make_shared<std::mt19937_64>(std::random_device{}())] { return (*engine)(); };

        std::filesystem::create_directories(m_config.directory);
        m_journal = std::make_unique<FilePartition>(m_config.directory / "journal", m_config.journal_bytes);
        std::filesystem::create_directories(m_config.directory / "library");
        m_library = std::make_unique<DirectoryFileStore>((m_config.directory / "library").string(), m_config.library_bytes);

        if (std::ifstream in(m_config.directory / "root"); in) {
            std::string mac, type;

            if (in >> mac >> type)
                make(std::stoull(mac, nullptr, 16), type);
        }

        m_gateway.deliver = [this](const gateway::Heard& heard, std::uint64_t now) {
            if (m_node)
                m_node->receive(heard.received(now));
        };
        m_gateway.accept = [this](const gateway::Computer::Heartbeat& board) {
            m_making = false;
            m_ordinary = false;
            m_ordinary_mac.reset();

            const auto identity = gateway::root_identity(board.mac);

            if (!m_node) {
                std::ofstream(m_config.directory / "root") << detail::hex_number(identity, 12) << ' ' << board.type
                                                           << '\n';
                make(identity, board.type);
            }

            m_other_board = identity != m_mac ? std::optional(board.mac) : std::nullopt;

            // This root's board in the other mode: told the mode wanted, which restarts it; asked again after 10 s.
            if (!m_other_board && board.plays != m_config.plays && (!m_moded || m_now >= *m_moded + 10'000)) {
                m_moded = m_now;
                m_write(mode());
            }

            return !m_other_board;
        };
        m_gateway.other = [this](std::string_view line, std::uint64_t now) {
            // An ordinary device does not know `hb`. Asked to become a gateway, it is asked again after 10 s.
            if (line.starts_with("TET ERROR hb:")) {
                m_ordinary = true;

                if (m_making && now >= m_made + 10'000) {
                    m_made = now;
                    m_write(mode());
                } else if (!m_making && !m_ordinary_mac && (!m_status_asked || now >= *m_status_asked + 10'000)) {
                    m_status_asked = now;
                    m_write("status");
                }
            }

            // The ordinary board's status: its MAC, for the organizer's question.
            if (line.starts_with("TET STATUS mac=") && m_ordinary && line.size() >= 27)
                try {
                    if (const auto mac = detail::read_hex_number(std::string(line.substr(15, 12))))
                        m_ordinary_mac = mac;
                } catch (const std::exception&) {
                }
        };
    }

    /// Bytes from the board's port.
    void feed(std::string_view bytes, std::uint64_t now) {
        m_now = std::max(m_now, now);
        m_gateway.feed(bytes, m_now);
    }

    /// The board's port closed: the root goes on without its radio.
    void lost() {
        m_gateway.lost();
        m_ordinary = false;
        m_ordinary_mac.reset();
        m_status_asked.reset();
    }

    /// Whether the board at the USB is an ordinary device that the organizer has not yet agreed to make the radio.
    bool asking() const {
        return m_ordinary && !m_making;
    }

    /// Each pass, as a board's loop: the gateway, the root, its render tick; then what was written reaches the disk.
    void poll(std::uint64_t now) {
        m_now = std::max(m_now, now);
        m_gateway.poll(m_now);

        if (m_node) {
            m_node->poll(m_now);
            m_node->tick(m_now);
        }

        m_journal->flush();
    }

    /// A console line's answer: lines a command prints before its answer come first, one a line.
    std::string answer(const std::string& line, std::uint64_t now) {
        m_now = std::max(m_now, now);
        const auto verb = line.substr(0, line.find(' '));

        if (verb == "root" && line != "root 1" && line != "root 1 now")
            return "TET ERROR root: not on a root on a computer";

        // The organizer agreed: the ordinary board at the USB becomes the radio.
        if (verb == "root" && m_ordinary && !m_making && (m_node || m_ordinary_mac)) {
            m_making = true;
            m_made = m_now;
            m_write(mode());
            return "TET ROLE root=1\nTET OK root 1";
        }

        if (verb == "root" && (m_node || m_making))
            return "TET OK root 1";

        if (!m_node && verb == "status" && m_ordinary_mac)
            return board_status();

        if (!m_node)
            return "TET ERROR " + verb + ": no board has been this root's radio yet";

        if (verb == "status" && asking()) {
            auto out = m_console.answer(*m_node, m_mac, m_now, line);
            const auto at = out.find(" root=1 ");

            if (at != std::string::npos)
                out.replace(at, 8, " root=0 ");

            return out;
        }

        try {
            if (verb == "in") {
                const auto before = m_node->_events;
                m_node->input(line.substr(std::min(line.size(), verb.size() + 1)), m_now);
                return "TET OK in " + detail::hex_number(m_node->_events - before);
            }

            if (verb == "peers") {
                std::string out;

                for (const auto& [mac, peer] : m_node->replicator()._peers)
                    out += "TET PEER " + detail::hex_number(mac, 12) + " " + peer.device_type +
                           " root=" + (peer.is_root ? "1" : "0") + " " + std::to_string(m_now - peer.heard_ms) +
                           " ms ago\n";

                return out + "TET OK peers " + detail::hex_number(m_node->replicator()._peers.size());
            }

            if (verb == "class" || verb == "wipe" || verb == "wipelib" || verb == "restart" ||
                verb == "isolate" || verb == "hear" || verb == "loss" || verb == "set" || verb == "label")
                return "TET ERROR " + verb + ": not on a root on a computer";
        } catch (const std::exception& error) {
            return "TET ERROR " + verb + ": " + error.what();
        }

        return m_console.answer(*m_node, m_mac, m_now, line);
    }

    /// The root, once a board was its radio.
    Node* node() {
        return m_node.get();
    }

    /// Whether the radio is there.
    bool linked() const {
        return m_gateway.up();
    }

    const gateway::Computer& radio() const {
        return m_gateway;
    }

  private:
    Config m_config;
    gateway::Computer::Write m_write;
    gateway::Computer m_gateway;
    RootConsole<Node> m_console;
    std::unique_ptr<FilePartition> m_journal;
    std::unique_ptr<DirectoryFileStore> m_library;
    ComputerHardware m_hardware;
    std::unique_ptr<Node> m_node;
    std::uint64_t m_mac = 0;
    std::uint64_t m_now = 0;
    std::optional<std::uint64_t> m_other_board;
    bool m_making = false;
    std::uint64_t m_made = 0;
    bool m_ordinary = false; ///< The board at the USB answered as an ordinary device.
    std::optional<std::uint64_t> m_ordinary_mac, m_status_asked, m_moded;

    /// What the board is told to become: a gateway, or one that also plays.
    const char* mode() const {
        return m_config.plays ? "gateway 2" : "gateway 1";
    }

    /// Before the first radio: an ordinary board's status, as the root it would become, with no session.
    std::string board_status() const {
        return "TET STATUS mac=" + detail::hex_number(gateway::root_identity(*m_ordinary_mac), 12) +
               " root=" + (m_making ? "1" : "0") +
               " format=" + std::to_string(format_version) + " seq=0 session=00000000 setup=0000 game=0000000000000000 running=0 started=0 provisioning=0 error=none"
               " capability=full computer=1 link=down plays=" + (m_config.plays ? "1" : "0") + " problem=\"\" warning=\"" +
               (m_making ? "The board becomes the root's radio." : "") + "\"";
    }

    void make(std::uint64_t mac, const std::string& type) {
        m_mac = mac;
        m_node = std::make_unique<Node>(m_hardware,
                                        Node::Storage{.journal = m_journal->get(), .library = m_library.get()},
                                        mac, type, m_config.class_name, disnet::mesh::payload_bytes, true, m_config.random,
                                        RootType::Full);
        m_node->send = [this](const disnet::mesh::SendOptions& options, std::span<const std::uint8_t> bytes) {
            return m_gateway.send(options, bytes);
        };
        m_node->writable = [this](std::uint8_t priority) { return m_gateway.writable(priority); };
        m_node->air = [this] { return m_gateway.air(); };
        m_node->on_failure = [this](Error error, std::uint64_t session, std::string_view problem) {
            std::ofstream(m_config.directory / "failures", std::ios::app)
                << tet::name(error) << " session=" << detail::hex_number(session) << " " << problem << '\n';
        };
        m_console.status_fields = [this] {
            std::string out = std::string("computer=1 link=") + (m_gateway.up() ? "up" : "down") +
                              " plays=" + (m_gateway.board() && m_gateway.board()->plays ? "1" : "0");

            if (m_other_board)
                out += " other=" + detail::hex_number(*m_other_board, 12);

            return out;
        };
        m_console.status_warning = [this]() -> std::string {
            if (m_other_board)
                return "Another board is at the USB: this root's radio is " +
                       detail::hex_number(gateway::root_identity(m_mac), 12) + ".";

            return m_gateway.up() ? "" : "The root's radio is unplugged.";
        };
    }
};

} // namespace bricks::tet::computer
