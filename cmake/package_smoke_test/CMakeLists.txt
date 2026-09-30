cmake_minimum_required(VERSION 3.20)
project(zeta_package_smoke_test LANGUAGES CXX)

find_package(zeta REQUIRED CONFIG)

add_executable(zeta_package_smoke_test main.cpp)
target_link_libraries(zeta_package_smoke_test PRIVATE
    zeta::zeta
    zeta::algorithm
    zeta::base
    zeta::bits
    zeta::cleanup
    zeta::container
    zeta::crc
    zeta::debugging
    zeta::flags
    zeta::futures
    zeta::functional
    zeta::hash
    zeta::log
    zeta::memory
    zeta::meta
    zeta::metrics
    zeta::numeric
    zeta::random
    zeta::service
    zeta::status
    zeta::strings
    zeta::synchronization
    zeta::time
    zeta::types
    zeta::utility
)
