# Compile the firmware runtime once, preserving per-game package isolation.
function(tet_generate_runtime_source out_dir)
    find_program(NODE_EXECUTABLE node REQUIRED)
    set(TET_NODE_MODULES "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../ts/node_modules" CACHE PATH "Installed esbuild and TypeScript modules")
    set(ts_dir "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../ts")
    set(output "${out_dir}/bricks/tet/runtime_source.hpp")
    add_custom_command(OUTPUT "${output}"
        COMMAND "${NODE_EXECUTABLE}" "${ts_dir}/firmware-runtime.mjs" "${output}" "${TET_NODE_MODULES}"
        DEPENDS "${ts_dir}/runtime.js" "${ts_dir}/firmware-runtime.mjs" "${ts_dir}/mquickjs.mjs"
        VERBATIM)
    add_custom_target(tet_runtime_source DEPENDS "${output}")
    if(ESP_PLATFORM)
        if(TARGET ${COMPONENT_LIB})
            add_dependencies(${COMPONENT_LIB} tet_runtime_source)
        endif()
    endif()
endfunction()
