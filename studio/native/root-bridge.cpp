// Browser byte transport; all protocol validation remains in the shared RootProxy.
#include <bricks/admin/root.hpp>
#include <emscripten.h>
#include <cstdlib>
#include <memory>
#include <stdexcept>
EM_ASYNC_JS(char*, browser_exchange, (const char* command), {
    try { return stringToNewUTF8(await Module.rootExchange(UTF8ToString(command))); }
    catch (error) { Module.rootTransportError = String(error); return 0; }
});
class BrowserConsole final : public bricks::admin::RootConsole {
public:
    std::string exchange(std::string_view command) override {
        std::string text(command);
        char* result = browser_exchange(text.c_str());
        if (!result) throw std::runtime_error("Browser serial exchange failed");
        std::string reply(result);
        std::free(result);
        return reply;
    }
};
extern "C" {
EMSCRIPTEN_KEEPALIVE const char* deployment_execute(const char* form) {
    static BrowserConsole console;
    static bricks::admin::RootProxy proxy(console);
    static std::string result;
    auto response = proxy.execute(form);
    result = "{\"status\":" + std::to_string(response.status) + ",\"body\":" + response.body + "}";
    return result.c_str();
}
}
