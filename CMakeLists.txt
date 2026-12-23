cmake_minimum_required(VERSION 3.20)

project(camerashakeorganic
    VERSION 1.0.0
    LANGUAGES CXX
)

add_library(camerashakeorganic MODULE
    camerashakeorganic.cpp
)

target_compile_features(camerashakeorganic PRIVATE cxx_std_17)

if(MSVC)
    target_compile_options(camerashakeorganic PRIVATE /utf-8)
endif()

target_include_directories(camerashakeorganic PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/frei0r/include"
)

if(WIN32)
    target_compile_definitions(camerashakeorganic PRIVATE FREI0R_PLUGIN)
endif()

set_target_properties(camerashakeorganic PROPERTIES
    PREFIX ""
    OUTPUT_NAME "camerashakeorganic"
)

if(WIN32)
    set_target_properties(camerashakeorganic PROPERTIES SUFFIX ".dll")
elseif(UNIX)
    set_target_properties(camerashakeorganic PROPERTIES SUFFIX ".so")
endif()

#===
add_library(frameratelimiter MODULE
    frameratelimiter.cpp
)

target_compile_features(frameratelimiter PRIVATE cxx_std_17)

target_include_directories(frameratelimiter PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/frei0r/include"
)

if(MSVC)
    target_compile_options(frameratelimiter PRIVATE /utf-8)
endif()

if(WIN32)
    target_compile_definitions(frameratelimiter PRIVATE FREI0R_PLUGIN)
endif()

set_target_properties(frameratelimiter PROPERTIES
    PREFIX ""
    OUTPUT_NAME "frameratelimiter"
)

if(WIN32)
    set_target_properties(frameratelimiter PROPERTIES SUFFIX ".dll")
elseif(UNIX)
    set_target_properties(frameratelimiter PROPERTIES SUFFIX ".so")
endif()
