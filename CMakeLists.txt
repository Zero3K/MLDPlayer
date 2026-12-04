cmake_minimum_required(VERSION 3.15)
project(MLDPlayer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(mld_core src/mld_player.cpp src/g726.cpp)
target_include_directories(mld_core PUBLIC include)

add_executable(mldplayer src/main.cpp)
target_link_libraries(mldplayer PRIVATE mld_core)
if(WIN32)
    target_link_libraries(mldplayer PRIVATE winmm)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(mld_tests tests/mld_tests.cpp)
    target_link_libraries(mld_tests PRIVATE mld_core)
    add_test(NAME mld_tests COMMAND mld_tests)
endif()
