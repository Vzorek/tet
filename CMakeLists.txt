cmake_minimum_required(VERSION 3.16)

idf_component_register(INCLUDE_DIRS "include"
                       REQUIRES chronicler disnet events mjaculus)
target_compile_features(${COMPONENT_LIB} INTERFACE cxx_std_20)
target_compile_options(${COMPONENT_LIB} INTERFACE -fexceptions)
