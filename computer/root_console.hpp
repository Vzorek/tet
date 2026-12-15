#pragma once

#include "../devices/common/corrections_console.hpp"
#include "../devices/common/session_console.hpp"
#include "bricks/tet/console_library.hpp"
#include "bricks/tet/console_linking.hpp"
#include "bricks/tet/console_params.hpp"
#include "bricks/tet/console_views.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace bricks::tet::computer {

/**
 * @brief A full root's console off a board: answers a line as the root's firmware does (docs/console.md), for a root on
 * a host (`ComputerRoot`) and a simulated one. A command that prints lines before its answer returns them all, one a line.
 */
template <class Node> class RootConsole {
  public:
    /// Runs what may send: on a computer at once, in a simulation in its time; an exception does not pass through it.
    using Act = std::function<void(std::function<void(Node&, std::uint64_t local)>)>;

    /// `status` fields of the root's place, such as a computer's radio, before `problem`; may be empty.
    std::function<std::string()> status_fields;
    /// What the organizer should know of the root's place, before the game's warning; may be empty.
    std::function<std::string()> status_warning;

    explicit RootConsole(Act act) : m_act(std::move(act)) {}

    std::string answer(Node& root, std::uint64_t mac, std::uint64_t local, const std::string& line) {
        try {
            return reply(root, mac, local, line);
        } catch (const std::exception& error) {
            return "TET ERROR " + line.substr(0, line.find(' ')) + ": " + error.what();
        }
    }

  private:
    Act m_act;
    std::vector<std::uint8_t> m_upload; ///< What `data` brought so far.

    std::string reply(Node& root, std::uint64_t mac, std::uint64_t local, const std::string& line) {
        const auto verb = line.substr(0, line.find(' '));

        if (verb == "status") {
            const auto& state = root.device().state();
            char out[320];
            std::snprintf(out, sizeof out,
                          "TET STATUS mac=%012llx root=1 format=%u seq=%llu session=%08llx setup=%04x game=%016llx running=%d "
                          "started=%d provisioning=%d clock=%d time=%llu error=%s capability=full",
                          static_cast<unsigned long long>(mac), static_cast<unsigned>(tet::format_version),
                          static_cast<unsigned long long>(state.seq),
                          static_cast<unsigned long long>(state.session), static_cast<unsigned>(state.setup),
                          static_cast<unsigned long long>(state.game),
                          root.device().timeline_running(), state.timeline.boundaries() != 0, root.provisioning(),
                          root.device().clock()._synchronized ? 1 : 0,
                          static_cast<unsigned long long>(root.device().clock().now(local)),
                          root.error() ? std::string(tet::name(*root.error())).c_str() : "none");
            auto warning = status_warning ? status_warning() : std::string();

            if (!root.warning().empty())
                warning += (warning.empty() ? "" : " ") + root.warning();

            return out + (status_fields ? " " + status_fields() : std::string()) + " problem=\"" + root.problem() +
                   "\" warning=\"" + warning + "\"";
        }

        if (verb == "state")
            return "TET STATE " + root.state_text();

        if (auto out = library_query(root.library(), line))
            return *out;

        if (auto out = views_query(root.partial(), mac, line, local))
            return *out;

        const auto rest = line.substr(std::min(line.size(), verb.size() + 1));
        const auto done = [&](std::uint64_t result) { return "TET OK " + verb + " " + detail::hex_number(result); };

        if (verb == "drop") {
            m_upload.clear();
            return done(0);
        }

        if (verb == "data") {
            for (std::size_t i = 0; i + 1 < rest.size(); i += 2)
                m_upload.push_back(static_cast<std::uint8_t>(detail::read_hex_number(rest.substr(i, 2))));

            return done(m_upload.size());
        }

        if (verb == "put")
            return done(root.library().put(std::exchange(m_upload, {})));

        if (verb == "has")
            return done(root.library().contains(detail::read_hex_number(rest)));

        std::optional<std::string> out, refusal;
        std::string lines; // What it prints before its answer.
        const auto print = [&](const char* format, auto... values) {
            char text[4096]; // A conflict may name every shared value.
            std::snprintf(text, sizeof text, format, values...);
            lines += text;
        };
        m_act([&](Node& node, std::uint64_t at) {
            try {
                if (verb == "create") {
                    out = done(node.create_session(static_cast<std::uint16_t>(detail::read_hex_number(rest)), at));
                } else if (verb == "start" || verb == "pause") {
                    Words in(rest);
                    out = done(session_console::boundary(node, verb == "start", in, at));
                } else if (verb == "cancel") {
                    Words in(rest);
                    session_console::cancel(node, in, at);
                    out = done(0);
                } else if (verb == "end") {
                    Words in(rest);
                    out = done(session_console::end(node, in, at));
                } else if (verb == "timeline") {
                    out = done(session_console::list(node, print));
                } else if (verb == "schedule") {
                    out = done(session_console::steps(node, at, print));
                } else if (verb == "next") {
                    out = done(session_console::expedite(node, at));
                } else if (verb == "skip") {
                    Words in(rest);
                    session_console::skip(node, in, at);
                    out = done(0);
                } else if (verb == "provision") {
                    Words in(rest);
                    corrections_console::provision(node, in, at);
                    out = done(0);
                } else if (verb == "correct") {
                    Words in(rest);
                    std::string mac;
                    in >> mac;
                    out = done(corrections_console::correct(node, detail::read_hex_number(mac), in, at, print));
                } else if (verb == "corrections") {
                    out = done(corrections_console::list(node, print));
                } else if (verb == "share" || verb == "conflicts") {
                    Words in(rest);
                    out = done(verb == "share" ? corrections_console::share(node, in, at, print)
                                               : corrections_console::conflicts(node, in, at, print));
                } else {
                    out = linking_command(node, line, at);

                    if (!out)
                        out = params_command(node, line, at);
                }
            } catch (const std::exception& error) {
                refusal = error.what();
            }
        });

        if (!out)
            throw std::runtime_error(refusal.value_or("unknown command"));

        return lines + *out;
    }
};

} // namespace bricks::tet::computer
