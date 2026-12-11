#include "bricks/admin/root.hpp"
#include <bricks/tet/objects.hpp>
#include <bricks/tet/sha256.hpp>
#include <cctype>
#include <charconv>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

namespace bricks::admin {
namespace {
using Fields = std::map<std::string, std::string>;
std::string quote(std::string_view s) {
    std::string out = "\"";
    constexpr char hex[] = "0123456789abcdef";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (c < 32) {
            out += "\\u00";
            out += hex[c >> 4];
            out += hex[c & 15];
        } else
            out += c;
    }

    return out + '"';
}

std::uint64_t number(std::string_view text, int base) {
    std::uint64_t value = 0;
    auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, base);
    if (text.empty() || error != std::errc{} || end != text.data() + text.size())
        throw std::invalid_argument("Invalid numeric field");

    return value;
}

std::string hex(std::uint64_t value, unsigned width = 16) {
    std::ostringstream out;
    out << std::hex << std::setfill('0') << std::setw(width) << value;
    return out.str();
}

std::string package_json(const tet::PackageIndex& index, std::span<const std::uint8_t> bytes) {
    std::string out = "{\"id\":" + quote(hex(tet::object_id(bytes))) + ",\"name\":" + quote(index.name) +
                      ",\"revision\":" + std::to_string(index.revision) + ",\"size\":" + std::to_string(bytes.size()) +
                      ",\"root\":" + quote(index.required_root == tet::RootType::Full ? "full" : "partial") +
                      ",\"pausable\":" + (index.allow_pause ? "true" : "false") + ",\"classes\":[";
    for (std::size_t i = 0; i < index.classes.size(); ++i) {
        if (i)
            out += ',';

        const auto& type = index.classes[i];
        out += "{\"name\":" + quote(type.name) + ",\"guest\":" + (type.guest ? "true" : "false") + ",\"adapters\":[";
        bool first = true;
        for (const auto& adapter : index.adapters)
            if (adapter.class_index == i) {
                if (!first)
                    out += ',';

                first = false;
                out += quote(adapter.device_type);
            }

        out += "]}";
    }

    return out + "]}";
}

Fields parse(std::string_view form) {
    if (form.size() > root_request_limit)
        throw std::invalid_argument("Command too large");

    Fields fields;
    while (!form.empty()) {
        auto end = form.find('&');
        auto pair = form.substr(0, end);
        auto eq = pair.find('=');
        // This API accepts only identifiers and hex/decimal values: no escaping needed.
        if (eq == std::string_view::npos || !fields.emplace(pair.substr(0, eq), pair.substr(eq + 1)).second)
            throw std::invalid_argument("Invalid or duplicate field");

        if (end == std::string_view::npos)
            break;

        form.remove_prefix(end + 1);
    }

    return fields;
}

struct Status {
    std::string mac, session, run, seq, running, error;
    std::string json() const {
        return "{\"mac\":" + quote(mac) + ",\"session\":" + quote(session) + ",\"run\":" + quote(run) +
               ",\"seq\":" + quote(seq) + ",\"running\":" + quote(running) + ",\"error\":" + quote(error) + "}";
    }
};
Status status(RootConsole& console) {
    auto line = console.exchange("status");
    if (!line.starts_with("TET STATUS "))
        throw std::runtime_error("Missing root status");

    Fields fields;
    std::istringstream in(line.substr(11));
    std::string field;
    while (in >> field) {
        auto eq = field.find('=');
        if (eq != std::string::npos)
            fields.emplace(field.substr(0, eq), field.substr(eq + 1));
    }

    if (fields["root"] != "1")
        throw std::runtime_error("Connected station is not a TET root");

    Status s{hex(number(fields.at("mac"), 16), 12),
             hex(number(fields.at("session"), 16)),
             hex(number(fields.at("run"), 16)),
             std::to_string(number(fields.at("seq"), 10)),
             fields.at("running"),
             fields.at("error")};
    if (s.mac.size() != 12 || s.mac == "000000000000" || (s.running != "0" && s.running != "1"))
        throw std::runtime_error("Invalid root status");

    return s;
}

/// The root's refusal (`TET ERROR VERB: REASON`): the exchange stayed in order, so it blocks nothing.
struct Refused : std::runtime_error {
    using std::runtime_error::runtime_error;
};

/// @throws Refused If `reply` is the root's refusal of the command, else std::runtime_error.
[[noreturn]] void refuse(const std::string& reply, std::string_view verb) {
    if (reply.starts_with("TET ERROR " + std::string(verb) + ":"))
        throw Refused(reply);

    throw std::runtime_error(reply);
}

std::uint64_t command(RootConsole& console, const std::string& line) {
    auto response = console.exchange(line);
    const auto verb = line.substr(0, line.find(' '));
    const auto prefix = "TET OK " + verb + " ";
    if (!response.starts_with(prefix))
        refuse(response, verb);

    return number(std::string_view(response).substr(prefix.size()), 16);
}

std::vector<std::uint8_t> read_object(RootConsole& console, std::uint64_t id) {
    std::vector<std::uint8_t> bytes;
    std::uint64_t total = 0;
    do {
        auto line = console.exchange("read " + hex(id) + " " + hex(bytes.size()) + " 100");
        if (!line.starts_with("TET OK read "))
            refuse(line, "read");

        std::istringstream in(line.substr(12));
        std::string size, data, extra;
        if (!(in >> size >> data) || in >> extra)
            throw std::runtime_error("Malformed object reply");

        const auto size_n = number(size, 16);
        if (!size_n || size_n > package_size_limit || (!bytes.empty() && total != size_n))
            throw std::runtime_error("Invalid object size");

        total = size_n;
        if (data.size() != 2 * std::min<std::uint64_t>(256, total - bytes.size()))
            throw std::runtime_error("Truncated object range");

        for (std::size_t i = 0; i < data.size(); i += 2)
            bytes.push_back(number(std::string_view(data).substr(i, 2), 16));
    } while (bytes.size() < total);
    if (tet::object_id(bytes) != id)
        throw std::runtime_error("Object content hash mismatch");

    return bytes;
}

std::string runtime_session(RootConsole& console, const Status& observed) {
    if (observed.session == "0000000000000000")
        throw std::runtime_error("No session loaded");

    const auto bytes = read_object(console, number(observed.session, 16));
    const auto session = tet::decode_session(bytes);
    std::string artifact;
    for (auto byte : bytes)
        artifact += hex(byte, 2);

    if (hex(session.root, 12) != observed.mac)
        throw std::runtime_error("Session belongs to another root");

    return "{\"id\":" + quote(observed.session) + ",\"root\":" + quote(observed.mac) +
           ",\"setup\":" + quote(hex(session.setup)) + ",\"game\":" + quote(hex(session.game)) +
           ",\"run\":" + quote(observed.run) + ",\"artifact\":" + quote(artifact) + "}";
}

std::string catalog(RootConsole& console) {
    std::string version = "-";
    struct Game {
        tet::PackageIndex index;
        std::uint64_t id;
        std::string json;
    };
    std::vector<Game> games;
    for (unsigned i = 0;; ++i) {
        auto line = console.exchange("games " + hex(i) + " " + version);
        if (!line.starts_with("TET OK games "))
            refuse(line, "games");

        std::istringstream in(line.substr(13));
        std::string current, id, size, extra;
        if (!(in >> current >> id >> size) || in >> extra)
            throw std::runtime_error("Malformed catalog reply");

        number(current, 16);
        if (version != "-" && version != current)
            throw Refused("Library changed during catalog read");

        version = current;
        const auto object = number(id, 16);
        if (!object) {
            if (number(size, 16) != 0)
                throw std::runtime_error("Invalid catalog terminator");

            break;
        }

        if (i == 64)
            throw std::runtime_error("Catalog exceeds 64 games");

        auto bytes = read_object(console, object);
        if (bytes.size() != number(size, 16))
            throw std::runtime_error("Catalog object size mismatch");

        auto index = tet::decode_package_index(bytes);
        games.push_back({index, object, package_json(index, bytes)});
    }

    std::string out = "[";
    for (std::size_t i = 0; i < games.size(); ++i) {
        const auto& g = games[i];
        bool selected = true;
        for (const auto& other : games)
            if (other.index.name == g.index.name &&
                std::pair(other.index.revision, other.id) > std::pair(g.index.revision, g.id))
                selected = false;

        if (i)
            out += ',';

        out += g.json.substr(0, g.json.size() - 1) + ",\"selected\":" + (selected ? "true" : "false") + "}";
    }

    return out + "]";
}

/// The words after `TET OK VERB` of a read-only live query. @throws Refused If the root answered `TET ERROR VERB`.
std::vector<std::string> live_query(RootConsole& console, const std::string& line) {
    const auto verb = line.substr(0, line.find(' '));
    const auto reply = console.exchange(line);
    if (reply.starts_with("TET ERROR " + verb + ":"))
        throw Refused(reply.substr(10));

    if (!reply.starts_with("TET OK " + verb + " "))
        throw std::runtime_error("Unexpected reply to " + verb);

    std::istringstream in(reply.substr(8 + verb.size()));
    std::vector<std::string> words;
    for (std::string word; in >> word;)
        words.push_back(word);

    return words;
}

/// `items` split at `separator`; none for `-`.
std::vector<std::string> split(const std::string& items, char separator) {
    std::vector<std::string> out;
    if (items == "-")
        return out;

    std::size_t start = 0;
    for (auto end = items.find(separator); ; end = items.find(separator, start)) {
        out.push_back(items.substr(start, end - start));
        if (end == std::string::npos)
            break;

        start = end + 1;
    }

    return out;
}

std::string decimal(std::string_view hex_value) {
    return std::to_string(number(hex_value, 16));
}

/**
 * The live view of a full root's run (docs/live-view.md): every device with its values (`device`), the descriptions of
 * the classes they play (`fields`), and the encounters after `since` (`encounters`). At most 1 + 128 devices.
 */
std::string live(RootConsole& root, std::uint64_t since, std::chrono::milliseconds budget) {
    constexpr std::size_t max_devices = 129;
    // One request holds the single-threaded host: past its budget it stops between two exchanges, which leaves the
    // console in order, so it refuses rather than blocks. An exchange already sent still has its own deadline.
    const auto deadline = std::chrono::steady_clock::now() + budget;
    struct Budgeted : RootConsole {
        RootConsole& console;
        std::chrono::steady_clock::time_point deadline;
        Budgeted(RootConsole& console, std::chrono::steady_clock::time_point deadline)
            : console(console), deadline(deadline) {}
        std::string exchange(std::string_view command) override {
            if (std::chrono::steady_clock::now() > deadline)
                throw Refused("the root answered too slowly to read the live view in time; refresh");

            return console.exchange(command);
        }
    } console(root, deadline);
    std::string devices = "[";
    std::set<std::uint64_t> classes;
    for (std::size_t i = 0;; ++i) {
        const auto words = live_query(console, "device " + hex(i, 1));
        if (words.empty())
            throw std::runtime_error("Malformed device reply");

        const auto count = number(words[0], 16);
        if (count > max_devices)
            throw Refused("the live view shows at most 129 devices");

        if (i >= count) {
            if (words.size() != 2 || words[1] != "0")
                throw std::runtime_error("Malformed device list end");

            break;
        }

        if (words.size() != 8 || (words[3] != "root" && words[3] != "member" && words[3] != "guest") ||
            (words[6] != "0" && words[6] != "1"))
            throw std::runtime_error("Malformed device reply");

        const auto type = number(words[2], 16);
        classes.insert(type);
        std::string values = "[";
        const auto items = split(words[7], ',');
        for (std::size_t v = 0; v < items.size(); ++v)
            values += (v ? "," : "") + quote(decimal(items[v]));

        devices += (i ? "," : "") + std::string("{\"id\":") + quote(hex(number(words[1], 16), 12)) +
                   ",\"class\":" + std::to_string(type) + ",\"kind\":" + quote(words[3]) +
                   ",\"admitted\":" + std::to_string(number(words[4], 16)) +
                   ",\"heard\":" + (words[5] == "-" ? "null" : std::to_string(number(words[5], 16))) +
                   ",\"broken\":" + (words[6] == "1" ? "true" : "false") + ",\"values\":" + values +
                   "]}";
    }

    std::string described = "{";
    constexpr const char* scopes[] = {"", "local", "neighborhood", "global", "environment"};
    for (const auto type : classes) {
        const auto words = live_query(console, "fields " + hex(type, 1));
        if (words.size() != 4 || number(words[0], 16) != type)
            throw std::runtime_error("Malformed fields reply");

        const auto field_count = number(words[1], 16);
        const auto items = split(words[3], ',');
        if (items.size() != field_count + number(words[2], 16))
            throw std::runtime_error("Malformed fields reply");

        std::string fields = "[", components = "[";
        for (std::size_t i = 0; i < items.size(); ++i) {
            const auto parts = split(items[i], '.');
            if (i < field_count) {
                const auto scope = parts.size() == 4 ? number(parts[1], 16) : 0;
                if (scope < 1 || scope > 4)
                    throw std::runtime_error("Malformed field description");

                fields += (i ? "," : "") + std::string("{\"code\":") + std::to_string(number(parts[0], 16)) +
                          ",\"scope\":" + quote(scopes[scope]) + ",\"min\":" + std::to_string(number(parts[2], 16)) +
                          ",\"max\":" + std::to_string(number(parts[3], 16)) + "}";
            } else {
                if (parts.size() != 3)
                    throw std::runtime_error("Malformed component description");

                components += (i > field_count ? "," : "") + std::string("{\"code\":") +
                              std::to_string(number(parts[0], 16)) + ",\"kind\":" +
                              std::to_string(number(parts[1], 16)) + ",\"slot\":" +
                              std::to_string(number(parts[2], 16)) + "}";
            }
        }

        described += (described.size() > 1 ? "," : "") + quote(std::to_string(type)) + ":{\"fields\":" + fields +
                     "],\"components\":" + components + "]}";
    }

    std::string encounters = "[";
    std::uint64_t newest = 0, oldest = 0;
    for (auto cursor = since;;) {
        const auto words = live_query(console, "encounters " + hex(cursor, 1));
        if (words.size() != 3)
            throw std::runtime_error("Malformed encounters reply");

        newest = number(words[0], 16);
        oldest = number(words[1], 16);
        const auto items = split(words[2], ',');
        for (const auto& item : items) {
            const auto parts = split(item, '.');
            if (parts.size() != 5 || parts[3].size() != 1 || std::string_view("elv").find(parts[3][0]) == std::string::npos)
                throw std::runtime_error("Malformed encounter");

            const auto at = number(parts[0], 16);
            if (at <= cursor)
                throw std::runtime_error("Encounters out of order");

            cursor = at;
            constexpr const char* kinds[] = {"enter", "leave", "visit"};
            encounters += (encounters.size() > 1 ? "," : "") + std::string("{\"number\":") + std::to_string(at) +
                          ",\"device\":" + quote(hex(number(parts[1], 16), 12)) +
                          ",\"neighbor\":" + quote(hex(number(parts[2], 16), 12)) +
                          ",\"kind\":" + quote(kinds[std::string_view("elv").find(parts[3][0])]) +
                          ",\"made\":" + std::to_string(number(parts[4], 16)) + "}";
        }

        // A root restarted since `since` numbers from 1 again: read from its oldest.
        if (newest < cursor)
            throw Refused("the root's encounter log restarted; read again from 0");

        if (items.empty() || cursor >= newest)
            break;
    }

    return "\"devices\":" + devices + "],\"classes\":" + described + "},\"encounters\":{\"newest\":" +
           std::to_string(newest) + ",\"oldest\":" + std::to_string(oldest) + ",\"since\":" + std::to_string(since) +
           ",\"entries\":" + encounters + "]}";
}

/**
 * The session's game for the live view: its object id, name and revision, and each class's name and whether it is a
 * guest, from the package index. Field names are not in the package: the page reads them from the workspace's names
 * table for this game id (docs/live-view.md#where-the-names-come-from).
 */
std::string labels(RootConsole& console, const Status& observed) {
    const auto session = tet::decode_session(read_object(console, number(observed.session, 16)));
    const auto bytes = read_object(console, session.game);
    const auto index = tet::decode_package_index(bytes);
    std::string out = "{\"game\":" + quote(hex(session.game)) + ",\"name\":" + quote(index.name) +
                      ",\"revision\":" + std::to_string(index.revision) + ",\"classes\":[";
    for (std::size_t i = 0; i < index.classes.size(); ++i)
        out += (i ? "," : "") + std::string("{\"name\":") + quote(index.classes[i].name) +
               ",\"guest\":" + (index.classes[i].guest ? "true" : "false") + "}";

    return out + "]}";
}

RootResult fail(int code, std::string_view error, bool uncertain = false) {
    return {code, "{\"error\":" + quote(error) + ",\"uncertain\":" + (uncertain ? "true" : "false") + "}"};
}
} // namespace
bool hard_error_line(std::string_view line) {
    constexpr std::string_view prefix = "TET ERROR ";
    if (!line.starts_with(prefix) || line.size() == prefix.size())
        return false;

    for (char c : line.substr(prefix.size()))
        if (!std::isalnum(static_cast<unsigned char>(c)))
            return false;

    return true;
}

RootResult RootProxy::execute(std::string_view form) {
    Fields fields;
    std::vector<std::uint8_t> bytes;
    std::string op, package;
    try {
        fields = parse(form);
        op = fields.at("op");
        const bool game = op == "inspect-package" || op == "install-package";
        if (!game && form.size() > 16384)
            throw std::invalid_argument("Command too large");

        if (op == "inspect-package") {
            if (fields.size() != 2)
                throw std::invalid_argument("Unexpected fields");
        } else if (op == "status" || op == "catalog" || op == "session" || op == "labels") {
            if (fields.size() != 1)
                throw std::invalid_argument("Unexpected fields");
        } else if (op == "live") {
            if (fields.size() != 2 || fields.at("since").size() > 10)
                throw std::invalid_argument("Unexpected fields");

            number(fields.at("since"), 10);
        } else {
            if (op != "upload" && op != "create" && op != "start" && op != "pause" && op != "install-package")
                throw std::invalid_argument("Unknown root command");

            if (fields.size() != ((op == "upload" || op == "create" || op == "install-package") ? 7 : 6))
                throw std::invalid_argument("Unexpected fields");

            for (const auto* key : {"mac", "session", "run"}) {
                auto size = std::string_view(key) == "mac" ? 12u : 16u;
                if (fields.at(key).size() != size)
                    throw std::invalid_argument("Invalid identity");

                number(fields.at(key), 16);
            }

            number(fields.at("seq"), 10);
            if (fields.at("running") != "0" && fields.at("running") != "1")
                throw std::invalid_argument("Invalid running flag");

            if (op == "create") {
                if (fields.at("setup").size() != 16 || !number(fields.at("setup"), 16))
                    throw std::invalid_argument("Invalid setup ID");
            }
        }

        if (op == "upload" || game) {
            const auto& artifact = fields.at("artifact");
            if (artifact.empty() || artifact.size() % 2 || artifact.size() > 2 * package_size_limit)
                throw std::invalid_argument("Invalid artifact size (maximum 64 KiB)");

            for (std::size_t i = 0; i < artifact.size(); i += 2)
                bytes.push_back(number(std::string_view(artifact).substr(i, 2), 16));

            if (game) {
                auto index = tet::decode_package_index(bytes);
                package = package_json(index, bytes);
            } else {
                // Only its form; it may name no devices, as they join by themselves.
                (void)tet::decode_setup(bytes);
            }
        }
    } catch (const std::exception& e) {
        return fail(400, e.what());
    }

    if (op == "inspect-package")
        return {200, "{\"package\":" + package + "}"};

    if (!console_)
        return fail(503, "No root console configured");

    // Only asking for the status, which changes nothing, clears a failure: the caller then sees the root as it is
    // before deciding anything. A command never does.
    if (blocked_ && op != "status")
        return fail(503, "Console blocked after an uncertain result. Read the status first; do not replay blindly.",
                    true);

    // Whether a command that changes the root was acknowledged.
    bool acknowledged = false;
    const auto lost = [this](const std::exception& e) {
        blocked_ = true;
        return fail(503, std::string(e.what()) + ". Outcome may be partial; read the status before sending more.",
                    true);
    };

    try {
        Status observed;
        if (!blocked_) {
            try {
                observed = status(*console_);
            } catch (const std::exception&) {
                if (op != "status")
                    throw;

                // Such as a root that was plugged in again since.
                blocked_ = true;
            }
        }

        if (blocked_) {
            console_->resync();
            blocked_ = false;
            observed = status(*console_);
        }

        if ((op == "session" || op == "live" || op == "labels") && observed.session == "0000000000000000")
            return fail(409, "No session loaded");

        if (op == "live" || op == "labels") {
            std::string data;
            try {
                data = op == "live" ? live(*console_, number(fields.at("since"), 10), budget_) : labels(*console_, observed);
            } catch (const Refused& refused) {
                return fail(409, refused.what());
            }

            auto after = status(*console_);
            if (after.mac != observed.mac || after.session != observed.session || after.run != observed.run)
                return fail(409, "Root changed during query; refresh");

            return {200, "{\"observed\":" + after.json() + (op == "live" ? "," + data : ",\"labels\":" + data) + "}"};
        }

        if (op == "catalog" || op == "session") {
            auto data = op == "catalog" ? catalog(*console_) : runtime_session(*console_, observed);
            auto after = status(*console_);
            if (after.json() != observed.json())
                return fail(409, "Root changed during query; refresh");

            return {200,
                    "{\"observed\":" + after.json() + (op == "catalog" ? ",\"games\":" : ",\"runtime\":") + data + "}"};
        }

        if (op == "status")
            return {200, "{\"observed\":" + observed.json() + "}"};

        if (fields.at("mac") != observed.mac || fields.at("session") != observed.session ||
            fields.at("run") != observed.run || fields.at("seq") != observed.seq ||
            fields.at("running") != observed.running)
            return fail(409, "Root changed since observation. Refresh status before deciding again.");

        std::string object;
        if (op == "install-package" && observed.running == "1")
            return fail(409, "Pause the current run before installing a game package");

        if (op == "upload" || op == "install-package") {
            const auto& artifact = fields.at("artifact");
            for (std::size_t offset = 0; offset < artifact.size(); offset += 256) {
                const auto chunk = artifact.substr(offset, 256);
                if (command(*console_, "data " + chunk) != (offset + chunk.size()) / 2)
                    throw std::runtime_error("Unexpected upload staging size; artifact was not committed");
            }

            const auto expected = tet::object_id(bytes);
            if (command(*console_, "put") != expected || command(*console_, "has " + hex(expected)) != 1)
                throw std::runtime_error("Root did not verify stored object identity");

            acknowledged = true;
            object = hex(expected);
        } else if (op == "create") {
            // A run stopped by a hard error still counts as running on the root, and only a new one ends it.
            if (observed.running == "1" && observed.error == "none")
                return fail(409, "Pause the current run before creating a session");

            // Prove readback support before a mutating create, especially with older console firmware.
            tet::decode_setup(read_object(*console_, number(fields.at("setup"), 16)));
            if (status(*console_).json() != observed.json())
                return fail(409, "Root changed during creation preflight; refresh");

            object = hex(command(*console_, "create " + fields.at("setup")));
            acknowledged = true;
        } else {
            if (observed.session == "0000000000000000")
                return fail(409, "No session loaded");

            command(*console_, op);
            acknowledged = true;
        }

        auto after = status(*console_);
        if (after.mac != observed.mac || (op == "create" && (after.session != object || after.running != "0")) ||
            ((op == "start" || op == "pause") && (after.session != observed.session || after.run != observed.run ||
                                                  after.running != (op == "start" ? "1" : "0"))))
            throw std::runtime_error("Acknowledged command did not match subsequent root observation");

        const auto runtime = op == "create" ? runtime_session(*console_, after) : "";
        return {200, "{\"acknowledged\":true,\"object\":" + quote(object) + ",\"observed\":" + after.json() +
                         (package.empty() ? "" : ",\"package\":" + package) +
                         (runtime.empty() ? "" : ",\"runtime\":" + runtime) + "}"};
    } catch (const Refused& refused) {
        // Refused before anything changed: the root is as it was, and its answers are in step.
        if (!acknowledged)
            return fail(409, refused.what());

        return lost(refused);
    } catch (const std::exception& e) {
        return lost(e);
    }
}
} // namespace bricks::admin
