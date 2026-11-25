# Embeds ts/runtime.js, the firmware module `tet`, as the C++ header
# <out_dir>/bricks/tet/runtime_source.hpp. Reconfigures when runtime.js changes.
function(tet_generate_runtime_source out_dir)
    set(source "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../ts/runtime.js")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
    file(READ "${source}" runtime)

    if (runtime MATCHES "\\)tet_runtime\"")
        message(FATAL_ERROR "runtime.js contains the raw string delimiter )tet_runtime\"")
    endif()

    set(header "#pragma once\n\n#include <string_view>\n\nnamespace bricks::tet::detail {\n\n")
    string(APPEND header "/// Firmware module `tet`, generated from ts/runtime.js.\n")
    string(APPEND header "inline constexpr std::string_view runtime_source = R\"tet_runtime(${runtime})tet_runtime\";\n\n")
    string(APPEND header "} // namespace bricks::tet::detail\n")

    set(output "${out_dir}/bricks/tet/runtime_source.hpp")
    file(WRITE "${output}.tmp" "${header}")
    configure_file("${output}.tmp" "${output}" COPYONLY)
endfunction()
