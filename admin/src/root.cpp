#include "bricks/admin/root.hpp"
#include <bricks/tet/objects.hpp>
#include <bricks/tet/sha256.hpp>
#include <algorithm>
#include <cctype>
#include <charconv>
#include <iomanip>
#include <map>
#include <optional>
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
                      ",\"format\":" + std::to_string(tet::format_version) +
                      ",\"classes\":[";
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

/**
 * Why a game of format version `game` is not for `where`, of format version `has` (empty if it says none): what needs
 * which, and what to reflash or rebuild (docs/storage.md#format-version).
 */
std::string format_refusal(std::uint16_t game, const std::string& has, std::string_view where) {
    const auto older = !has.empty() && std::all_of(has.begin(), has.end(), [](char c) { return c >= '0' && c <= '9'; }) &&
                       has.size() < 6 && std::stoul(has) > game;
    return "this game needs Tet format " + std::to_string(game) + "; " + std::string(where) + " has " +
           (has.empty() ? "an older Tet without a format" : "format " + has) + ": " +
           (older ? "rebuild the game with the Tet of " + std::string(where)
                  : "reflash " + std::string(where) + " with the Tet of the game");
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
    /// The session of a root that has none, as `status` formats it.
    static constexpr std::string_view no_session = "00000000";

    std::string mac, session, setup, game, seq, running, error;
    std::string provisioning = "0"; ///< "1" while the organizer prepares the game, a kind of pause.
    std::string problem, warning; ///< In the root's words (`Node::problem`, `Node::warning`), or empty.
    bool started = false;         ///< Whether the session was ever started, as the root says (`started=`).
    bool root = true;             ///< False for an ordinary device, which `make-root` turns into the root.
    /// The root it can be, `partial` or `full` (`capability=`); whether it runs on a computer, its radio is there, and
    /// that radio's board also plays (`plays=`).
    std::string capability = "partial";
    bool computer = false, linked = true, plays = false;
    std::string format;           ///< The root's format version (`format=`), or empty if its firmware says none.
    /// The session clock in ms (`time=`), decimal; empty while the root does not know it (`clock=0`). Not in `json`: it
    /// moves on its own, so only what needs it reads it.
    std::string time;

    /// With `loaded` and `started`, which every client tests instead of comparing the session with zeros of its own.
    std::string json() const {
        return "{\"mac\":" + quote(mac) + ",\"session\":" + quote(session) + ",\"setup\":" + quote(setup) +
               ",\"game\":" + quote(game) + ",\"seq\":" + quote(seq) + ",\"running\":" + quote(running) +
               ",\"provisioning\":" + quote(provisioning) + ",\"error\":" + quote(error) + ",\"problem\":" + quote(problem) +
               ",\"warning\":" + quote(warning) + ",\"format\":" + quote(format) + ",\"loaded\":" + (loaded() ? "true" : "false") +
               ",\"started\":" + (started ? "true" : "false") + ",\"root\":" + (root ? "true" : "false") +
               ",\"capability\":" + quote(capability) + ",\"computer\":" + (computer ? "true" : "false") +
               ",\"linked\":" + (linked ? "true" : "false") + ",\"plays\":" + (plays ? "true" : "false") + "}";
    }

    /// Whether `other` is the same state, whatever each warns of.
    bool same(const Status& other) const {
        const auto state = [](const Status& s) {
            return std::tie(s.mac, s.session, s.setup, s.game, s.seq, s.running, s.provisioning, s.error, s.started,
                            s.root);
        };
        return state(*this) == state(other);
    }

    /// Whether the root has a session at all; an ordinary device has none of its own.
    bool loaded() const {
        return root && session != no_session;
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

    if (fields["root"] != "1" && fields["root"] != "0")
        throw std::runtime_error("Connected station is not a TET device");

    Status s{hex(number(fields.at("mac"), 16), 12),
             hex(number(fields.at("session"), 16), 8),
             hex(number(fields.at("setup"), 16), 4),
             hex(number(fields.at("game"), 16)),
             std::to_string(number(fields.at("seq"), 10)),
             fields.at("running"),
             fields.at("error"),
             fields.count("provisioning") ? fields.at("provisioning") : "0",
             status_text(line, "problem"),
             status_text(line, "warning"),
             fields.at("started") == "1",
             fields.at("root") == "1"};
    if (fields.count("capability"))
        s.capability = fields.at("capability");

    if (fields.count("format"))
        s.format = fields.at("format");

    if (fields.count("clock") && fields.at("clock") == "1" && fields.count("time"))
        s.time = std::to_string(number(fields.at("time"), 10));

    s.computer = fields.count("computer") && fields.at("computer") == "1";
    s.linked = !fields.count("link") || fields.at("link") == "up";
    s.plays = fields.count("plays") && fields.at("plays") == "1";
    if ((s.capability != "partial" && s.capability != "full") || s.mac.size() != 12 || s.mac == "000000000000" || s.session.size() != 8 || s.setup.size() != 4 ||
        (s.running != "0" && s.running != "1") || (fields.at("started") != "0" && fields.at("started") != "1") ||
        (s.provisioning != "0" && s.provisioning != "1"))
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
    if (tet::stored_id(bytes) != id)
        throw std::runtime_error("Object content hash mismatch");

    return bytes;
}

/// The loaded session: its root, number, game and setup, with the setup as the root holds it (docs/admin-internals.md).
std::string runtime_session(RootConsole& console, const Status& observed) {
    if (!observed.loaded())
        throw std::runtime_error("No session loaded");

    std::string setup;
    for (const auto byte : read_object(console, tet::setup_id(static_cast<std::uint16_t>(number(observed.setup, 16)))))
        setup += hex(byte, 2);

    return "{\"id\":" + quote(observed.session) + ",\"root\":" + quote(observed.mac) +
           ",\"setup\":" + quote(observed.setup) + ",\"game\":" + quote(observed.game) +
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

/// The number of the loaded session's setup (docs/admin-internals.md).
std::uint16_t current_setup(RootConsole& console) {
    const auto words = live_query(console, "devices 0");
    if (words.size() < 4 || number(words[1], 16) > 0xffff)
        throw std::runtime_error("Malformed devices reply");

    return static_cast<std::uint16_t>(number(words[1], 16));
}

/// Whether a word is fit to be sent to the console, as a class is: letters, digits, `_`, `-`, and what `more` has.
bool plain_word(std::string_view word, std::string_view more = "") {
    return word.size() < 64 && std::ranges::all_of(word, [&](unsigned char c) {
        return std::isalnum(c) || c == '_' || c == '-' || more.find(static_cast<char>(c)) != more.npos;
    });
}

/// The same of a device type, whose name may have its version in it, as `logic-v2.0` has.
bool plain_type(std::string_view type) { return plain_word(type, "."); }

/**
 * The devices the root knows of, also those waiting for a class, the current setup's id, whether the session was ever
 * started, and per device type the classes that can be linked to it (docs/admin-internals.md).
 */
std::string devices(RootConsole& root, std::chrono::milliseconds budget) {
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
                if (!plain_type(type))
                    continue;

                const auto offered = live_query(console, type.empty() ? "classes" : "classes " + type);
                if (offered.size() != 2)
                    throw malformed;

                std::string names;
                for (const auto& name : split(offered[1], ','))
                    names += (names.empty() ? "" : ",") + quote(name);

                classes += (classes.empty() ? "" : ",") + quote(type) + ":[" + names + "]";
            }

            return "{\"setup\":" + quote(hex(number(words[1], 16), 4)) +
                   ",\"started\":" + (words[2] == "1" ? "true" : "false") + ",\"list\":[" + list +
                   "],\"classes\":{" + classes + "}}";
        }

        constexpr std::string_view states[] = {"waiting", "linked", "joined", "known"};
        if (words.size() != 20 || std::ranges::find(states, words[4]) == std::end(states))
            throw malformed;

        const auto text = [&](std::size_t at) { return quote(words[at] == "-" ? "" : words[at]); };
        types.insert(words[6] == "-" ? "" : words[6]);
        list += (i ? "," : "") + std::string("{\"id\":") + quote(hex(number(words[3], 16), 12)) +
                ",\"state\":" + quote(words[4]) + ",\"class\":" + text(5) + ",\"type\":" + text(6) +
                ",\"heard\":" + (words[7] == "-" ? "null" : decimal(words[7])) + ",\"name\":" + text(8) +
                ",\"map\":" + quote(from_hex(words[9])) + ",\"x\":" + decimal(words[10]) +
                ",\"y\":" + decimal(words[11]) + ",\"nickname\":" + quote(from_hex(words[12]));
        // Its own colour and marking, which identify it as a card's do; 0 and 0 unless given (docs/devices.md#colour-and-marking).
        list += ",\"marker\":{\"colour\":" + decimal(words[18]) + ",\"marking\":" + decimal(words[19]) + "}";
        if (words[13] != "-") {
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

/**
 * The game's schedule and the timeline's starts, pauses, cancels, marks and provisioning, and its lasting or prepared
 * game events and their ends, as the root's `schedule` and `timeline` list them (docs/console.md#schedule,
 * docs/admin-internals.md): numbers decimal, times in session ms, a lasting event's end in game ms. A root from before
 * the schedule refuses.
 */
std::string schedule(RootConsole& root, std::chrono::milliseconds budget) try {
    Budgeted console(root, budget);
    const Refused malformed("the root's schedule cannot be read");
    const auto read = [&](const std::string& verb, std::vector<std::string>& lines) {
        const auto reply = console.listing(verb, lines);
        if (!reply.starts_with("TET OK " + verb + " "))
            refuse(reply, verb);

        return number(std::string_view(reply).substr(8 + verb.size()), 16);
    };
    const auto one_of = [&](std::string_view word, std::initializer_list<std::string_view> words) {
        if (std::ranges::find(words, word) == words.end())
            throw malformed;

        return quote(word);
    };

    std::vector<std::string> lines;
    const auto count = read("schedule", lines);
    std::string steps;
    std::size_t n = 0;
    for (const auto& words : listed(lines, "STEP")) {
        // `<n> <action> <clock> <s> <prepared> waiting|done <time>|prepared <at>`
        if (words.size() < 6 || number(words[0], 16) != n || words.size() != (words[5] == "waiting" ? 6u : 7u))
            throw malformed;

        steps += std::string(n++ ? "," : "") + "{\"step\":" + std::to_string(number(words[0], 16)) +
                 ",\"action\":" + one_of(words[1], {"start", "pause", "provision", "provisioned", "send"}) +
                 ",\"clock\":" + one_of(words[2], {"game", "after", "sinceStart"}) +
                 ",\"seconds\":" + std::to_string(number(words[3], 10)) +
                 ",\"prepared\":" + (one_of(words[4], {"0", "1"}) == "\"1\"" ? "true" : "false") +
                 ",\"state\":" + one_of(words[5], {"waiting", "done", "prepared"}) +
                 ",\"at\":" + (words.size() == 7 ? std::to_string(number(words[6], 10)) : "null") + "}";
    }

    if (n != count)
        throw malformed;

    lines.clear();
    const auto size = read("timeline", lines);
    std::string entries;
    std::size_t listed_entries = 0;
    for (const auto& words : listed(lines, "ENTRY")) {
        // `<n> <kind> <time> [<at> [step <s>] | <target>] [cancelled]`
        auto rest = std::vector(words.begin() + std::min<std::size_t>(words.size(), 3), words.end());
        if (words.size() < 3 || number(words[0], 16) >= size)
            throw malformed;

        const bool cancelled = !rest.empty() && rest.back() == "cancelled";
        if (cancelled)
            rest.pop_back();

        const auto& kind = words[1];
        std::string more;
        if (kind == "start" || kind == "pause") {
            if (rest.size() != 0 && rest.size() != 1 && (rest.size() != 3 || rest[1] != "step"))
                throw malformed;

            more = ",\"at\":" + (rest.empty() ? "null" : std::to_string(number(rest[0], 10))) +
                   ",\"step\":" + (rest.size() == 3 ? std::to_string(number(rest[2], 16)) : "null");
        } else if (kind == "cancel" || kind == "done") {
            if (rest.size() != 1)
                throw malformed;

            more = ",\"target\":" + std::to_string(number(rest[0], 16));
        } else if (kind == "event") {
            // `type <t> [at <at> [step <s>]] [ends <game ms>]`
            std::size_t i = 2;
            if (rest.size() < 2 || rest[0] != "type")
                throw malformed;

            more = ",\"type\":" + std::to_string(number(rest[1], 10));
            std::string at = "null", step = "null", ends = "null";
            if (i + 1 < rest.size() && rest[i] == "at") {
                at = std::to_string(number(rest[i + 1], 10));
                i += 2;
            }

            if (i + 1 < rest.size() && rest[i] == "step") {
                step = std::to_string(number(rest[i + 1], 16));
                i += 2;
            }

            if (i + 1 < rest.size() && rest[i] == "ends") {
                ends = std::to_string(number(rest[i + 1], 10));
                i += 2;
            }

            if (i != rest.size())
                throw malformed;

            more += ",\"at\":" + at + ",\"step\":" + step + ",\"ends\":" + ends;
        } else if (kind == "end") {
            if (rest.size() != 2)
                throw malformed;

            more = ",\"target\":" + std::to_string(number(rest[0], 16)) +
                   ",\"length\":" + std::to_string(number(rest[1], 10));
        } else if ((kind != "provision" && kind != "provisioned") || !rest.empty())
            throw malformed;

        entries += std::string(listed_entries++ ? "," : "") + "{\"entry\":" + std::to_string(number(words[0], 16)) +
                   ",\"kind\":" + quote(kind) + ",\"time\":" + std::to_string(number(words[2], 10)) + more +
                   ",\"cancelled\":" + (cancelled ? "true" : "false") + "}";
    }

    return "{\"steps\":[" + steps + "],\"entries\":[" + entries + "],\"size\":" + std::to_string(size) + "}";
} catch (const std::invalid_argument&) {
    // A number that other output spoiled: the answers are in step all the same.
    throw Refused("the root's schedule cannot be read");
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

    const auto id = tet::stored_id(bytes);
    if (command(console, "put") != id || command(console, "has " + hex(id)) != 1)
        throw std::runtime_error("Root did not verify stored object identity");

    return id;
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
        if (text.size() > tet::Notes::max_text || (placed && text.empty()))
            throw std::invalid_argument("Text is empty or exceeds its byte limit");

        if (placed && (number(parts[2], 10) > tet::Notes::Place::max || number(parts[3], 10) > tet::Notes::Place::max))
            throw std::invalid_argument("A placement lies outside the field");

        const auto id = number(parts[0], 16);
        out.emplace_back(id, std::move(parts));
    }

    if (out.empty() || out.size() > 255)
        throw std::invalid_argument("Invalid device change");

    return out;
}

/// The root's notes of setup `setup`: empty where it has none.
tet::Notes notes_of(RootConsole& console, std::uint16_t setup) {
    const auto id = tet::notes_id(setup);
    return command(console, "has " + hex(id)) ? tet::decode_notes(read_object(console, id)) : tet::Notes{.setup = setup};
}

/// Where the root's notes of setup `setup` place devices (`op=places`, docs/setups.md#bundles): `[{"id","map","x","y"}]`.
std::string places_json(RootConsole& console, std::uint16_t setup) {
    std::string out = "[";
    for (const auto& device : notes_of(console, setup).devices) {
        if (!device.place)
            continue;

        out += (out.size() > 1 ? "," : "") + std::string("{\"id\":") + quote(hex(device.id, 12)) +
               ",\"map\":" + quote(device.place->map) + ",\"x\":" + std::to_string(device.place->x) +
               ",\"y\":" + std::to_string(device.place->y) + "}";
    }

    return out + "]";
}

/// Writes places or nicknames into the root's notes of setup `setup`. Returns their id.
std::uint64_t say(RootConsole& console, std::uint16_t setup, const std::vector<Change>& changes, bool places) {
    const auto id = tet::notes_id(setup);
    auto notes = notes_of(console, setup);
    const auto before = notes;
    for (const auto& [mac, parts] : changes) {
        auto& device = notes.at(mac);
        if (!places)
            device.nickname = from_hex(parts[1]);
        else if (parts.size() == 2)
            device.place.reset();
        else
            device.place = tet::Notes::Place{.map = from_hex(parts[1]),
                                             .x = static_cast<std::uint16_t>(number(parts[2], 10)),
                                             .y = static_cast<std::uint16_t>(number(parts[3], 10))};
    }

    notes.tidy();
    if (notes == before)
        return id;

    if (notes.devices.size() > tet::Notes::max_devices)
        throw Refused("the root keeps notes of at most 65535 devices");

    return store(console, tet::encode(notes));
}

/**
 * The live view of a full root's run (docs/admin-internals.md): every device with its values (`device`), the descriptions of
 * the classes they play (`fields`), and the encounters after `since` (`encounters`). As many devices as the root
 * lists within the budget.
 */
std::string live(RootConsole& root, std::uint64_t since, std::chrono::milliseconds budget) {
    Budgeted console(root, budget);
    std::string devices = "[";
    std::set<std::uint64_t> classes;
    for (std::size_t i = 0;; ++i) {
        const auto words = live_query(console, "device " + hex(i, 1));
        if (words.empty())
            throw std::runtime_error("Malformed device reply");

        const auto count = number(words[0], 16);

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
    const auto bytes = read_object(console, number(observed.game, 16));
    const auto index = tet::decode_package_index(bytes);
    std::string out = "{\"game\":" + quote(observed.game) + ",\"name\":" + quote(index.name) +
                      ",\"revision\":" + std::to_string(index.revision) + ",\"classes\":[";
    for (std::size_t i = 0; i < index.classes.size(); ++i)
        out += (i ? "," : "") + std::string("{\"name\":") + quote(index.classes[i].name) +
               ",\"guest\":" + (index.classes[i].guest ? "true" : "false") + "}";

    return out + "]}";
}

/// A setup's number from the field `setup`: four hexadecimal digits, not 0.
std::uint16_t setup_field(const Fields& fields) {
    const auto& text = fields.at("setup");
    if (text.size() != 4 || !number(text, 16))
        throw std::invalid_argument("Invalid setup number");

    return static_cast<std::uint16_t>(number(text, 16));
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
    // The setup whose notes `place` writes, or `places` reads: the loaded session's unless `setup` names one.
    std::optional<std::uint16_t> noted;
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
                   op == "devices" || op == "params" || op == "shared" || op == "schedule") {
            if (fields.size() != 1)
                throw std::invalid_argument("Unexpected fields");
        } else if (op == "live") {
            if (fields.size() != 2 || fields.at("since").size() > 10)
                throw std::invalid_argument("Unexpected fields");

            number(fields.at("since"), 10);
        } else if (op == "package") {
            // A game's package, as the root's library holds it.
            if (fields.size() != 2 || fields.at("id").size() != 16 || !number(fields.at("id"), 16))
                throw std::invalid_argument("Unexpected fields");
        } else if (op == "places") {
            if (fields.size() != 2)
                throw std::invalid_argument("Unexpected fields");

            noted = setup_field(fields);
        } else {
            // Per command, how many fields it has beside `op` and the three that say what was last seen of the root: `mac`,
            // `session` and `running`.
            static const std::map<std::string_view, std::size_t> commands = {
                {"start", 0}, {"pause", 0}, {"upload", 1}, {"create", 1}, {"install-package", 1},
                {"unlink", 1}, {"blink", 1}, {"place", 1}, {"nickname", 1}, {"link", 2}, {"param", 2},
                {"conflict", 3}, {"share", 4}, {"provision", 1}, {"correct", 2}, {"make-root", 0},
                {"next", 0}, {"skip", 1}, {"cancel", 1}, {"end", 1}};
            const auto found = commands.find(op);
            if (found == commands.end())
                throw std::invalid_argument("Unknown root command");

            // `place` may name the setup whose notes it writes, loaded or not; `start` and `pause` may say in how many
            // seconds they take effect.
            const bool named = op == "place" && fields.contains("setup");
            const bool later = (op == "start" || op == "pause") && fields.contains("in");
            // `end` may say how many seconds later the lasting event ends than it would; without, it ends now.
            const bool extended = op == "end" && fields.contains("extend");
            if (fields.size() != 4 + found->second + named + later + extended)
                throw std::invalid_argument("Unexpected fields");

            if (named)
                noted = setup_field(fields);

            for (const auto* key : {"mac", "session"}) {
                auto size = std::string_view(key) == "mac" ? 12u : 8u;
                if (fields.at(key).size() != size)
                    throw std::invalid_argument("Invalid identity");

                number(fields.at(key), 16);
            }

            if (fields.at("running") != "0" && fields.at("running") != "1")
                throw std::invalid_argument("Invalid running flag");

            if (op == "create") {
                if (fields.at("setup").size() != 4 || !number(fields.at("setup"), 16))
                    throw std::invalid_argument("Invalid setup number");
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

            // Scheduled from now, in decimal seconds: at most a day ahead.
            if (later) {
                const auto& in = fields.at("in");
                if (in.size() > 5 || number(in, 10) == 0 || number(in, 10) > 86400)
                    throw std::invalid_argument("Invalid delay");

                line = op + " +" + std::to_string(number(in, 10));
            }

            // A step of the schedule, or an entry of the timeline, by its number, decimal; the root takes it in hex.
            if (op == "skip" || op == "cancel") {
                const auto& n = fields.at(op == "skip" ? "step" : "entry");
                if (n.size() > 5)
                    throw std::invalid_argument("Invalid number");

                line = op + " " + hex(number(n, 10), 1);
            }

            // The lasting timeline event by its entry's number, decimal; `extend` decimal seconds, at most a day.
            if (op == "end") {
                const auto& n = fields.at("entry");
                if (n.size() > 5)
                    throw std::invalid_argument("Invalid number");

                line = "end " + hex(number(n, 10), 1);
                if (extended) {
                    const auto& by = fields.at("extend");
                    if (by.size() > 5 || number(by, 10) == 0 || number(by, 10) > 86400)
                        throw std::invalid_argument("Invalid extension");

                    line += " +" + std::to_string(number(by, 10));
                }
            }

            if (op == "provision") {
                const auto& on = fields.at("on");
                if (on != "0" && on != "1")
                    throw std::invalid_argument("Invalid provisioning flag");

                line = std::string("provision ") + (on == "1" ? "on" : "off");
            }

            // `values`: `<code>-<value>` by `_`, up to 16; a code may be `<code>.<key>`. Unescaped in a form.
            if (op == "correct") {
                if (fields.at("device").size() != 12)
                    throw std::invalid_argument("Invalid device");

                line = "correct " + hex(number(fields.at("device"), 16), 12);
                std::size_t count = 0;
                std::istringstream values(fields.at("values"));

                for (std::string value; std::getline(values, value, '_');) {
                    const auto dash = value.find('-');
                    const auto dot = value.find('.');
                    if (dash == std::string::npos || ++count > 16)
                        throw std::invalid_argument("Invalid values");

                    line += " " + std::to_string(param_number(value.substr(0, std::min(dash, dot))));

                    if (dot < dash)
                        line += ":" + std::to_string(param_number(value.substr(dot + 1, dash - dot - 1)));

                    line += " " + std::to_string(number(value.substr(dash + 1), 10));
                }

                if (count == 0)
                    throw std::invalid_argument("Invalid values");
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
                // A package of another format version than this page's cannot be read; nor installed on a root of it.
                if (const auto found = tet::package_format(bytes); found && *found != tet::format_version)
                    throw std::invalid_argument(format_refusal(*found, std::to_string(tet::format_version), "this page"));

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
    // A start or pause for later, which leaves the session as it runs now.
    const bool scheduled = (op == "start" || op == "pause") && fields.contains("in");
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

        // An ordinary device answers only its status, and becomes the root when the organizer agrees (`make-root`).
        if (!observed.root && op != "status" && op != "make-root")
            return fail(409, "Connected station is not a TET root");

        if ((op == "session" || op == "live" || op == "labels" || op == "devices" || op == "params" ||
             op == "shared" || op == "schedule") &&
            !observed.loaded())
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
            if (after.mac != observed.mac || after.session != observed.session)
                return fail(409, "Root changed during query; refresh");

            return {200, "{\"observed\":" + after.json() + (op == "live" ? "," + data : ",\"" + op + "\":" + data) + "}"};
        }

        // With the session's clock as the root read it after, for counting down.
        if (op == "schedule") {
            std::string data;
            try {
                data = schedule(*console_, budget_);
            } catch (const Refused& refused) {
                return fail(409, refused.what());
            }

            auto after = status(*console_);
            if (after.mac != observed.mac || after.session != observed.session)
                return fail(409, "Root changed during query; refresh");

            return {200, "{\"observed\":" + after.json() + ",\"schedule\":" + data.substr(0, data.size() - 1) +
                             ",\"time\":" + (after.time.empty() ? "null" : after.time) + "}}"};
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

        if (op == "package" || op == "places") {
            std::string data;
            if (op == "package") {
                const auto bytes = read_object(*console_, number(fields.at("id"), 16));
                try {
                    (void)tet::decode_package_index(bytes);
                } catch (const std::exception&) {
                    return fail(400, "That object is not a game's package");
                }

                data = ",\"artifact\":\"";
                for (const auto byte : bytes)
                    data += hex(byte, 2);

                data += '"';
            } else
                data = ",\"places\":" + places_json(*console_, *noted);

            if (status(*console_).mac != observed.mac)
                return fail(409, "Root changed during query; refresh");

            return {200, "{\"observed\":" + observed.json() + data + "}"};
        }

        // What a decision depends on: the root, its session and whether it runs. Not `seq`, which devices that join move,
        // so that a Pause is not refused while they do.
        if (fields.at("mac") != observed.mac || fields.at("session") != observed.session ||
            fields.at("running") != observed.running)
            return fail(409, "Root changed since observation. Refresh status before deciding again.");

        std::string object, warnings;
        if (op == "make-root") {
            // In place: the device starts its node again as the root, and answers once it is (docs/console.md). A root on
            // a computer whose radio is not there is told too: if its own board answers as an ordinary device, the
            // organizer agrees to make it the radio again.
            if (!observed.root || (observed.computer && !observed.linked))
                command(*console_, "root 1 now");

            acknowledged = true;
            auto after = status(*console_);
            if (after.mac != observed.mac || !after.root)
                throw std::runtime_error("The device did not become the root");

            return {200, "{\"acknowledged\":true,\"object\":\"\",\"observed\":" + after.json() + "}"};
        }

        if (op == "install-package" && observed.running == "1")
            return fail(409, "Pause the current session before installing a game package");

        if (op == "install-package" && observed.format != std::to_string(tet::format_version))
            return fail(409, format_refusal(tet::format_version, observed.format, "the root"));

        if (op == "upload" || op == "install-package") {
            object = hex(store(*console_, bytes));
            acknowledged = true;
        } else if (op == "create") {
            // A session stopped by a hard error still counts as running on the root, and only a new one ends it.
            if (observed.running == "1" && observed.error == "none")
                return fail(409, "Pause the current session before creating a session");

            // The setup must be on the root before a session of it begins.
            const auto setup = static_cast<std::uint16_t>(number(fields.at("setup"), 16));
            tet::decode_setup(read_object(*console_, tet::setup_id(setup)));
            if (!status(*console_).same(observed))
                return fail(409, "Root changed during creation preflight; refresh");

            object = hex(command(*console_, "create " + hex(setup, 4)), 8);
            acknowledged = true;
        } else if (noted) {
            object = hex(say(*console_, *noted, said, true));
            acknowledged = true;
        } else {
            if (!observed.loaded())
                return fail(409, "No session loaded");

            if (linking) {
                command(*console_, line);
            } else if (op == "param") {
                // It answers in decimal, with what it was told.
                if (const auto reply = console_->exchange(line); reply != "TET OK " + line)
                    refuse(reply, op);
            } else if (op == "provision" || op == "skip" || op == "cancel") {
                command(*console_, line);
            } else if (op == "next" || op == "end" || scheduled) {
                // `next`, `end`, and a scheduled start or pause: what it answers is the step done, the event's new
                // length in ms, or the entry's number.
                object = std::to_string(command(*console_, op == "next" ? op : line));
            } else if (op == "conflict" || op == "share" || op == "correct") {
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
                object = hex(say(*console_, current_setup(*console_), said, op == "place"));
            } else {
                command(*console_, op);
            }

            acknowledged = true;
        }

        // Only `create` begins a session.
        const bool made = op == "create";
        auto after = status(*console_);
        if (after.mac != observed.mac || (made && (after.session != object || after.running != "0")) ||
            ((linking || !said.empty() || op == "param" || op == "conflict" || op == "share" || op == "correct" ||
              op == "next" || op == "skip" || op == "cancel" || op == "end" || scheduled) &&
             after.session != observed.session) ||
            (op == "provision" && (after.session != observed.session || after.provisioning != fields.at("on"))) ||
            ((op == "start" || op == "pause") && !scheduled &&
             (after.session != observed.session || after.running != (op == "start" ? "1" : "0"))))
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
