find_package(imgui REQUIRED CONFIG)
find_package(OpenGL REQUIRED)

find_package(glfw3)
if (glfw3_FOUND)
message(STATUS "Using glfw found installed on system")
else()
message(STATUS "Downloading glfw using FetchContent")
# GLFW via FetchContent — the Conan glfw recipe pulls xorg/system which
# demands dozens of X11 -dev packages that are not actually needed.
include(FetchContent)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_DOCS     OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL        OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_WAYLAND  OFF CACHE BOOL "" FORCE)
FetchContent_Declare(glfw
    GIT_REPOSITORY https://github.com/glfw/glfw.git
    GIT_TAG        3.4
)
FetchContent_MakeAvailable(glfw)
endif()

# Embed the bundled fonts (assets/fonts/*.ttf) into a generated source file.
file(GLOB KICKCAT_BUNDLED_FONTS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/*.ttf"
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/*.otf"
)
set(KICKCAT_BUNDLED_FONTS_CC "${CMAKE_CURRENT_BINARY_DIR}/bundled_fonts.cc")
add_custom_command(
    OUTPUT  "${KICKCAT_BUNDLED_FONTS_CC}"
    COMMAND ${CMAKE_COMMAND}
            -DOUTPUT=${KICKCAT_BUNDLED_FONTS_CC}
            "-DFONTS=${KICKCAT_BUNDLED_FONTS}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_fonts.cmake"
    DEPENDS ${KICKCAT_BUNDLED_FONTS}
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_fonts.cmake"
    VERBATIM
)

# Licenses shown in the About window, as bytes: a string literal is limited to 16 kB with MSVC.
set(KICKCAT_LICENSES
    "KickCAT=${CMAKE_SOURCE_DIR}/LICENSE"
    "DejaVu fonts=${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/LICENSE"
    "Dear ImGui=${CMAKE_CURRENT_SOURCE_DIR}/licenses/imgui.txt"
    "imgui_memory_editor=${CMAKE_CURRENT_SOURCE_DIR}/licenses/imgui_memory_editor.txt"
    "imgui_stdlib=${CMAKE_SOURCE_DIR}/vendor/imgui_stdlib/LICENSE.txt"
    "GLFW=${CMAKE_CURRENT_SOURCE_DIR}/licenses/glfw.txt"
    "portable-file-dialogs=${CMAKE_SOURCE_DIR}/vendor/portable-file-dialogs/COPYING"
    "tinyxml2=${CMAKE_CURRENT_SOURCE_DIR}/licenses/tinyxml2.txt"
)
set(KICKCAT_LICENSES_INC "")
foreach(license IN LISTS KICKCAT_LICENSES)
    string(REPLACE "=" ";" license "${license}")
    list(GET license 0 name)
    list(GET license 1 path)
    file(READ "${path}" bytes HEX)
    string(REGEX REPLACE "(..)" "0x\\1," bytes "${bytes}")
    string(APPEND KICKCAT_LICENSES_INC "{\"${name}\", {${bytes}}},\n")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
endforeach()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/licenses.inc" "${KICKCAT_LICENSES_INC}")

# Shared GLFW/OpenGL3 ImGui setup reused by every KickCAT GUI tool.
add_library(kickcat_imgui STATIC
    About.cc
    GuiApp.cc
    ${KICKCAT_BUNDLED_FONTS_CC}
    backend/imgui_impl_glfw.cpp
    backend/imgui_impl_opengl3.cpp
)

target_include_directories(kickcat_imgui PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    backend
)
target_include_directories(kickcat_imgui PRIVATE ${CMAKE_CURRENT_BINARY_DIR})

target_link_libraries(kickcat_imgui PUBLIC
    imgui_stdlib
    imgui::imgui
    glfw
    OpenGL::GL
)

set_kickcat_properties(kickcat_imgui)
