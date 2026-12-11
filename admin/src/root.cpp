#include "bricks/admin/root.hpp"
#include <bricks/tet/objects.hpp>
#include <bricks/tet/sha256.hpp>
#include <algorithm>
#include <cctype>
#include <charconv>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <tuple>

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
    std::string problem, warning; ///< In the root's words (`Node::problem`, `Node::warning`), or empty.

    std::string json() const {
        return "{\"mac\":" + quote(mac) + ",\"session\":" + quote(session) + ",\"run\":" + quote(run) +
               ",\"seq\":" + quote(seq) + ",\"running\":" + quote(running) + ",\"error\":" + quote(error) +
               ",\"problem\":" + quote(problem) + ",\"warning\":" + quote(warning) + "}";
    }

    /// Whether `other` is the same state, whatever each warns of.
    bool same(const Status& other) const {
        const auto state = [](const Status& s) { return std::tie(s.mac, s.session, s.run, s.seq, s.running, s.error); };
        return state(*this) == state(other);
    }
};

/// The text ` name="…"` of a status line, which may hold quotes itself: it ends where the next field begins.
std::string status_text(std::string_view line, std::string_view name) {
    const auto start = " " + std::string(name) + "=\"";
    const auto at = line.find(start);

    if (at == std::string_view::npos)
        return {};

    const auto text = line.substr(at + start.size());

    for (auto end = text.find('"'); end != std::string_view::npos; end = text.find('"', end + 1)) {
        const auto next = text.substr(end + 1);
        const auto field = next.find_first_not_of("abcdefghijklmnopqrstuvwxyz_", 1);

        if (next.empty() || (next[0] == ' ' && field > 1 && field != std::string_view::npos && next[field] == '='))
            return std::string(text.substr(0, end));
    }

    return {};
}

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
             fields.at("error"),
             status_text(line, "problem"),
             status_text(line, "warning")};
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

    std::string setup;
    for (const auto byte : read_object(console, session.setup))
        setup += hex(byte, 2);

    return "{\"id\":" + quote(observed.session) + ",\"root\":" + quote(observed.mac) +
           ",\"setup\":" + quote(hex(session.setup)) + ",\"game\":" + quote(hex(session.game)) +
           ",\"run\":" + quote(observed.run) + ",\"artifact\":" + quote(artifact) +
           ",\"content\":" + quote(setup) + "}";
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
 * One request holds the single-threaded host: past its budget it stops between two exchanges, which leaves the console
 * in order, so it refuses rather than blocks. An exchange already sent still has its own deadline.
 */
class Budgeted : public RootConsole {
  public:
    Budgeted(RootConsole& console, std::chrono::milliseconds budget)
        : console_(console), deadline_(std::chrono::steady_clock::now() + budget) {}

    std::string exchange(std::string_view command) override {
        if (std::chrono::steady_clock::now() > deadline_)
            throw Refused("the root answered too slowly to read its devices in time; refresh");

        return console_.exchange(command);
    }

    std::string listing(std::string_view command, std::vector<std::string>& lines) override {
        if (std::chrono::steady_clock::now() > deadline_)
            throw Refused("the root answered too slowly; refresh");

        return console_.listing(command, lines);
    }

  private:
    RootConsole& console_;
    std::chrono::steady_clock::time_point deadline_;
};

/// The text of a word the root writes as the hex of its UTF-8 bytes, `-` for none.
std::string from_hex(std::string_view word) {
    std::string out;
    if (word == "-")
        return out;

    if (word.size() % 2)
        throw std::invalid_argument("Invalid text");

    for (std::size_t i = 0; i < word.size(); i += 2)
        out += static_cast<char>(number(word.substr(i, 2), 16));

    return out;
}

/// The setup by which the root goes now: the newest revision of the loaded session's (docs/admin-internals.md).
std::uint64_t current_setup(RootConsole& console) {
    const auto words = live_query(console, "devices 0");
    if (words.size() < 4)
        throw std::runtime_error("Malformed devices reply");

    return number(words[1], 16);
}

/// Whether a word is fit to be sent to the console: a class or a device type.
bool plain_word(std::string_view word) {
    return word.size() < 64 && std::ranges::all_of(word, [](unsigned char c) {
        return std::isalnum(c) || c == '_' || c == '-';
    });
}

/**
 * The devices the root knows of, also those waiting for a class, the current setup's id, whether the run was ever
 * started, and per device type the classes that can be linked to it (docs/admin-internals.md).
 */
std::string devices(RootConsole& root, std::chrono::milliseconds budget) {
    constexpr std::size_t max_devices = 512;
    Budgeted console(root, budget);
    // Types and names come from the devices, by radio: a line that they spoil refuses the list and blocks nothing.
    const Refused malformed("the root's list of devices cannot be read");
    std::string list, head;
    std::set<std::string> types;
    for (std::size_t i = 0;; ++i) {
        const auto words = live_query(console, "devices " + hex(i, 1));
        if (words.size() < 4 || (words[2] != "0" && words[2] != "1"))
            throw malformed;

        const auto count = number(words[0], 16);
        if (count > max_devices)
            throw Refused("the root lists more than 512 devices");

        const auto now = words[0] + words[1] + words[2];
        if (i == 0)
            head = now;
        else if (now != head)
            throw Refused("Root changed during query; refresh");

        if (i >= count) {
            if (words.size() != 4 || words[3] != "0")
                throw malformed;

            std::string classes;
            for (const auto& type : types) {
                if (!plain_word(type))
                    continue;

                const auto offered = live_query(console, type.empty() ? "classes" : "classes " + type);
                if (offered.size() != 2)
                    throw malformed;

                std::string names;
                for (const auto& name : split(offered[1], ','))
                    names += (names.empty() ? "" : ",") + quote(name);

                classes += (classes.empty() ? "" : ",") + quote(type) + ":[" + names + "]";
            }

            return "{\"setup\":" + quote(hex(number(words[1], 16))) +
                   ",\"started\":" + (words[2] == "1" ? "true" : "false") + ",\"list\":[" + list +
                   "],\"classes\":{" + classes + "}}";
        }

        constexpr std::string_view states[] = {"waiting", "linked", "joined", "known"};
        // A root from before guests says nothing of the card on a device's reader.
        if ((words.size() != 13 && words.size() != 18) || std::ranges::find(states, words[4]) == std::end(states))
            throw malformed;

        const auto text = [&](std::size_t at) { return quote(words[at] == "-" ? "" : words[at]); };
        types.insert(words[6] == "-" ? "" : words[6]);
        list += (i ? "," : "") + std::string("{\"id\":") + quote(hex(number(words[3], 16), 12)) +
                ",\"state\":" + quote(words[4]) + ",\"class\":" + text(5) + ",\"type\":" + text(6) +
                ",\"heard\":" + (words[7] == "-" ? "null" : decimal(words[7])) + ",\"name\":" + text(8) +
                ",\"map\":" + quote(from_hex(words[9])) + ",\"x\":" + decimal(words[10]) +
                ",\"y\":" + decimal(words[11]) + ",\"nickname\":" + quote(from_hex(words[12]));
        if (words.size() == 18 && words[13] != "-") {
            const auto value = [&](std::size_t at) { return words[at] == "-" ? "null" : decimal(words[at]); };
            list += ",\"guest\":{\"id\":" + quote(hex(number(words[13], 16), 12)) + ",\"class\":" + text(14) +
                    ",\"colour\":" + value(15) + ",\"marking\":" + value(16) + ",\"seen\":" + decimal(words[17]) + "}";
        }

        list += "}";
    }
}

/// A whole number as the console writes a param's, in decimal.
std::uint32_t param_number(const std::string& word) {
    const auto value = word.size() > 10 ? UINT64_MAX : number(word, 10);
    if (value > UINT32_MAX)
        throw std::invalid_argument("Invalid value");

    return static_cast<std::uint32_t>(value);
}

/// Whether a word may name a param: `hit`, or of a class `altar.rest`.
bool param_name(std::string_view word) {
    return !word.empty() && word.size() <= 64 && std::ranges::all_of(word, [](unsigned char c) {
        return std::isalnum(c) || c == '_' || c == '$' || c == '.';
    });
}

/// The loaded game's runtime params and their limits (docs/admin-internals.md).
std::string params(RootConsole& root, std::chrono::milliseconds budget) {
    constexpr std::size_t max_params = 64;
    Budgeted console(root, budget);
    std::string list, count;
    for (std::size_t i = 0;; ++i) {
        const auto words = live_query(console, "params " + std::to_string(i));
        if (words.empty() || (i && words[0] != count))
            throw Refused("Root changed during query; refresh");

        count = words[0];
        const auto all = param_number(count);
        if (all > max_params)
            throw Refused("the game has more than 64 params");

        if (i >= all)
            return "[" + list + "]";

        if (words.size() != 5 || !param_name(words[1]))
            throw Refused("the game's params cannot be read");

        list += (i ? "," : "") + std::string("{\"name\":") + quote(words[1]);
        const char* keys[] = {"value", "min", "max"};
        for (std::size_t k = 0; k < 3; ++k)
            list += ",\"" + std::string(keys[k]) + "\":" + std::to_string(param_number(words[k + 2]));

        list += "}";
    }
}

/// A whole number in decimal, perhaps below zero, as the console writes what a shared value holds.
std::int64_t shared_number(std::string_view word) {
    const bool below = word.starts_with('-');
    const auto digits = word.substr(below);
    if (digits.empty() || digits.size() > 10 || digits.find_first_not_of("0123456789") != std::string_view::npos)
        throw std::invalid_argument("Invalid value");

    const auto size = static_cast<std::int64_t>(number(digits, 10));
    const auto value = below ? -size : size;
    if (value < INT32_MIN || value > INT32_MAX)
        throw std::invalid_argument("Invalid value");

    return value;
}

/// The lines of a listing that start with `TET KIND`, each as the words after that.
std::vector<std::vector<std::string>> listed(const std::vector<std::string>& lines, const std::string& kind) {
    std::vector<std::vector<std::string>> out;
    for (const auto& line : lines) {
        if (!line.starts_with("TET " + kind + " "))
            continue;

        std::istringstream in(line.substr(5 + kind.size()));
        auto& words = out.emplace_back();
        for (std::string word; in >> word;)
            words.push_back(word);
    }

    return out;
}

/// What a fix would make of shared values, `-`, `same` or `SLOT:VALUE,...`, as a list of both, or null.
std::string fix(const std::string& word) {
    if (word == "-")
        return "null";

    std::string out;
    std::istringstream in(word == "same" ? "" : word);
    for (std::string pair; std::getline(in, pair, ',');) {
        const auto colon = std::min(pair.find(':'), pair.size());
        out += std::string(out.empty() ? "" : ",") + "[" + std::to_string(param_number(pair.substr(0, colon))) + "," +
               std::to_string(shared_number(std::string_view(pair).substr(std::min(colon + 1, pair.size())))) + "]";
    }

    return "[" + out + "]";
}

/// The events whose condition did not hold after all. None on a root from before there were any.
std::string conflicts(RootConsole& console) {
    const Refused malformed("the root's conflicts cannot be read");
    std::vector<std::string> lines;
    const auto reply = console.listing("conflicts", lines);
    if (!reply.starts_with("TET OK conflicts ")) {
        if (reply.starts_with("TET ERROR conflicts: unknown command"))
            return "[]";

        refuse(reply, "conflicts");
    }

    const auto one_of = [&](std::string_view word, std::initializer_list<std::string_view> words) {
        if (std::ranges::find(words, word) == words.end())
            throw malformed;

        return quote(word);
    };
    std::string out;
    std::size_t open = 0;
    for (const auto& words : listed(lines, "CONFLICT")) {
        // One from before conflicts told of their fix has a word less.
        if (words.size() < 11 || words.size() > 12 || words[0].size() != 12)
            throw malformed;

        out += std::string(out.empty() ? "" : ",") + "{\"device\":" + quote(hex(number(words[0], 16), 12));
        const char* numbers[] = {"time", "ago", "class", "event", "value"};
        for (std::size_t i = 0; i < 5; ++i)
            out += ",\"" + std::string(numbers[i]) + "\":" + std::to_string(param_number(words[i + 1]));

        out += ",\"test\":" + one_of(words[6], {"atLeast", "atMost"}) +
               ",\"bound\":" + std::to_string(shared_number(words[7])) +
               ",\"severity\":" + one_of(words[8], {"auto", "high", "low"}) +
               ",\"merge\":" + (one_of(words[9], {"merge", "none"}) == "\"merge\"" ? "true" : "false") +
               ",\"state\":" + one_of(words[10], {"open", "merged", "unneeded"}) + ",\"fix\":" + fix(words.size() > 11 ? words[11] : "-") + "}";
        open += words[10] == "open";
    }

    // Other output may have spoiled a line.
    if (lines.size() < max_listing_lines && number(std::string_view(reply).substr(17), 16) != open)
        throw malformed;

    return "[" + out + "]";
}

/// The game's shared values by number, the number of the organizer's last change of them, and the conflicts over them
/// (docs/admin-internals.md).
std::string shared(RootConsole& root, std::chrono::milliseconds budget) try {
    Budgeted console(root, budget);
    std::vector<std::string> lines;
    const auto reply = console.listing("share", lines);
    if (!reply.starts_with("TET OK share "))
        refuse(reply, "share");

    const auto change = number(std::string_view(reply).substr(13), 16);
    std::string values;
    std::size_t count = 0;
    for (const auto& words : listed(lines, "SHARED")) {
        if (words.size() != 2 || param_number(words[0]) != count)
            throw Refused("the root's shared values cannot be read");

        values += (count++ ? "," : "") + std::to_string(shared_number(words[1]));
    }

    return "{\"change\":" + quote(hex(change)) + ",\"values\":[" + values +
           "],\"conflicts\":" + (count ? conflicts(console) : "[]") + "}";
} catch (const std::invalid_argument&) {
    // A number that other output spoiled: the answers are in step all the same.
    throw Refused("the root's shared values cannot be read");
}

/// Stores an object on the root and returns its id.
std::uint64_t store(RootConsole& console, std::span<const std::uint8_t> bytes) {
    constexpr std::size_t chunk = 128;
    // What an upload that was cut off left behind would spoil this one. A root from before `drop` has nothing to say to it.
    if (const auto reply = console.exchange("drop");
        !reply.starts_with("TET OK drop ") && !reply.starts_with("TET ERROR drop:"))
        throw std::runtime_error(reply);

    for (std::size_t offset = 0; offset < bytes.size(); offset += chunk) {
        const auto part = bytes.subspan(offset, std::min(chunk, bytes.size() - offset));
        std::string line = "data ";
        for (const auto byte : part) {
            line += "0123456789abcdef"[byte >> 4];
            line += "0123456789abcdef"[byte & 15];
        }

        if (command(console, line) != offset + part.size())
            throw std::runtime_error("Unexpected upload staging size; artifact was not committed");
    }

    const auto id = tet::object_id(bytes);
    if (command(console, "put") != id || command(console, "has " + hex(id)) != 1)
        throw std::runtime_error("Root did not verify stored object identity");

    return id;
}

tet::Setup read_setup(RootConsole& console, std::uint64_t id) {
    return tet::decode_setup(read_object(console, id));
}

/**
 * Stores a setup, as the newest revision of its name and game and with what is said of the devices there, as far as
 * the root has one: of the loaded session's setup (docs/admin-internals.md). Returns its id.
 */
std::uint64_t store_setup(RootConsole& console, std::span<const std::uint8_t> bytes) {
    auto sent = tet::decode_setup(bytes);
    std::uint64_t newest;
    try {
        newest = current_setup(console);
    } catch (const Refused&) {
        return store(console, bytes); // No session, or a root that links nothing.
    }

    const auto current = read_setup(console, newest);
    if (current.name != sent.name || current.game != sent.game)
        return store(console, bytes);

    sent.devices = current.devices;
    const auto revision = std::max(sent.revision, current.revision + 1);
    sent.revision = current.revision;
    if (sent == current)
        return newest;

    sent.revision = revision;
    return store(console, tet::encode(sent));
}

/**
 * Creates a session of a stored setup and returns its id. Where the root has a newer one of that name and game, it
 * refuses, as what was said of the devices there would be lost: that is carried over to a newer one still, once.
 */
std::uint64_t create(RootConsole& console, std::uint64_t id) {
    try {
        return command(console, "create " + hex(id));
    } catch (const Refused& refused) {
        constexpr std::string_view says = " is not the newest here: revision ";
        const std::string reply = refused.what();
        const auto at = reply.rfind(says);
        if (at == std::string::npos)
            throw;

        const auto words = split(reply.substr(at + says.size()), ' ');
        if (words.size() != 3 || words[1] != "is")
            throw;

        auto mine = read_setup(console, id);
        const auto newest = read_setup(console, number(words[2], 16));
        if (newest.name != mine.name || newest.game != mine.game || newest.revision == UINT32_MAX)
            throw;

        mine.devices = newest.devices;
        mine.revision = newest.revision + 1;
        return command(console, "create " + hex(store(console, tet::encode(mine))));
    }
}

/// What the organizer says of some devices, with `_` between them, as the page escapes other signs: for each `MAC.MAP.X.Y`, or `MAC.-` for nowhere, the name as hex
/// (`op=place`); or `MAC.NICKNAME` with the nickname as hex, or `-` (`op=nickname`).
using Change = std::pair<std::uint64_t, std::vector<std::string>>;
std::vector<Change> changes(const std::string& items, bool places) {
    std::vector<Change> out;
    for (const auto& item : split(items, '_')) {
        auto parts = split(item, '.');
        const bool placed = places && parts.size() == 4;
        if (parts[0].size() != 12 || (!placed && (parts.size() != 2 || (places && parts[1] != "-"))))
            throw std::invalid_argument("Invalid device change");

        const auto text = from_hex(parts[1]);
        if (text.size() > tet::Setup::max_text || (placed && text.empty()))
            throw std::invalid_argument("Text is empty or exceeds its byte limit");

        if (placed && (number(parts[2], 10) > tet::Setup::Place::max || number(parts[3], 10) > tet::Setup::Place::max))
            throw std::invalid_argument("A placement lies outside the field");

        const auto id = number(parts[0], 16);
        out.emplace_back(id, std::move(parts));
    }

    if (out.empty() || out.size() > tet::Setup::max_devices)
        throw std::invalid_argument("Invalid device change");

    return out;
}

/// Writes places or nicknames into the loaded session's current setup as its next revision. Returns its id.
std::uint64_t say(RootConsole& console, const std::vector<Change>& changes, bool places) {
    const auto id = current_setup(console);
    auto setup = read_setup(console, id);
    const auto before = setup.devices;
    for (const auto& [mac, parts] : changes) {
        auto at = std::ranges::lower_bound(setup.devices, mac, {}, &tet::Setup::Device::id);
        if (at == setup.devices.end() || at->id != mac)
            at = setup.devices.insert(at, tet::Setup::Device{.id = mac});

        if (!places)
            at->nickname = from_hex(parts[1]);
        else if (parts.size() == 2)
            at->place.reset();
        else
            at->place = tet::Setup::Place{.map = from_hex(parts[1]),
                                          .x = static_cast<std::uint16_t>(number(parts[2], 10)),
                                          .y = static_cast<std::uint16_t>(number(parts[3], 10))};
    }

    std::erase_if(setup.devices, [](const auto& device) {
        return !device.link && !device.place && device.nickname.empty();
    });
    if (setup.devices.size() > tet::Setup::max_devices)
        throw Refused("a setup says something of at most 255 devices");

    if (setup.devices == before)
        return id;

    ++setup.revision;
    return store(console, tet::encode(setup));
}

/**
 * The live view of a full root's run (docs/admin-internals.md): every device with its values (`device`), the descriptions of
 * the classes they play (`fields`), and the encounters after `since` (`encounters`). At most 1 + 128 devices.
 */
std::string live(RootConsole& root, std::uint64_t since, std::chrono::milliseconds budget) {
    constexpr std::size_t max_devices = 129;
    Budgeted console(root, budget);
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
 * table for this game id (docs/admin-internals.md).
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

/// The console line that links, unlinks or blinks: every word of it checked, as it is sent as it is.
std::string linking_line(const std::string& op, const Fields& fields) {
    constexpr std::size_t max_devices = 64; // A line the root's console takes at once.
    std::string line = op;
    if (op == "link") {
        const auto& name = fields.at("class");
        if (name.empty() || !plain_word(name))
            throw std::invalid_argument("Invalid class name");

        line += " " + name;
    }

    const auto ids = split(fields.at("devices"), '_');
    if (ids.empty() || ids.size() > max_devices)
        throw std::invalid_argument("A command names 1 to 64 devices");

    for (const auto& id : ids) {
        if (id.size() != 12)
            throw std::invalid_argument("Invalid identity");

        line += " " + hex(number(id, 16), 12);
    }

    return line;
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
    std::string op, package, line;
    std::vector<Change> said;
    bool linking = false;
    try {
        fields = parse(form);
        op = fields.at("op");
        const bool game = op == "inspect-package" || op == "install-package";
        if (!game && form.size() > 16384)
            throw std::invalid_argument("Command too large");

        if (op == "inspect-package") {
            if (fields.size() != 2)
                throw std::invalid_argument("Unexpected fields");
        } else if (op == "status" || op == "catalog" || op == "session" || op == "labels" ||
                   op == "devices" || op == "params" || op == "shared") {
            if (fields.size() != 1)
                throw std::invalid_argument("Unexpected fields");
        } else if (op == "live") {
            if (fields.size() != 2 || fields.at("since").size() > 10)
                throw std::invalid_argument("Unexpected fields");

            number(fields.at("since"), 10);
        } else {
            // Per command, how many fields it has beside the six that say what was last seen of the root.
            static const std::map<std::string_view, std::size_t> commands = {
                {"start", 0}, {"pause", 0}, {"upload", 1}, {"create", 1}, {"install-package", 1},
                {"unlink", 1}, {"blink", 1}, {"place", 1}, {"nickname", 1}, {"link", 2}, {"param", 2},
                {"conflict", 3}, {"share", 4}};
            const auto found = commands.find(op);
            if (found == commands.end())
                throw std::invalid_argument("Unknown root command");

            if (fields.size() != 6 + found->second)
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

            linking = op == "link" || op == "unlink" || op == "blink";
            if (linking)
                line = linking_line(op, fields);

            if (op == "param") {
                if (!param_name(fields.at("name")))
                    throw std::invalid_argument("Invalid param name");

                line = "param " + fields.at("name") + " " + std::to_string(param_number(fields.at("value")));
            }

            if (op == "conflict") {
                const auto& answer = fields.at("answer");
                if ((answer != "apply" && answer != "dismiss") || fields.at("device").size() != 12)
                    throw std::invalid_argument("Invalid decision");

                line = "conflicts " + answer + " " + hex(number(fields.at("device"), 16), 12) + " " +
                       std::to_string(param_number(fields.at("time")));
            }

            if (op == "share") {
                const auto& change = fields.at("change");
                const auto value = param_number(fields.at("value"));
                if ((change != "set" && change != "add") || value > 255 || fields.at("after").size() != 16)
                    throw std::invalid_argument("Invalid change");

                line = "share after " + hex(number(fields.at("after"), 16)) + " " + change + " " +
                       std::to_string(value) + " " + std::to_string(shared_number(fields.at("amount")));
            }

            if (op == "place" || op == "nickname")
                said = changes(fields.at("devices"), op == "place");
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

        if ((op == "session" || op == "live" || op == "labels" || op == "devices" || op == "params" ||
             op == "shared") &&
            observed.session == "0000000000000000")
            return fail(409, "No session loaded");

        if (op == "live" || op == "labels" || op == "devices" || op == "params" || op == "shared") {
            std::string data;
            try {
                data = op == "live"      ? live(*console_, number(fields.at("since"), 10), budget_)
                       : op == "devices" ? devices(*console_, budget_)
                       : op == "params"  ? params(*console_, budget_)
                       : op == "shared"  ? shared(*console_, budget_)
                                         : labels(*console_, observed);
            } catch (const Refused& refused) {
                return fail(409, refused.what());
            }

            auto after = status(*console_);
            if (after.mac != observed.mac || after.session != observed.session || after.run != observed.run)
                return fail(409, "Root changed during query; refresh");

            return {200, "{\"observed\":" + after.json() + (op == "live" ? "," + data : ",\"" + op + "\":" + data) + "}"};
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

        std::string object, warnings;
        if (op == "install-package" && observed.running == "1")
            return fail(409, "Pause the current run before installing a game package");

        if (op == "upload" || op == "install-package") {
            object = hex(op == "upload" ? store_setup(*console_, bytes) : store(*console_, bytes));
            acknowledged = true;
        } else if (op == "create") {
            // A run stopped by a hard error still counts as running on the root, and only a new one ends it.
            if (observed.running == "1" && observed.error == "none")
                return fail(409, "Pause the current run before creating a session");

            // Prove readback support before a mutating create, especially with older console firmware.
            tet::decode_setup(read_object(*console_, number(fields.at("setup"), 16)));
            if (!status(*console_).same(observed))
                return fail(409, "Root changed during creation preflight; refresh");

            object = hex(create(*console_, number(fields.at("setup"), 16)));
            acknowledged = true;
        } else {
            if (observed.session == "0000000000000000")
                return fail(409, "No session loaded");

            if (linking) {
                const auto session = command(*console_, line);
                if (op != "blink" && session)
                    object = hex(session);
            } else if (op == "param") {
                // It answers in decimal, with what it was told.
                if (const auto reply = console_->exchange(line); reply != "TET OK " + line)
                    refuse(reply, op);
            } else if (op == "conflict" || op == "share") {
                std::vector<std::string> lines;
                const auto verb = line.substr(0, line.find(' '));
                const auto reply = console_->listing(line, lines);
                if (!reply.starts_with("TET OK " + verb + " "))
                    refuse(reply, verb);

                // What it warns of, such as an invariant the change breaks.
                for (const auto& other : lines)
                    if (other.starts_with("TET INVARIANT "))
                        warnings += (warnings.empty() ? "" : ",") + quote(std::string_view(other).substr(14));
            } else if (!said.empty()) {
                object = hex(say(*console_, said, op == "place"));
            } else {
                command(*console_, op);
            }

            acknowledged = true;
        }

        // A link that reloaded the game made a new session, as `create` does.
        const bool made = op == "create" || (linking && !object.empty());
        auto after = status(*console_);
        if (after.mac != observed.mac || (made && (after.session != object || after.running != "0")) ||
            ((linking || !said.empty() || op == "param" || op == "conflict" || op == "share") && !made && after.session != observed.session) ||
            ((op == "start" || op == "pause") && (after.session != observed.session || after.run != observed.run ||
                                                  after.running != (op == "start" ? "1" : "0"))))
            throw std::runtime_error("Acknowledged command did not match subsequent root observation");

        const auto runtime = made ? runtime_session(*console_, after) : "";
        return {200, "{\"acknowledged\":true,\"object\":" + quote(object) + ",\"observed\":" + after.json() +
                         (package.empty() ? "" : ",\"package\":" + package) +
                         (warnings.empty() ? "" : ",\"warnings\":[" + warnings + "]") +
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
