cmake_minimum_required(VERSION 3.16)

idf_component_register(INCLUDE_DIRS "include"
                       REQUIRES chronicler jac-device)
target_compile_features(${COMPONENT_LIB} INTERFACE cxx_std_20)
target_compile_options(${COMPONENT_LIB} INTERFACE -fexceptions)

# The engine embeds ts/runtime.js as bricks/tet/runtime_source.hpp.
include(${CMAKE_CURRENT_LIST_DIR}/cmake/runtime_source.cmake)
tet_generate_runtime_source(${CMAKE_CURRENT_BINARY_DIR}/generated)
target_include_directories(${COMPONENT_LIB} INTERFACE ${CMAKE_CURRENT_BINARY_DIR}/generated)

idf_component_get_property(jac_device_lib jac-device COMPONENT_LIB)
if(jac_device_lib)
    target_compile_options(${jac_device_lib} PRIVATE -fexceptions -Wno-error=cast-function-type)
endif()
