add_executable(kickcat_unit src/adler32_sum-t.cc
                            src/AbstractSPI-t.cc
                            src/bus-t.cc
                            src/SoftPll-t.cc
                            src/dc-t.cc
                            src/diagnostics-t.cc
                            src/error-t.cc
                            src/Filesystem-t.cc
                            src/frame-t.cc
                            src/gateway-t.cc
                            src/kickcat-t.cc
                            src/link-t.cc
                            src/prints-t.cc
                            src/protocol-t.cc
                            src/redundancy-t.cc
                            src/result-t.cc
                            src/Ring-t.cc
                            src/SBufQueue-t.cc
                            src/SIIParser-t.cc
                            src/slave-t.cc
                            src/socket-t.cc
                            src/EEPROM_factory-t.cc
                            src/EmulatedESC-t.cc
                            src/EmulatedNetwork-t.cc
                            src/ESM-t.cc
                            src/ESMStateOP-t.cc
                            src/ESMStateBoot-t.cc
                            src/ESMStateInit-t.cc
                            src/ESMStatePreOP-t.cc
                            src/ESMStateSafeOP-t.cc
                            src/utils/math-t.cc
                            src/utils/xsd-t.cc
                            src/utils/xml-t.cc
                            src/Units-t.cc
                            src/Timer-t.cc
                            src/CoE/protocol-t.cc
                            src/CoE/OD-t.cc
                            src/ESI/Parser-t.cc
                            src/ESI/SIIBuilder-t.cc
                            src/ENI/Config-t.cc
                            src/CoE/DS402StateMachine-t.cc
                            src/CoE/DS402Drive-t.cc
                            src/mailbox/request-t.cc
                            src/mailbox/response-t.cc
                            src/mailbox/CoE/request-t.cc
                            src/mailbox/CoE/response-t.cc
                            src/mailbox/FoE/request-t.cc
                            src/mailbox/FoE/response-t.cc
                            src/masterOD-t.cc
                            src/masterOD-gateway-t.cc
                            src/slave/slave-t.cc
                            src/slave/PDO-t.cc
                            src/Mutex-t.cc

                            src/unbuffered_output.cc

                            # Whole-TU override of the real Unix/Time.cc linked into libkickcat.a:
                            # same symbol set (now/since_unix_epoch/sleep), resolved from this
                            # exe's own object first. Must stay in symbol-lockstep with it.
                            ${CMAKE_SOURCE_DIR}/lib/src/OS/Test/Time.cc
)

# ESI/ENI fixtures for the parser tests, copied next to the test binary as a build
# dependency so editing a fixture re-copies it without re-running CMake.
set(KICKCAT_ESI_FIXTURES
    ${CMAKE_SOURCE_DIR}/examples/slave/xmc4800/wdc_foot/nuttx/foot.xml
    ${CMAKE_CURRENT_SOURCE_DIR}/kickcat_esi_test_basic.xml
    ${CMAKE_CURRENT_SOURCE_DIR}/kickcat_esi_test_1c00_backfill.xml
    ${CMAKE_CURRENT_SOURCE_DIR}/kickcat_esi_test_complex.xml
    ${CMAKE_CURRENT_SOURCE_DIR}/kickcat_esi_test_multi_device.xml
    ${CMAKE_CURRENT_SOURCE_DIR}/kickcat_esi_test_sm_fmmu.xml
    ${CMAKE_SOURCE_DIR}/simulation/slave_configs/ecat402-drive.json
    ${CMAKE_SOURCE_DIR}/simulation/slave_configs/ecat402-drive.xml
    ${CMAKE_CURRENT_SOURCE_DIR}/kickcat_eni_test_io.xml
    ${CMAKE_CURRENT_SOURCE_DIR}/kickcat_eni_test_mailbox.xml
    ${CMAKE_CURRENT_SOURCE_DIR}/kickcat_eni_test_drives.xml
)

set(KICKCAT_ESI_FIXTURES_COPIED "")
foreach(fixture ${KICKCAT_ESI_FIXTURES})
    get_filename_component(fixture_name ${fixture} NAME)
    add_custom_command(
        OUTPUT  ${CMAKE_BINARY_DIR}/${fixture_name}
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${fixture} ${CMAKE_BINARY_DIR}/${fixture_name}
        DEPENDS ${fixture}
        COMMENT "Copying ESI fixture ${fixture_name}"
        VERBATIM)
    list(APPEND KICKCAT_ESI_FIXTURES_COPIED ${CMAKE_BINARY_DIR}/${fixture_name})
endforeach()
add_custom_target(kickcat_unit_fixtures DEPENDS ${KICKCAT_ESI_FIXTURES_COPIED})
add_dependencies(kickcat_unit kickcat_unit_fixtures)

target_link_libraries(kickcat_unit kickcat GTest::gmock_main)

if (ENABLE_ENI_PARSER)
    target_sources(kickcat_unit PRIVATE src/ENI/Parser-t.cc)
endif()

if (ENABLE_ENI_PARSER AND ENABLE_ESI_PARSER)
    target_sources(kickcat_unit PRIVATE src/ENI/Sequencer-t.cc)
endif()

# Simulation-support tests. lib/simulation is processed after unit/, so gate on
# the build condition (not TARGET); the link resolves at generation time.
if (ENABLE_ESI_PARSER AND BUILD_SIMULATION)
    target_sources(kickcat_unit PRIVATE src/simulation-t.cc src/SimulatorControl-t.cc src/Ds402Motor-t.cc
                                        src/DirectoryStorage-t.cc src/FoE-sim-t.cc)
    target_link_libraries(kickcat_unit kickcat_simulation)
endif()

if (WIN32 AND NOT MSVC)
    # The exe died at load with STATUS_ENTRYPOINT_NOT_FOUND: it links against the import libraries
    # of the toolchain that built it, while the loader searches the exe's directory and PATH first
    # and can find an older libstdc++-6.dll there. Carrying those two in the binary removes the skew.
    target_link_options(kickcat_unit PRIVATE -static-libgcc -static-libstdc++)
endif()

target_include_directories(kickcat_unit PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
set_kickcat_properties(kickcat_unit)
set_target_properties(kickcat_unit
    PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
add_test(NAME kickcat COMMAND kickcat_unit WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
# The suite runs in about a second: anything past this is a hang, and ctest's default 1500s would
# burn a whole CI job on it.
set_tests_properties(kickcat PROPERTIES TIMEOUT 120)

if (ENABLE_CODE_COVERAGE)
  set(EXCLUDE_FILES "unit/*" ".*gtest.*" "examples/*" ".*gmock.*" ".*/OS/.*" "tools/*"
                    "conan/*" "*conan2/*" "*simulation/*" "test/*")
  setup_target_for_coverage_gcovr_html(
      NAME coverage
      EXECUTABLE $<TARGET_FILE:kickcat_unit>
      DEPENDENCIES kickcat_unit
      EXCLUDE ${EXCLUDE_FILES}
      )

  setup_target_for_coverage_gcovr_xml(
      NAME coverage_xml
      EXECUTABLE $<TARGET_FILE:kickcat_unit>
      DEPENDENCIES kickcat_unit
      EXCLUDE ${EXCLUDE_FILES}
      )

  setup_target_for_coverage_lcov(
      NAME coverage_lcov
      EXECUTABLE $<TARGET_FILE:kickcat_unit>
      DEPENDENCIES kickcat_unit
      EXCLUDE ${EXCLUDE_FILES}
      )
endif()
