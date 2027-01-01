cmake_minimum_required(VERSION 3.24)
project(kickos_master LANGUAGES C CXX ASM)

find_package(KickOS REQUIRED)
find_package(argparse CONFIG REQUIRED)

set(KICKOS ON CACHE BOOL "" FORCE)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../.." "${CMAKE_BINARY_DIR}/kickcat" EXCLUDE_FROM_ALL)

kickos_compose(master_system systems/${KICKOS_BOARD}.yaml)

add_executable(easycat_example ../easycat/easycat_example.cc)
target_link_libraries(easycat_example PRIVATE kickcat argparse::argparse)
kickos_link_class_backends(easycat_example eth) # after kickcat, whose Socket calls it
target_link_libraries(easycat_example PRIVATE KickOS::kickos master_system)
kickos_emit_image(easycat_example)
