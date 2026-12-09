#include "bricks/admin/core.hpp"
#include "bricks/tet/device_identifier.hpp"
#include "bricks/tet/objects.hpp"
#include "bricks/tet/sha256.hpp"
#include <iomanip>
#include <algorithm>
#include <charconv>
#include <cctype>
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

int digit(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';

    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;

    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;

    throw std::runtime_error("Invalid hexadecimal escape");
}

std::string decode(std::string_view s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '+')
            out += ' ';
        else if (s[i] == '%') {
            if (i + 2 >= s.size())
                throw std::runtime_error("Incomplete escape");

            out += char(digit(s[i + 1]) * 16 + digit(s[i + 2]));
            i += 2;
        } else
            out += s[i];
    }

    return out;
}

Fields form(std::string_view s) {
    if (s.size() > 16384)
        throw std::runtime_error("Command too large");

    Fields fields;
    while (!s.empty()) {
        auto end = s.find('&');
        auto item = s.substr(0, end);
        auto eq = item.find('=');
        if (eq == std::string_view::npos ||
            !fields.emplace(decode(item.substr(0, eq)), decode(item.substr(eq + 1))).second)
            throw std::runtime_error("Invalid or repeated field");

        if (end == std::string_view::npos)
            break;

        s.remove_prefix(end + 1);
    }

    return fields;
}

std::uint32_t number(std::string_view s) {
    std::uint32_t n = 0;
    auto [p, e] = std::from_chars(s.data(), s.data() + s.size(), n);
    if (e != std::errc{} || p != s.data() + s.size() || s.empty())
        throw std::runtime_error("Expected unsigned 32-bit number");

    return n;
}

void text(std::string_view s, std::size_t max = 96) {
    if (s.empty() || s.size() > max)
        throw std::runtime_error("Text is empty or exceeds its byte limit");

    for (std::size_t i = 0; i < s.size();) {
        auto first = static_cast<unsigned char>(s[i++]);
        if (first < 32 || first == 127)
            throw std::runtime_error("Control characters are not allowed");

        if (first < 128)
            continue;

        unsigned count = first >= 0xc2 && first <= 0xdf   ? 1
                         : first >= 0xe0 && first <= 0xef ? 2
                         : first >= 0xf0 && first <= 0xf4 ? 3
                                                          : 0;
        if (!count || i + count > s.size())
            throw std::runtime_error("Invalid UTF-8 text");

        unsigned code = first & ((1u << (6 - count)) - 1);
        for (unsigned n = 0; n < count; ++n) {
            auto c = static_cast<unsigned char>(s[i++]);
            if ((c & 0xc0) != 0x80)
                throw std::runtime_error("Invalid UTF-8 text");

            code = (code << 6) | (c & 0x3f);
        }

        if ((count == 1 && code < 0x80) || (count == 2 && code < 0x800) || (count == 3 && code < 0x10000) ||
            (code >= 0xd800 && code <= 0xdfff) || code > 0x10ffff || (code >= 0x80 && code <= 0x9f))
            throw std::runtime_error("Invalid UTF-8 text");
    }
}

std::uint32_t checksum(std::string_view s);

/// TET's stable setup key of a value name: FNV-1a of `tet.setup:` and the name, with the high bit set.
class Keys {
  public:
    /// Parses one `key=value` token into `values`, refusing a repeated key, a hash collision or a 65th value.
    void add(std::string_view token, std::vector<bricks::tet::Setup::Value>& values) {
        auto eq = token.find('=');
        if (eq == std::string_view::npos)
            throw std::runtime_error("Setup values use key=unsigned-number; a device declares its class itself");

        std::string name(token.substr(0, eq));
        text(name, 64);
        auto key = checksum("tet.setup:" + name) | 0x80000000u;
        if (std::any_of(values.begin(), values.end(), [&](auto& v) { return v.key == key; }) ||
            (m_names.contains(key) && m_names[key] != name))
            throw std::runtime_error("Duplicate setup key or stable-key hash collision");

        m_names[key] = name;
        if (values.size() == bricks::tet::Setup::max_values)
            throw std::runtime_error("More than 64 setup values for one device or card row");

        values.push_back({key, number(token.substr(eq + 1))});
    }

  private:
    // Detects hash collisions across the entire setup as well as duplicate names in a row.
    std::map<std::uint32_t, std::string> m_names;
};

std::uint64_t mac_digits(std::string_view digits) {
    if (digits.size() != 12)
        throw std::runtime_error("A MAC or card UID has 12 hexadecimal digits");

    std::uint64_t address = 0;
    for (char c : digits)
        address = address * 16 + digit(c);

    return address;
}

void sort_values(std::vector<bricks::tet::Setup::Value>& values) {
    std::sort(values.begin(), values.end(), [](auto& a, auto& b) { return a.key < b.key; });
}

/**
 * One device row, `MAC|name=NAME [class] [key=value ...]`: the device whose MAC or persistent name it names plays the
 * class, else the one it declares, with the values (tet/docs/distribution.md#setup).
 */
bricks::tet::Setup::Row device_row(std::istringstream& row, const std::string& first, Keys& keys) {
    using Row = bricks::tet::Setup::Row;
    Row device;
    if (first.starts_with("name=")) {
        device.match = Row::name_match;
        device.name = first.substr(5);
        // TET refuses any other name at deployment (`validate_setup`); refusing it here keeps the draft deployable.
        if (device.name.empty() || !bricks::tet::valid_device_identifier(device.name))
            throw std::runtime_error("A device row's name= is 1 to 12 ASCII letters, digits, '-' or '_'");
    } else {
        device.match = Row::mac_match;
        device.id = mac_digits(first);
        if (!device.id || device.id == 0xffffffffffffULL)
            throw std::runtime_error("A device row names a MAC other than 000000000000 and ffffffffffff");
    }

    std::string token;
    while (row >> token) {
        if (token.find('=') != std::string::npos)
            keys.add(token, device.values);
        else if (device.class_name.empty() && device.values.empty()) {
            text(token, 64);
            device.class_name = token;
        } else
            throw std::runtime_error("A device row names its class before its values, at most once");
    }

    sort_values(device.values);
    return device;
}

/**
 * One card row, `[uid=UID] [colour=N] [marking=N] class [key=value ...]`: the match tokens before the class word, the
 * values after it (tet/docs/guests.md#provisioning). A row matches by UID alone or by colour and/or marking.
 */
bricks::tet::Setup::Row card_row(std::istringstream& row, std::string first, Keys& keys) {
    using Row = bricks::tet::Setup::Row;
    Row card;
    std::string token = std::move(first);
    while (token.find('=') != std::string::npos) {
        auto eq = token.find('=');
        auto name = token.substr(0, eq);
        auto value = std::string_view(token).substr(eq + 1);
        auto bit = name == "uid"       ? Row::uid_match
                   : name == "colour"  ? Row::colour_match
                   : name == "marking" ? Row::marking_match
                                       : 0;
        if (!bit || (card.match & bit))
            throw std::runtime_error("A card row starts with uid=, colour= or marking=, each at most once");

        card.match |= bit;
        if (bit == Row::uid_match)
            card.id = mac_digits(value);
        else {
            auto n = number(value);
            if (n > (bit == Row::colour_match ? 0xffu : 0xffffu))
                throw std::runtime_error("A card colour fits 0-255 and a marking 0-65535");

            if (bit == Row::colour_match)
                card.colour = static_cast<std::uint8_t>(n);
            else
                card.marking = static_cast<std::uint16_t>(n);
        }

        if (!(row >> token))
            throw std::runtime_error("A card row names a class after its match");
    }

    if (!card.match || ((card.match & Row::uid_match) && card.match != Row::uid_match))
        throw std::runtime_error("A card row matches by uid= alone or by colour= and/or marking=");

    text(token, 64);
    card.class_name = token;
    while (row >> token)
        keys.add(token, card.values);

    sort_values(card.values);
    return card;
}

/**
 * The TET setup of `s`: its device rows, then its card rows in their order, which a host tries them in
 * (tet/docs/guests.md#provisioning), and the game's values.
 */
bricks::tet::Setup deployment_setup(const Setup& s) {
    using Row = bricks::tet::Setup::Row;
    text(s.id, 32);
    text(s.name);
    text(s.game, 64);
    if (s.assignments.size() > 4096 || s.cards.size() > 4096 || s.info.size() > 4096)
        throw std::runtime_error("Device rows, card rows or game values too large");

    bricks::tet::Setup result{.name = s.name, .revision = s.revision, .game = s.game};
    Keys keys;
    std::istringstream info(s.info);
    for (std::string token; info >> token;)
        keys.add(token, result.info);

    sort_values(result.info);

    std::istringstream input(s.assignments);
    std::string line;
    std::set<std::uint64_t> macs;
    std::set<std::string> names;
    while (std::getline(input, line)) {
        std::istringstream row(line);
        std::string first;
        if (!(row >> first))
            continue;

        auto device = device_row(row, first, keys);
        if (device.match == Row::mac_match ? !macs.insert(device.id).second : !names.insert(device.name).second)
            throw std::runtime_error("A device MAC or name is listed twice");

        if (macs.size() + names.size() > 32)
            throw std::runtime_error("More than 32 device rows");

        result.rows.push_back(std::move(device));
    }

    std::istringstream card_input(s.cards);
    std::set<std::uint64_t> uids;
    std::size_t cards = 0;
    while (std::getline(card_input, line)) {
        std::istringstream row(line);
        std::string first;
        if (!(row >> first))
            continue;

        auto card = card_row(row, first, keys);
        if ((card.match & Row::uid_match) && !uids.insert(card.id).second)
            throw std::runtime_error("A card UID is listed twice");

        if (++cards > 32)
            throw std::runtime_error("More than 32 card rows");

        result.rows.push_back(std::move(card));
    }

    return result;
}

void setup_valid(const Setup& s) {
    (void)deployment_setup(s);
}

std::string artifact(const Setup& s) {
    auto setup = deployment_setup(s);
    if (std::none_of(setup.rows.begin(), setup.rows.end(), [](const auto& row) { return row.device(); }))
        throw std::runtime_error("Assign devices before exporting a setup");

    const auto bytes = bricks::tet::encode(setup);
    // Use TET's actual decoder as a final structural check, never a parallel wire implementation.
    (void)bricks::tet::decode_setup(bytes);
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    for (auto byte : bytes) {
        result += hex[byte >> 4];
        result += hex[byte & 15];
    }

    return result;
}

void put(std::string& out, std::uint32_t n) {
    for (int i = 0; i < 4; i++)
        out += char(n >> (i * 8));
}

void put(std::string& out, const std::string& s) {
    put(out, static_cast<std::uint32_t>(s.size()));
    out += s;
}

void put(std::string& out, const Setup& s) {
    put(out, s.id);
    put(out, s.name);
    put(out, s.game);
    put(out, s.assignments);
    put(out, s.cards);
    put(out, s.revision);
    put(out, s.info);
}

std::uint32_t checksum(std::string_view s) {
    std::uint32_t h = 2166136261u;
    for (unsigned char c : s) {
        h ^= c;
        h *= 16777619u;
    }

    return h;
}

/**
 * An assignment row of a workspace before BADMIN04, `MAC class [key=value ...]`, without its class: a TET setup no
 * longer carries one, as a device declares its class itself when it joins (tet/docs/distribution.md#joining).
 */
std::string without_classes(const std::string& assignments) {
    std::istringstream input(assignments);
    std::string line, result;
    while (std::getline(input, line)) {
        std::istringstream row(line);
        std::vector<std::string> tokens;
        for (std::string token; row >> token;)
            tokens.push_back(token);

        if (tokens.size() > 1 && tokens[1].find('=') == std::string::npos)
            tokens.erase(tokens.begin() + 1);

        for (std::size_t i = 0; i < tokens.size(); ++i)
            result += (i ? " " : result.empty() ? "" : "\n") + tokens[i];
    }

    return result;
}

struct Reader {
    std::string_view bytes;
    bool legacy = false;  ///< BADMIN01: setups have no revision.
    bool classes = false; ///< Before BADMIN04: assignment rows name a class.
    bool cards = false;   ///< From BADMIN05: setups have card rows.
    bool info = false;    ///< From BADMIN06: setups have game values.
    std::uint32_t n() {
        if (bytes.size() < 4)
            throw std::runtime_error("Truncated workspace");

        std::uint32_t n = 0;
        for (int i = 0; i < 4; i++)
            n |= std::uint32_t(static_cast<unsigned char>(bytes[i])) << (8 * i);

        bytes.remove_prefix(4);
        return n;
    }

    std::string str() {
        auto size = n();
        if (size > 4096 || size > bytes.size())
            throw std::runtime_error("Invalid workspace field");

        std::string s(bytes.substr(0, size));
        bytes.remove_prefix(size);
        return s;
    }

    Setup setup() {
        Setup s{str(), str(), str(), str()};
        if (cards)
            s.cards = str();

        if (!legacy)
            s.revision = n();

        if (info)
            s.info = str();

        if (classes)
            s.assignments = without_classes(s.assignments);

        setup_valid(s);
        return s;
    }
};
void identity(std::string_view value, std::size_t length) {
    if (value.size() != length || value.find_first_not_of("0123456789abcdef") != std::string_view::npos ||
        value.find_first_not_of('0') == std::string_view::npos)
        throw std::runtime_error("Invalid runtime identity");
}

std::string object_hex(std::uint64_t id, unsigned width = 16) {
    std::ostringstream out;
    out << std::hex << std::setfill('0') << std::setw(width) << id;
    return out.str();
}

void association_valid(const Association& a) {
    identity(a.root, 12);
    for (const auto* id : {&a.session, &a.run, &a.game, &a.setup})
        identity(*id, 16);
}

std::string pack(const State& state) {
    std::string raw = "BADMIN06";
    put(raw, state.revision);
    put(raw, state.next_id);
    put(raw, static_cast<std::uint32_t>(state.setups.size()));
    for (auto& s : state.setups)
        put(raw, s);

    put(raw, static_cast<std::uint32_t>(state.sessions.size()));
    for (auto& s : state.sessions) {
        put(raw, s.id);
        put(raw, s.name);
        put(raw, s.seed);
        put(raw, s.setup);
        put(raw, static_cast<std::uint32_t>(s.associations.size()));
        for (const auto& a : s.associations) {
            put(raw, a.root);
            put(raw, a.session);
            put(raw, a.run);
            put(raw, a.game);
            put(raw, a.setup);
        }
    }

    put(raw, checksum(raw));
    if (raw.size() > 65536)
        throw std::runtime_error("Workspace capacity reached (64 KiB)");

    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(raw.size() * 2);
    for (unsigned char c : raw) {
        result += hex[c >> 4];
        result += hex[c & 15];
    }

    return result;
}

State unpack(std::string_view snapshot) {
    State state;
    if (snapshot.empty())
        return state;

    if (snapshot.size() > 131072 || snapshot.size() % 2)
        throw std::runtime_error("Invalid workspace size");

    std::string raw;
    for (std::size_t i = 0; i < snapshot.size(); i += 2)
        raw += char(digit(snapshot[i]) * 16 + digit(snapshot[i + 1]));

    const auto format = raw.substr(0, std::min<std::size_t>(raw.size(), 8));
    const auto version = format.starts_with("BADMIN0") ? format.back() - '0' : 0;
    if (raw.size() < 24 || version < 1 || version > 6)
        throw std::runtime_error("Unsupported workspace format");

    Reader check{std::string_view(raw).substr(raw.size() - 4)};
    if (check.n() != checksum(std::string_view(raw).substr(0, raw.size() - 4)))
        throw std::runtime_error("Workspace checksum mismatch");

    Reader r{std::string_view(raw).substr(8, raw.size() - 12), version == 1, version < 4, version >= 5, version >= 6};
    state.revision = r.n();
    state.next_id = r.n();
    auto count = r.n();
    if (count > 16 || !state.next_id)
        throw std::runtime_error("Invalid workspace limits");

    std::set<std::string> ids;
    while (count--) {
        auto s = r.setup();
        if (!ids.insert(s.id).second)
            throw std::runtime_error("Duplicate setup");

        state.setups.push_back(s);
    }

    count = r.n();
    if (count > 32)
        throw std::runtime_error("Too many sessions");
    while (count--) {
        Session s{r.str(), r.str(), r.str(), r.setup(), {}};
        text(s.id, 32);
        text(s.name);
        number(s.seed);
        if (!ids.insert(s.id).second)
            throw std::runtime_error("Duplicate session");

        if (version >= 3) {
            auto associations = r.n();
            if (associations > 16)
                throw std::runtime_error("Too many runtime associations");
            while (associations--) {
                Association a{r.str(), r.str(), r.str(), r.str(), r.str()};
                association_valid(a);
                s.associations.push_back(a);
            }
        }

        state.sessions.push_back(s);
    }

    if (!r.bytes.empty())
        throw std::runtime_error("Trailing workspace bytes");

    return state;
}

std::string json(const Setup& s) {
    return "{\"id\":" + quote(s.id) + ",\"name\":" + quote(s.name) + ",\"game\":" + quote(s.game) +
           ",\"assignments\":" + quote(s.assignments) + ",\"cards\":" + quote(s.cards) + ",\"info\":" + quote(s.info) +
           ",\"revision\":" + std::to_string(s.revision) + "}";
}

std::string json(const State& state) {
    std::string out = "{\"revision\":" + std::to_string(state.revision) + ",\"setups\":[";
    bool first = true;
    for (auto& s : state.setups) {
        if (!first)
            out += ',';

        first = false;
        out += json(s);
    }

    out += "],\"sessions\":[";
    first = true;
    for (auto& s : state.sessions) {
        if (!first)
            out += ',';

        first = false;
        out += "{\"id\":" + quote(s.id) + ",\"name\":" + quote(s.name) + ",\"seed\":" + quote(s.seed) +
               ",\"status\":\"draft\",\"setup\":" + json(s.setup) + ",\"associations\":[";
        bool first_association = true;
        for (const auto& a : s.associations) {
            if (!first_association)
                out += ',';

            first_association = false;
            out += "{\"root\":" + quote(a.root) + ",\"session\":" + quote(a.session) + ",\"run\":" + quote(a.run) +
                   ",\"game\":" + quote(a.game) + ",\"setup\":" + quote(a.setup) + "}";
        }

        out += "]}";
    }

    return out + "]}";
}
} // namespace
Result execute(std::string_view snapshot, std::string_view command) {
    Result result;
    State state;
    try {
        state = unpack(snapshot);
    } catch (const std::exception& e) {
        result.status = 500;
        result.error = e.what();
        return result;
    }

    try {
        auto f = form(command);
        auto op = f.at("op");
        if (op == "list") {
            if (f.size() != 1)
                throw std::runtime_error("Unexpected fields");

            result.body = json(state);
            return result;
        }

        if (number(f.at("revision")) != state.revision) {
            result.status = 409;
            result.error = "Workspace changed. Reload before saving.";
            return result;
        }

        if (op == "export-setup" || op == "export-session-setup") {
            if (f.size() != 3)
                throw std::runtime_error("Unexpected fields");

            const Setup* selected = nullptr;
            if (op == "export-setup") {
                for (const auto& setup : state.setups)
                    if (setup.id == f.at("id"))
                        selected = &setup;
            } else {
                for (const auto& session : state.sessions)
                    if (session.id == f.at("id"))
                        selected = &session.setup;
            }

            if (!selected)
                throw std::runtime_error("Unknown setup or session");

            result.artifact = artifact(*selected);
            result.body = json(state);
            return result;
        }

        if (state.revision == UINT32_MAX || state.next_id == UINT32_MAX)
            throw std::runtime_error("Workspace counter exhausted");

        if (op == "save-setup") {
            // Card rows and game values are optional: a setup saved without them has none.
            if (f.size() != 6u + f.contains("cards") + f.contains("info"))
                throw std::runtime_error("Unexpected fields");

            Setup s{f.at("id"),
                    f.at("name"),
                    f.at("game"),
                    f.at("assignments"),
                    f.contains("cards") ? f.at("cards") : "",
                    0,
                    f.contains("info") ? f.at("info") : ""};
            if (s.id.empty()) {
                if (state.setups.size() == 16)
                    throw std::runtime_error("Setup limit reached");

                s.id = "setup-" + std::to_string(state.next_id++);
                setup_valid(s);
                state.setups.push_back(s);
            } else {
                setup_valid(s);
                auto it =
                    std::find_if(state.setups.begin(), state.setups.end(), [&](auto& old) { return old.id == s.id; });
                if (it == state.setups.end())
                    throw std::runtime_error("Unknown setup");

                if (it->revision == UINT32_MAX)
                    throw std::runtime_error("Setup revision exhausted");

                s.revision = it->revision + 1;
                *it = s;
            }
        } else if (op == "record-session") {
            if (f.size() != 6)
                throw std::runtime_error("Unexpected association fields");

            auto it = std::find_if(state.sessions.begin(), state.sessions.end(),
                                   [&](const auto& s) { return s.id == f.at("id"); });
            if (it == state.sessions.end())
                throw std::runtime_error("Unknown draft");

            const auto& encoded = f.at("artifact");
            if (encoded.empty() || encoded.size() > 4096 || encoded.size() % 2)
                throw std::runtime_error("Invalid session artifact");

            std::vector<std::uint8_t> bytes;
            for (std::size_t i = 0; i < encoded.size(); i += 2)
                bytes.push_back(digit(encoded[i]) * 16 + digit(encoded[i + 1]));

            const auto runtime = bricks::tet::decode_session(bytes);
            auto frozen_hex = artifact(it->setup);
            std::vector<std::uint8_t> frozen;
            for (std::size_t i = 0; i < frozen_hex.size(); i += 2)
                frozen.push_back(digit(frozen_hex[i]) * 16 + digit(frozen_hex[i + 1]));

            if (runtime.setup != bricks::tet::object_id(frozen) || object_hex(runtime.root, 12) != f.at("root"))
                throw std::runtime_error("Runtime session does not match the draft setup and observed root");

            Association a{f.at("root"), object_hex(bricks::tet::object_id(bytes)), f.at("run"),
                          object_hex(runtime.game), object_hex(runtime.setup)};
            association_valid(a);
            for (const auto& old : it->associations)
                if (old.root == a.root && old.session == a.session && old.run == a.run) {
                    result.body = json(state);
                    return result;
                }

            if (it->associations.size() == 16)
                throw std::runtime_error("Draft runtime history limit reached");

            it->associations.push_back(a);
        } else if (op == "create-session") {
            if (f.size() != 5 || state.sessions.size() == 32)
                throw std::runtime_error("Invalid fields or session limit reached");

            text(f.at("name"));
            number(f.at("seed"));
            auto it =
                std::find_if(state.setups.begin(), state.setups.end(), [&](auto& s) { return s.id == f.at("setup"); });
            if (it == state.setups.end())
                throw std::runtime_error("Select an existing setup");

            if (it->assignments.find_first_not_of(" \r\n\t") == std::string::npos)
                throw std::runtime_error("Assign devices before creating a session");

            state.sessions.push_back(
                {"session-" + std::to_string(state.next_id++), f.at("name"), f.at("seed"), *it, {}});
        } else
            throw std::runtime_error("Unknown operation");
        ++state.revision;
        result.snapshot = pack(state);
        result.body = json(state);
        result.changed = true;
    } catch (const std::out_of_range&) {
        result.status = 400;
        result.error = "Missing command field";
    } catch (const std::exception& e) {
        result.status = 400;
        result.error = e.what();
    }

    return result;
}

std::string response(const Result& r) {
    return "{\"status\":" + std::to_string(r.status) + ",\"changed\":" + (r.changed ? "true" : "false") +
           ",\"snapshot\":" + quote(r.snapshot) + ",\"error\":" + quote(r.error) +
           ",\"artifact\":" + quote(r.artifact) + ",\"state\":" + (r.body.empty() ? "null" : r.body) + "}";
}
} // namespace bricks::admin
extern "C" const char* admin_execute(const char* snapshot, const char* command) {
    static std::string output;
    output = bricks::admin::response(bricks::admin::execute(snapshot, command));
    return output.c_str();
}
