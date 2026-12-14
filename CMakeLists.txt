# vehicle-care.asi. Needs ViceHook's SDK: -DVICEHOOK_SDK=<ViceHook>/sdk/inc -DVICEHOOK_LIB=<build>/Release/ViceHook.lib
cmake_minimum_required(VERSION 3.20)
project(vehicle-care LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")

add_library(vehicle-care SHARED vehicle_care.cpp)
target_include_directories(vehicle-care PRIVATE "${VICEHOOK_SDK}")
target_link_libraries(vehicle-care PRIVATE "${VICEHOOK_LIB}")
target_compile_options(vehicle-care PRIVATE /W3 /bigobj /utf-8)
target_compile_definitions(vehicle-care PRIVATE NOMINMAX)
set_target_properties(vehicle-care PROPERTIES SUFFIX ".asi")

add_executable(care_test care_test.cpp)
