cmake_minimum_required(VERSION 3.20)
project(self_update VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# The consumer's own Lucent is used when it exists, else the shared checkout. The ZIP reader is
# needed where packages are archives.
if(NOT TARGET lucent::lucent)
    set(LUCENT_ROOT "$ENV{HOME}/repo/lucent" CACHE PATH "Shared Lucent checkout")
    set(LUCENT_BUILD_ZIP ON CACHE BOOL "" FORCE)
    add_subdirectory("${LUCENT_ROOT}" "${CMAKE_BINARY_DIR}/lucent" EXCLUDE_FROM_ALL)
endif()

set(SELF_UPDATE_SOURCES
    src/record.cpp
    src/release.cpp
    src/signature.cpp
    src/startup.cpp
    src/updater.cpp
    third_party/monocypher/monocypher.c
    third_party/monocypher/monocypher-ed25519.c)
if(WIN32)
    list(APPEND SELF_UPDATE_SOURCES src/install_windows.cpp)
    set(TRANSPORT_SOURCES src/transport_winhttp.cpp)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND SELF_UPDATE_SOURCES src/install_linux.cpp src/install_posix.cpp)
    set(TRANSPORT_SOURCES src/transport_curl.cpp)
elseif(APPLE)
    list(APPEND SELF_UPDATE_SOURCES src/install_macos.cpp src/install_posix.cpp)
    set(TRANSPORT_SOURCES src/transport_curl.cpp)
elseif(ANDROID)
    list(APPEND SELF_UPDATE_SOURCES src/install_android.cpp)
    set(TRANSPORT_SOURCES src/android_java.cpp src/transport_android.cpp)
else()
    message(FATAL_ERROR "self_update has no installer for ${CMAKE_SYSTEM_NAME} yet")
endif()

# One HTTPS GET over the system's own client. A program that only downloads links this alone.
add_library(self_update_transport STATIC src/transport.cpp ${TRANSPORT_SOURCES})
add_library(self_update::transport ALIAS self_update_transport)
target_include_directories(self_update_transport
    PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE src)
target_link_libraries(self_update_transport PRIVATE lucent::lucent ${CMAKE_DL_LIBS})
if(WIN32)
    target_link_libraries(self_update_transport PRIVATE winhttp)
    target_compile_definitions(self_update_transport PRIVATE UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
endif()
if(NOT MSVC)
    target_compile_options(self_update_transport PRIVATE -Wall -Wextra -Wpedantic)
endif()

# The updater itself needs Lucent's ZIP reader on some systems; the download does not.
option(SELF_UPDATE_TRANSPORT_ONLY "Define only self_update::transport" OFF)
if(SELF_UPDATE_TRANSPORT_ONLY)
    return()
endif()

function(self_update_library name)
    add_library(${name} STATIC ${SELF_UPDATE_SOURCES})
    target_include_directories(${name}
        PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        PRIVATE src)
    target_include_directories(${name} SYSTEM PRIVATE third_party/monocypher)
    target_link_libraries(${name} PUBLIC lucent::lucent PRIVATE self_update_transport ${CMAKE_DL_LIBS})
    if(WIN32)
        target_link_libraries(${name} PRIVATE lucent::zip)
        target_compile_definitions(${name} PRIVATE UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    endif()
    if(APPLE)
        target_link_libraries(${name} PRIVATE lucent::zip)
    endif()
    if(NOT MSVC)
        target_compile_options(${name} PRIVATE
            $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra -Wpedantic>)
    endif()
endfunction()

self_update_library(self_update)
add_library(self_update::self_update ALIAS self_update)

if(PROJECT_IS_TOP_LEVEL)
    # The tests' library can be cut off at a named step.
    self_update_library(self_update_cut)
    target_sources(self_update_cut PRIVATE tests/checkpoint.cpp)
    target_compile_definitions(self_update_cut PUBLIC SELF_UPDATE_CHECKPOINTS)

    # One small program in the versions a release can turn out to be.
    function(test_app name version kind)
        add_executable(${name} tests/app.cpp)
        target_link_libraries(${name} PRIVATE self_update_cut)
        target_compile_definitions(${name} PRIVATE APP_VERSION="${version}" APP_${kind})
        if(WIN32)
            target_link_options(${name} PRIVATE -static)
        endif()
    endfunction()
    test_app(app_old 1.0.0 WORKS)
    test_app(app_new 1.1.0 WORKS)
    test_app(app_ends 1.1.0 ENDS)
    test_app(app_mute 1.1.0 MUTE)
    test_app(app_liar 1.2.0 WORKS)

    add_executable(unit_tests tests/unit_tests.cpp)
    target_link_libraries(unit_tests PRIVATE self_update self_update_transport)
    target_include_directories(unit_tests PRIVATE src)
    if(NOT CMAKE_CROSSCOMPILING)
        enable_testing()
        add_test(NAME unit_tests COMMAND unit_tests)
    endif()
endif()
