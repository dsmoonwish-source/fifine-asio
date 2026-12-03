cmake_minimum_required(VERSION 3.20)
project(FifineAmpliASIO LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Platform-independent core + its unit tests build everywhere (Linux/macOS/Windows).
add_executable(test_core tests/test_core.cpp)
target_include_directories(test_core PRIVATE src/common)
enable_testing()
add_test(NAME core COMMAND test_core)

if(NOT WIN32)
    message(STATUS "Not Windows: only the core unit tests are built.")
    return()
endif()

if(MSVC)
    # Static CRT: the driver DLL is loaded into other people's processes (FL Studio),
    # so it must not depend on a Visual C++ redistributable being installed.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    add_compile_options(/W4 /utf-8 /permissive-)
else()
    add_compile_options(-Wall -Wextra -Wno-unused-parameter)
    add_link_options(-static -static-libgcc -static-libstdc++)
endif()
add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)

set(COMMON_SRC
    src/common/settings.cpp
    src/common/wasapi_common.cpp)

# ---- ASIO driver (COM in-proc server) -------------------------------------------------------
add_library(FifineAmpliASIO SHARED
    src/driver/driver.cpp
    src/driver/engine.cpp
    src/driver/driver.def
    ${COMMON_SRC})
target_link_libraries(FifineAmpliASIO PRIVATE ole32 uuid advapi32 shell32 avrt)
set_target_properties(FifineAmpliASIO PROPERTIES PREFIX "")

# ---- control panel ------------------------------------------------------------------------
add_executable(FifineAmpliPanel WIN32
    src/panel/panel.cpp
    ${COMMON_SRC})
target_link_libraries(FifineAmpliPanel PRIVATE ole32 uuid advapi32 shell32 gdiplus dwmapi user32 gdi32)
if(MINGW)
    target_link_options(FifineAmpliPanel PRIVATE -municode)
endif()

# ---- staging: dist/<arch>/ ----------------------------------------------------------------
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(ARCH x64)
else()
    set(ARCH x86)
endif()
add_custom_target(dist ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_SOURCE_DIR}/dist/${ARCH}
    COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:FifineAmpliASIO> ${CMAKE_SOURCE_DIR}/dist/${ARCH}/
    COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:FifineAmpliPanel> ${CMAKE_SOURCE_DIR}/dist/${ARCH}/
    DEPENDS FifineAmpliASIO FifineAmpliPanel)
