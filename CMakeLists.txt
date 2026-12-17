cmake_minimum_required(VERSION 3.30)
project(toy_client_server_simulator)
set(CMAKE_CXX_STANDARD 23)

# Boost
add_definitions("-DBOOST_ALLOW_DEPRECATED_HEADERS")
if(POLICY CMP0167)
    cmake_policy(SET CMP0167 NEW)
endif()
find_package(Boost REQUIRED)
find_package(Boost COMPONENTS json REQUIRED)

# SimGrid
find_library(SIMGRID_LIBRARY NAMES simgrid)

# Toy simulator
include_directories(include/ /usr/local/include/ /opt/local/include/ ${SimGrid_INCLUDE_DIR} ${Boost_INCLUDE_DIR})

set(SOURCE_FILES
        main.cpp
        simulation.cpp
        simulation.h
        PlatformCreator.cpp
        PlatformCreator.h)

add_executable(toy_client_server_simulator ${SOURCE_FILES})

target_link_libraries(toy_client_server_simulator ${SIMGRID_LIBRARY} ${Boost_LIBRARIES})

install(TARGETS toy_client_server_simulator DESTINATION bin)
