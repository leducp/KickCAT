cmake_minimum_required(VERSION 3.24)
project(freedom_slave LANGUAGES C CXX ASM)

find_package(KickOS REQUIRED)

set(KICKCAT_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../..")
set(KICKOS ON CACHE BOOL "" FORCE)
add_subdirectory("${KICKCAT_ROOT}" "${CMAKE_BINARY_DIR}/kickcat" EXCLUDE_FROM_ALL)

kickos_compose(slave_system systems/${KICKOS_BOARD}.yaml)

# The slave itself is shared with the NuttX example
set(SHARED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../nuttx")
add_executable(freedom_slave
  main.cc
  ${SHARED_DIR}/freedom_app.cc
  ${SHARED_DIR}/freedom_slave.cc
  ${SHARED_DIR}/od_populator.cc
)
target_include_directories(freedom_slave PRIVATE ${SHARED_DIR})
target_link_libraries(freedom_slave PRIVATE kickcat)
kickos_link_class_backends(freedom_slave spi) # after kickcat, whose SPI calls it
target_link_libraries(freedom_slave PRIVATE KickOS::kickos slave_system)
kickos_emit_image(freedom_slave)
