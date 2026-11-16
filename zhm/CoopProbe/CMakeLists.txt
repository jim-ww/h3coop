cmake_minimum_required(VERSION 3.12)

file(GLOB_RECURSE SRC_FILES
        CONFIGURE_DEPENDS
        Src/*.cpp
        Src/*.h
)

add_library(CoopProbe SHARED
        ${SRC_FILES}
)

target_include_directories(CoopProbe PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/Src
        ${CMAKE_CURRENT_SOURCE_DIR}/../CoopCore/Src
)

target_link_libraries(CoopProbe PRIVATE
        ZHMModSDK
)
