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
#include <span>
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
    if (s.size() > command_limit)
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

    /// Parses one game-wide token: `key=value`, or `key=Name,Name,...`, a list of names for `setup.names`.
    void add(std::string_view token, bricks::tet::Setup& setup) {
        const auto eq = token.find('=');
        const auto value = eq == std::string_view::npos ? std::string_view{} : token.substr(eq + 1);

        if (value.empty() || std::all_of(value.begin(), value.end(), [](char c) { return c >= '0' && c <= '9'; })) {
            add(token, setup.info);
            return;
        }

        std::vector<bricks::tet::Setup::Value> named;
        add(std::string(token.substr(0, eq + 1)) + "0", named);
        const auto key = named[0].key;

        if (std::ranges::any_of(setup.info, [&](auto& v) { return v.key == key; }) ||
            std::ranges::any_of(setup.names, [&](auto& list) { return list.key == key; }))
            throw std::runtime_error("Duplicate setup key or stable-key hash collision");

        auto& list = setup.names.emplace_back(bricks::tet::Setup::Names{.key = key});

        for (std::size_t begin = 0; begin <= value.size();) {
            const auto end = std::min(value.find(',', begin), value.size());
            std::string name(value.substr(begin, end - begin));
            text(name, bricks::tet::Setup::max_text);
            list.names.push_back(std::move(name));
            begin = end + 1;
        }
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

/// Reads `colour=N` and `marking=N` words from `token` on into `row`, each at most once; leaves `token` at the next word.
void marker_words(std::istringstream& words, std::string& token, bricks::tet::Setup::Row& row, std::uint8_t also) {
    using Row = bricks::tet::Setup::Row;
    while (token.starts_with("colour=") || token.starts_with("marking=")) {
        const auto colour = token.starts_with("colour=");
        const auto bit = colour ? Row::colour_match : Row::marking_match;
        if (row.match & bit)
            throw std::runtime_error("A row has colour= and marking= each at most once");

        const auto n = number(std::string_view(token).substr(colour ? 7 : 8));
        if (n > (colour ? 0xffu : 0xffffu))
            throw std::runtime_error("A colour fits 0-255 and a marking 0-65535");

        row.match |= bit | also;
        if (colour)
            row.colour = static_cast<std::uint8_t>(n);
        else
            row.marking = static_cast<std::uint16_t>(n);

        if (!(words >> token))
            throw std::runtime_error("A row by colour or marking names a class after them");
    }
}

/**
 * One device row, `MAC|name=NAME [class] [key=value ...]`: the device whose MAC or persistent name it names plays the
 * class, else the one it declares, with the values (docs/storage.md). Or `[colour=N] [marking=N] class [key=value ...]`:
 * the devices of that colour and/or marking play the class. Or `manual[=MIN-[MAX]] class [key=value ...]`: the class
 * expects MIN to MAX devices (1 and any without them) that the organizer links by hand, which take the values; the counts
 * are the admin page's alone, for its warnings, and do not reach the setup (docs/setups.md).
 */
bricks::tet::Setup::Row device_row(std::istringstream& row, const std::string& first, Keys& keys) {
    using Row = bricks::tet::Setup::Row;
    Row device;
    if (first.starts_with("colour=") || first.starts_with("marking=")) {
        auto token = first;
        marker_words(row, token, device, Row::device_marker);
        if (((device.match & Row::colour_match) && !device.colour) || ((device.match & Row::marking_match) && !device.marking))
            throw std::runtime_error("A device row names colour and marking from 1: 0 is a device's default, never given");

        if (token.find('=') != std::string::npos)
            throw std::runtime_error("A row by colour or marking names a class after them");

        text(token, 64);
        device.class_name = token;
        while (row >> token)
            keys.add(token, device.values);

        sort_values(device.values);
        return device;
    }

    if (first == "manual" || first.starts_with("manual=")) {
        if (first != "manual") {
            const auto counts = std::string_view(first).substr(7);
            const auto dash = counts.find('-');
            if (dash == std::string_view::npos || !dash)
                throw std::runtime_error("A manual row's counts are manual=MIN-MAX or manual=MIN-");

            const auto max = counts.substr(dash + 1);
            if (!max.empty() && number(max) < number(counts.substr(0, dash)))
                throw std::runtime_error("A manual row's MIN is at most its MAX");
        }

        if (!(row >> device.class_name) || device.class_name.find('=') != std::string::npos)
            throw std::runtime_error("A manual row names its class: manual CLASS [key=value ...]");

        text(device.class_name, 64);
        device.match = Row::manual_match;
        std::string token;
        while (row >> token)
            keys.add(token, device.values);

        sort_values(device.values);
        return device;
    }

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
 * values after it (docs/cards.md). A row matches by UID alone or by colour and/or marking.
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
 * (docs/cards.md), and the game's values.
 */
bricks::tet::Setup deployment_setup(const Setup& s) {
    using Row = bricks::tet::Setup::Row;
    text(s.id, 32);
    text(s.name);
    text(s.game, 64);
    if (s.assignments.size() > 4096 || s.cards.size() > 4096 || s.info.size() > 4096)
        throw std::runtime_error("Device rows, card rows or game values too large");

    if (!s.number)
        throw std::runtime_error("A setup's number is from 1 to 65535");

    bricks::tet::Setup result{.number = s.number, .name = s.name, .game = s.game};
    Keys keys;
    std::istringstream info(s.info);
    for (std::string token; info >> token;)
        keys.add(token, result);

    sort_values(result.info);
    std::sort(result.names.begin(), result.names.end(), [](auto& a, auto& b) { return a.key < b.key; });

    std::istringstream input(s.assignments);
    std::string line;
    std::set<std::uint64_t> macs;
    std::set<std::string> names, manual;
    std::size_t marked = 0;
    while (std::getline(input, line)) {
        std::istringstream row(line);
        std::string first;
        if (!(row >> first))
            continue;

        auto device = device_row(row, first, keys);
        if (device.match == Row::manual_match) {
            if (!manual.insert(device.class_name).second)
                throw std::runtime_error("A class is linked by hand twice");

            result.rows.push_back(std::move(device));
            continue;
        }

        if (device.match & Row::device_marker)
            ++marked;
        else if (device.match == Row::mac_match ? !macs.insert(device.id).second : !names.insert(device.name).second)
            throw std::runtime_error("A device MAC or name is listed twice");

        if (macs.size() + names.size() + marked > 32)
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
    const auto bytes = bricks::tet::encode(deployment_setup(s));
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
    put(out, std::uint32_t{s.number});
    put(out, s.icons);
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
 * longer carries one, as a device declares its class itself when it joins (docs/sessions.md).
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

constexpr std::size_t max_icons_bytes = 4096;

/// Map icons (docs/admin.md#map-icons): lines of a device's MAC (12 lowercase hexadecimal digits), an icon's name (1 to 16
/// lowercase letters, from the page's set) and a colour (`#` and 6 hexadecimal digits), each device at most once.
void icons_valid(std::string_view icons) {
    if (icons.size() > max_icons_bytes)
        throw std::runtime_error("Map icons exceed 4096 bytes");

    std::set<std::string> devices;
    std::istringstream input{std::string(icons)};
    for (std::string line; std::getline(input, line);) {
        std::istringstream row(line);
        std::string mac, icon, colour, more;
        if (!(row >> mac))
            continue;

        const auto lower_hex = [](std::string_view s) {
            return s.find_first_not_of("0123456789abcdef") == std::string_view::npos;
        };
        const auto letters = [](std::string_view s) {
            return std::all_of(s.begin(), s.end(), [](char c) { return c >= 'a' && c <= 'z'; });
        };

        if (!(row >> icon >> colour) || row >> more || mac.size() != 12 || !lower_hex(mac) || icon.empty() ||
            icon.size() > 16 || !letters(icon) || colour.size() != 7 || colour[0] != '#' ||
            !lower_hex(std::string_view(colour).substr(1)))
            throw std::runtime_error("A map icon row is MAC ICON #rrggbb");

        if (!devices.insert(mac).second)
            throw std::runtime_error("A device has one map icon");
    }
}

struct Reader {
    std::string_view bytes;
    bool legacy = false;  ///< BADMIN01: setups have no revision.
    bool classes = false; ///< Before BADMIN04: assignment rows name a class.
    bool cards = false;   ///< From BADMIN05: setups have card rows.
    bool info = false;    ///< From BADMIN06: setups have game values.
    bool map = false;     ///< From BADMIN07: the workspace ends with its maps and names tables.
    bool placements = false; ///< BADMIN07: maps have placements, which are in the setups on the root now.
    bool numbers = false;    ///< From BADMIN09: setups have numbers, and sessions on a root are numbered.
    bool icons = false;      ///< From BADMIN10: setups have map icons.
    std::uint32_t n() {
        if (bytes.size() < 4)
            throw std::runtime_error("Truncated workspace");

        std::uint32_t n = 0;
        for (int i = 0; i < 4; i++)
            n |= std::uint32_t(static_cast<unsigned char>(bytes[i])) << (8 * i);

        bytes.remove_prefix(4);
        return n;
    }

    std::string str(std::size_t limit = 4096) {
        auto size = n();
        if (size > limit || size > bytes.size())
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

        if (numbers) {
            const auto number = n();
            if (number > 0xffff)
                throw std::runtime_error("Invalid setup number");

            s.number = static_cast<std::uint16_t>(number);
        }

        if (icons) {
            s.icons = str();
            icons_valid(s.icons);
        }

        if (classes)
            s.assignments = without_classes(s.assignments);

        if (numbers)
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
    identity(a.session, 8);
    identity(a.game, 16);
    identity(a.setup, 4);
}

std::vector<std::uint8_t> unhex(std::string_view text) {
    if (text.size() % 2)
        throw std::runtime_error("Invalid hexadecimal value");

    std::vector<std::uint8_t> out;
    for (std::size_t i = 0; i < text.size(); i += 2)
        out.push_back(digit(text[i]) * 16 + digit(text[i + 1]));

    return out;
}

constexpr std::size_t max_image_bytes = 32768;

/// The background image's media types: what a browser shows in an `<img>`, raster only (no scripts in SVG).
bool image_type(std::string_view type) {
    return type == "image/png" || type == "image/jpeg" || type == "image/webp";
}

constexpr std::size_t max_maps = 8;
constexpr std::size_t max_names = 8;
constexpr std::size_t max_names_bytes = 16384;

void map_valid(const Map& map) {
    if (map.id.size() > 32 || !map.id.starts_with("map-"))
        throw std::runtime_error("Invalid map id");

    text(map.name);
    if (map.image.size() > max_image_bytes || map.image.empty() != map.image_type.empty() ||
        (!map.image.empty() && !image_type(map.image_type)))
        throw std::runtime_error("Background image must be PNG, JPEG or WebP of at most 32 KiB");
}

/**
 * A build's names table (`names.txt`, docs/compiler.md): `TETNAMES1 SHA256` of its package, then
 * `class INDEX NAME`, `value INDEX CODE NAME`, `param INDEX CODE KIND`, `label INDEX CODE VALUE LABEL`,
 * `event INDEX CODE NAME` and `shared NUMBER NAME` lines. Returns the game's object id,
 * the digest's first 16 hex digits.
 */
std::string names_game(std::string_view names) {
    if (names.empty() || names.size() > max_names_bytes)
        throw std::runtime_error("A names table is 1 to 16384 bytes");

    std::string game;
    std::size_t lines = 0;
    for (std::size_t start = 0; start < names.size();) {
        auto end = names.find('\n', start);
        if (end == std::string_view::npos)
            end = names.size();

        auto line = names.substr(start, end - start);
        start = end + 1;
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);

        if (line.empty())
            continue;

        if (++lines > 4096)
            throw std::runtime_error("A names table has at most 4096 lines");

        std::vector<std::string_view> words;
        for (std::size_t at = 0; at <= line.size() && words.size() < 4;) {
            const auto space = line.find(' ', at);
            words.push_back(line.substr(at, space == std::string_view::npos ? std::string_view::npos : space - at));
            if (space == std::string_view::npos)
                break;

            at = space + 1;
            if (words.size() == 4)
                words.push_back(line.substr(at)); // a label is the rest of the line
        }

        if (game.empty()) {
            if (words.size() != 2 || words[0] != "TETNAMES1" || words[1].size() != 64 ||
                words[1].find_first_not_of("0123456789abcdef") != std::string_view::npos)
                throw std::runtime_error("A names table starts with TETNAMES1 and its package's SHA-256");

            game = std::string(words[1].substr(0, 16));
            continue;
        }

        const auto kind = words[0];
        const std::size_t expected = kind == "class" || kind == "shared"                       ? 3
                                     : kind == "value" || kind == "param" || kind == "event" ? 4
                                     : kind == "label"                                       ? 5
                                                                                             : 0;
        if (!expected || words.size() != expected)
            throw std::runtime_error("A names table line is class, value, param, label, event or shared");

        if (number(words[1]) > 255)
            throw std::runtime_error("A names table names at most 256 classes and shared values");

        if (expected > 3)
            (void)number(words[2]);

        if (kind == "label")
            (void)number(words[3]);

        text(words.back(), kind == "label" ? 255 : 64);
        if (kind != "label" && words.back().find_first_of(" \t") != std::string_view::npos)
            throw std::runtime_error("A name has no spaces");
    }

    if (game.empty())
        throw std::runtime_error("A names table starts with TETNAMES1 and its package's SHA-256");

    return game;
}

std::string pack(const State& state) {
    std::string raw = "BADMIN10";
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
            put(raw, a.game);
            put(raw, a.setup);
        }
    }

    put(raw, static_cast<std::uint32_t>(state.maps.size()));
    for (const auto& map : state.maps) {
        put(raw, map.id);
        put(raw, map.name);
        put(raw, map.image_type);
        put(raw, map.image);
    }

    put(raw, static_cast<std::uint32_t>(state.names.size()));
    for (const auto& names : state.names)
        put(raw, names.text);
    put(raw, checksum(raw));
    if (raw.size() > snapshot_limit / 2)
        throw std::runtime_error("Workspace capacity reached (128 KiB)");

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

    if (snapshot.size() > snapshot_limit || snapshot.size() % 2)
        throw std::runtime_error("Invalid workspace size");

    std::string raw;
    raw.reserve(snapshot.size() / 2);
    for (std::size_t i = 0; i < snapshot.size(); i += 2)
        raw += char(digit(snapshot[i]) * 16 + digit(snapshot[i + 1]));

    const auto format = raw.substr(0, std::min<std::size_t>(raw.size(), 8));
    const auto digits = format.size() == 8 && format.starts_with("BADMIN") && std::isdigit(static_cast<unsigned char>(format[6])) &&
                        std::isdigit(static_cast<unsigned char>(format[7]));
    const auto version = digits ? (format[6] - '0') * 10 + (format[7] - '0') : 0;
    if (raw.size() < 24 || version < 1 || version > 10)
        throw std::runtime_error("Unsupported workspace format");

    Reader check{std::string_view(raw).substr(raw.size() - 4)};
    if (check.n() != checksum(std::string_view(raw).substr(0, raw.size() - 4)))
        throw std::runtime_error("Workspace checksum mismatch");

    Reader r{std::string_view(raw).substr(8, raw.size() - 12),
             version == 1,
             version < 4,
             version >= 5,
             version >= 6,
             version >= 7,
             version == 7,
             version >= 9,
             version >= 10};
    state.revision = r.n();
    state.next_id = r.n();
    auto count = r.n();
    if (count > 16 || !state.next_id)
        throw std::runtime_error("Invalid workspace limits");

    std::set<std::string> ids;
    std::set<std::uint16_t> numbers;
    while (count--) {
        auto s = r.setup();
        // A workspace from before numbers numbers its setups in their order.
        if (!r.numbers) {
            s.number = static_cast<std::uint16_t>(state.setups.size() + 1);
            setup_valid(s);
        }

        if (!ids.insert(s.id).second || !numbers.insert(s.number).second)
            throw std::runtime_error("Duplicate setup");

        state.setups.push_back(s);
    }

    count = r.n();
    if (count > 32)
        throw std::runtime_error("Too many sessions");
    while (count--) {
        Session s{r.str(), r.str(), r.str(), r.setup(), {}};
        if (!r.numbers) {
            const auto made = std::find_if(state.setups.begin(), state.setups.end(),
                                           [&](const auto& setup) { return setup.id == s.setup.id; });
            s.setup.number = made == state.setups.end() ? 1 : made->number;
            setup_valid(s.setup);
        }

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
                if (!r.numbers) {
                    // Sessions played before sessions were numbered are not kept.
                    for (int i = 0; i < 5; ++i)
                        r.str();

                    continue;
                }

                Association a{r.str(), r.str(), r.str(), r.str()};
                association_valid(a);
                s.associations.push_back(a);
            }
        }

        state.sessions.push_back(s);
    }

    if (r.map) {
        auto maps = r.n();
        if (maps > max_maps)
            throw std::runtime_error("Too many maps");

        std::set<std::string> map_ids;
        while (maps--) {
            Map map{r.str(), r.str(), {}, {}};
            if (r.placements)
                for (auto placed = r.n(); placed; --placed) {
                    r.str();
                    r.n();
                    r.n();
                }

            map.image_type = r.str();
            map.image = r.str(max_image_bytes);
            map_valid(map);
            if (!map_ids.insert(map.id).second)
                throw std::runtime_error("Duplicate map id");

            state.maps.push_back(std::move(map));
        }

        auto tables = r.n();
        if (tables > max_names)
            throw std::runtime_error("Too many names tables");

        std::set<std::string> games;
        while (tables--) {
            Names names{"", r.str(max_names_bytes)};
            names.game = names_game(names.text);
            if (!games.insert(names.game).second)
                throw std::runtime_error("Duplicate names table");

            state.names.push_back(std::move(names));
        }
    }

    if (!r.bytes.empty())
        throw std::runtime_error("Trailing workspace bytes");

    return state;
}

std::string json(const Setup& s) {
    return "{\"id\":" + quote(s.id) + ",\"name\":" + quote(s.name) + ",\"game\":" + quote(s.game) +
           ",\"assignments\":" + quote(s.assignments) + ",\"cards\":" + quote(s.cards) + ",\"info\":" + quote(s.info) +
           ",\"revision\":" + std::to_string(s.revision) + ",\"number\":" + std::to_string(s.number) +
           ",\"icons\":" + quote(s.icons) + "}";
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
            out += "{\"root\":" + quote(a.root) + ",\"session\":" + quote(a.session) + ",\"game\":" + quote(a.game) +
                   ",\"setup\":" + quote(a.setup) + "}";
        }

        out += "]}";
    }

    out += "],\"maps\":[";
    for (std::size_t m = 0; m < state.maps.size(); ++m) {
        const auto& map = state.maps[m];
        out += (m ? "," : "") + std::string("{\"id\":") + quote(map.id) + ",\"name\":" + quote(map.name);
        out += ",\"image\":";
        out += map.image.empty() ? "null"
                                 : "{\"type\":" + quote(map.image_type) +
                                       ",\"size\":" + std::to_string(map.image.size()) + "}";
        out += "}";
    }

    // The listing names the games that have a table; `op=names` reads one.
    out += "],\"names\":[";
    for (std::size_t i = 0; i < state.names.size(); ++i)
        out += (i ? "," : "") + quote(state.names[i].game);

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

        // A map's background image, as hex in `artifact`: the listing gives only its type and size.
        if (op == "map-image") {
            if (f.size() != 2)
                throw std::runtime_error("Unexpected fields");

            const auto map = std::find_if(state.maps.begin(), state.maps.end(),
                                          [&](const auto& m) { return m.id == f.at("id"); });
            if (map == state.maps.end())
                throw std::runtime_error("Select an existing map");

            constexpr char hex[] = "0123456789abcdef";
            for (unsigned char c : map->image) {
                result.artifact += hex[c >> 4];
                result.artifact += hex[c & 15];
            }

            result.body = json(state);
            return result;
        }

        // A game build's names table, as its text in `artifact`.
        if (op == "names") {
            if (f.size() != 2)
                throw std::runtime_error("Unexpected fields");

            const auto names = std::find_if(state.names.begin(), state.names.end(),
                                            [&](const auto& n) { return n.game == f.at("game"); });
            if (names == state.names.end())
                throw std::runtime_error("No names table for that game");

            result.artifact = names->text;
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
            // Card rows and game values are optional: a setup saved without them has none. Without a number, a new
            // setup takes the lowest one free and a changed one keeps its own.
            if (f.size() != 6u + f.contains("cards") + f.contains("info") + f.contains("number"))
                throw std::runtime_error("Unexpected fields");

            Setup s{f.at("id"),
                    f.at("name"),
                    f.at("game"),
                    f.at("assignments"),
                    f.contains("cards") ? f.at("cards") : "",
                    0,
                    f.contains("info") ? f.at("info") : ""};
            const auto old =
                std::find_if(state.setups.begin(), state.setups.end(), [&](auto& o) { return o.id == s.id; });
            const auto taken = [&](std::uint32_t number) {
                return std::any_of(state.setups.begin(), state.setups.end(),
                                   [&](auto& o) { return o.number == number && o.id != s.id; });
            };
            if (f.contains("number")) {
                const auto number = ::bricks::admin::number(f.at("number"));
                if (!number || number > 0xffff)
                    throw std::runtime_error("A setup's number is from 1 to 65535");

                if (taken(number))
                    throw std::runtime_error("Another setup has this number");

                s.number = static_cast<std::uint16_t>(number);
            } else if (!s.id.empty() && old != state.setups.end()) {
                s.number = old->number;
            } else {
                s.number = 1;
                while (taken(s.number))
                    ++s.number;
            }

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
                s.icons = it->icons; // Map icons are not the setup's content: they stay (docs/admin.md#map-icons).
                *it = s;
            }
        } else if (op == "record-session") {
            // `instead`: the session that this one, which has not been played either, takes the place of.
            if (f.size() != 7u + f.contains("instead"))
                throw std::runtime_error("Unexpected association fields");

            auto it = std::find_if(state.sessions.begin(), state.sessions.end(),
                                   [&](const auto& s) { return s.id == f.at("id"); });
            if (it == state.sessions.end())
                throw std::runtime_error("Unknown draft");

            // The setup as the root holds it: the root has the setup the draft was made from under its number.
            const auto setup = bricks::tet::decode_setup(unhex(f.at("content")));
            if (setup != deployment_setup(it->setup))
                throw std::runtime_error("Runtime session does not match the draft setup and observed root");

            Association a{f.at("root"), f.at("session"), f.at("game"), object_hex(setup.number, 4)};
            association_valid(a);
            for (const auto& old : it->associations)
                if (old.root == a.root && old.session == a.session) {
                    result.body = json(state);
                    return result;
                }

            if (f.contains("instead"))
                std::erase_if(it->associations, [&](const auto& old) {
                    return old.root == a.root && old.session == f.at("instead");
                });

            if (it->associations.size() == 16)
                throw std::runtime_error("Draft runtime history limit reached");

            it->associations.push_back(a);
        } else if (op == "save-map") {
            // `id` empty creates a map. The image field is `keep`, `none`, or the new image's bytes as hex with its
            // `image-type`.
            const auto& image = f.at("image");
            const bool replace = image != "keep" && image != "none";
            if (f.size() != (replace ? 6u : 5u))
                throw std::runtime_error("Unexpected fields");

            auto existing = std::find_if(state.maps.begin(), state.maps.end(),
                                         [&](const auto& m) { return m.id == f.at("id"); });
            if (!f.at("id").empty() && existing == state.maps.end())
                throw std::runtime_error("Select an existing map");

            if (f.at("id").empty() && state.maps.size() == max_maps)
                throw std::runtime_error("Map limit reached");

            Map map = f.at("id").empty() ? Map{"map-" + std::to_string(state.next_id), "", {}, {}} : *existing;
            map.name = f.at("name");
            if (image == "none")
                map.image_type = map.image = "";

            if (replace) {
                if (image.empty() || image.size() % 2 || image.size() > 2 * max_image_bytes)
                    throw std::runtime_error("Background image must be PNG, JPEG or WebP of at most 32 KiB");

                map.image.clear();
                for (std::size_t i = 0; i < image.size(); i += 2)
                    map.image += char(digit(image[i]) * 16 + digit(image[i + 1]));

                map.image_type = f.at("image-type");
            }

            map_valid(map);
            if (f.at("id").empty()) {
                ++state.next_id;
                state.maps.push_back(std::move(map));
            } else
                *existing = std::move(map);
        } else if (op == "delete-map") {
            if (f.size() != 3)
                throw std::runtime_error("Unexpected fields");

            const auto removed = std::erase_if(state.maps, [&](const auto& m) { return m.id == f.at("id"); });
            if (!removed)
                throw std::runtime_error("Select an existing map");
        } else if (op == "save-names") {
            // Adds a build's names table, the newest, in place of the one kept for the same game. Each changed build is a
            // new game, so the oldest table makes room, but not the one of `playing`, the game on the root.
            if (f.size() != 3u + f.contains("playing"))
                throw std::runtime_error("Unexpected fields");

            Names names{names_game(f.at("names")), f.at("names")};
            std::erase_if(state.names, [&](const auto& n) { return n.game == names.game; });
            if (state.names.size() == max_names)
                state.names.erase(std::ranges::find_if(state.names, [&](const auto& n) {
                    return !f.contains("playing") || n.game != f.at("playing");
                }));

            state.names.push_back(std::move(names));
        } else if (op == "save-icons") {
            // A setup's map icons, and those of the sessions made from it: a new session starts with them.
            if (f.size() != 4)
                throw std::runtime_error("Unexpected fields");

            icons_valid(f.at("icons"));
            const auto it =
                std::find_if(state.setups.begin(), state.setups.end(), [&](auto& s) { return s.id == f.at("id"); });
            if (it == state.setups.end())
                throw std::runtime_error("Unknown setup");

            it->icons = f.at("icons");
            for (auto& session : state.sessions)
                if (session.setup.id == it->id)
                    session.setup.icons = it->icons;
        } else if (op == "update-session") {
            // Takes the setup it was made from as that is now.
            if (f.size() != 3)
                throw std::runtime_error("Unexpected fields");

            const auto it = std::find_if(state.sessions.begin(), state.sessions.end(),
                                         [&](const auto& s) { return s.id == f.at("id"); });
            if (it == state.sessions.end())
                throw std::runtime_error("Unknown draft");

            const auto now = std::find_if(state.setups.begin(), state.setups.end(),
                                          [&](const auto& s) { return s.id == it->setup.id; });
            if (now == state.setups.end())
                throw std::runtime_error("Unknown setup");

            it->setup = *now;
        } else if (op == "delete-session") {
            // One that was played is history, unless `runs=1` says to drop its runs with it: the app's test sessions.
            const bool runs = f.contains("runs");
            if (f.size() != 3u + runs || (runs && f.at("runs") != "1"))
                throw std::runtime_error("Unexpected fields");

            const auto removed = std::erase_if(state.sessions, [&](const auto& s) {
                return s.id == f.at("id") && (runs || s.associations.empty());
            });
            if (!removed)
                throw std::runtime_error(runs ? "Select an existing session" : "Select a session without runs");
        } else if (op == "delete-setup") {
            // A setup that no session was made from: a session keeps its setup's id.
            if (f.size() != 3)
                throw std::runtime_error("Unexpected fields");

            if (std::any_of(state.sessions.begin(), state.sessions.end(),
                            [&](const auto& s) { return s.setup.id == f.at("id"); }))
                throw std::runtime_error("A session was made from this setup");

            const auto removed = std::erase_if(state.setups, [&](const auto& s) { return s.id == f.at("id"); });
            if (!removed)
                throw std::runtime_error("Unknown setup");
        } else if (op == "create-session") {
            if (f.size() != 5 || state.sessions.size() == 32)
                throw std::runtime_error("Invalid fields or session limit reached");

            text(f.at("name"));
            number(f.at("seed"));
            auto it =
                std::find_if(state.setups.begin(), state.setups.end(), [&](auto& s) { return s.id == f.at("setup"); });
            if (it == state.setups.end())
                throw std::runtime_error("Select an existing setup");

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
