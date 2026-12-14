#pragma once

#include <jac/machine/functionFactory.h>
#include <jac/machine/values.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace bricks::tet {

/**
 * @brief The JS object a device adapter's render calls, `api`, as the runtime builds it: what a board's `bind` writes
 * out by hand, one native function for each method of its device type's API.
 *
 * A method's C++ function takes plain values, numbers as `double`, strings as `std::string`, so that board code holds
 * no JS value; an argument the render left out is NaN, or the text `undefined`. Each call sets a part of what the
 * board shows or plays; what the render does not call stays. See docs/screens.md and docs/porting.md.
 */
class RenderApi {
  public:
    RenderApi(jac::ContextRef context, jac::Object object) : m_context(std::move(context)), m_object(std::move(object)) {}

    /// `api.<name>`: an object of its own methods, such as a board's `leds`.
    RenderApi group(std::string_view name) {
        auto out = jac::Object::create(m_context);
        m_object.set(std::string(name), out);
        return {m_context, std::move(out)};
    }

    /// `api.<name>(...)`, which calls `function` with the render's arguments.
    template <class F> RenderApi& method(std::string_view name, F function) {
        m_object.set(std::string(name), jac::FunctionFactory(m_context).newFunction(std::move(function)));
        return *this;
    }

  private:
    jac::ContextRef m_context;
    jac::Object m_object;
};

} // namespace bricks::tet
