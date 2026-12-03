cmake_minimum_required(VERSION 3.10)

set(BOREALIS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/library/borealis)
set(BOREALIS_LIBRARY ${BOREALIS_DIR}/library)

include(${BOREALIS_LIBRARY}/cmake/commonOption.cmake)

option(USE_SHARED_LIB "Whether to use shared libs provided by system" OFF)
cmake_dependent_option(USE_SYSTEM_FMT "" OFF "NOT USE_SHARED_LIB" ON)
cmake_dependent_option(USE_SYSTEM_TINYXML2 "" OFF "NOT USE_SHARED_LIB" ON)
cmake_dependent_option(USE_SYSTEM_TWEENY "" OFF "NOT USE_SHARED_LIB" ON)

# ON: link a C++ stand-in for the Rust core (canned data, local test images) instead of rust/.
option(YOMI_STUB_CORE "Link the C++ stub core (UI testing without the Rust core)" OFF)

if (APPLE AND PLATFORM_DESKTOP)
    # Homebrew libs are single-arch; build for the host only.
    set(CMAKE_OSX_ARCHITECTURES "${CMAKE_HOST_SYSTEM_PROCESSOR}" CACHE STRING "" FORCE)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "" FORCE)
endif ()

include(${BOREALIS_LIBRARY}/cmake/toolchain.cmake)

project(Comicat)
set(VERSION_MAJOR "0")
set(VERSION_MINOR "3")
set(VERSION_ALTER "0")
set(VERSION_BUILD "0")
set(PACKAGE_NAME "com.nxzoo.comicat")
set(PROJECT_AUTHOR "NX Zoo")
set(PROJECT_TITLE "漫猫")
set(PROJECT_TITLEID "0x05a7d10000000000")
set(VITA_TITLEID "NXZO00002")  # PS Vita: 4 letters + 5 digits (VidFox 1, Comicat 2, NiuTV 3)
set(PROJECT_ICON ${CMAKE_CURRENT_SOURCE_DIR}/resources/icon/comicat.jpg)
set(PROJECT_RESOURCES ${CMAKE_CURRENT_SOURCE_DIR}/resources)

# borealis' CMake expects to be added from its own root.
add_subdirectory(${BOREALIS_LIBRARY} borealis)

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
if (PLATFORM_PSV)
    include(psv/nxzoo_psv.cmake)
    set(CURL_STATIC_LDFLAGS ${NXZOO_PSV_CURL_LIBS})
else ()
    pkg_check_modules(CURL REQUIRED libcurl)
endif ()
pkg_check_modules(XML2 REQUIRED libxml-2.0)
pkg_check_modules(WEBP REQUIRED libwebp)

file(GLOB_RECURSE MAIN_SRC CONFIGURE_DEPENDS src/app/*.cpp src/core/*.cpp src/nxzoo/*.cpp)
list(FILTER MAIN_SRC EXCLUDE REGEX ".*/stub_core\\.cpp$")
if (NOT YOMI_STUB_CORE)
    # The C++ host under the Rust core (threads, files, clock; libcurl); owned by src/host.
    file(GLOB_RECURSE HOST_SRC CONFIGURE_DEPENDS src/host/*.cpp)
    list(APPEND MAIN_SRC ${HOST_SRC})
endif ()

set(RUST_DIR ${CMAKE_CURRENT_SOURCE_DIR}/rust)
if (YOMI_STUB_CORE)
    list(APPEND MAIN_SRC src/core/stub_core.cpp)
else ()
    # The core is the Rust crate in rust/ (yomi-core), built as a static library. Switch: nightly
    # cargo with -Zbuild-std (tools/docker image).
    if (PLATFORM_PSV)
        # The vita image has no Rust: tools/build_psv.sh builds this first in the nxzoo-build image.
        set(RUST_TARGET armv7-sony-vita-newlibeabihf)
        set(RUST_LIB ${RUST_DIR}/target/${RUST_TARGET}/release/libyomi_core.a)
    elseif (PLATFORM_SWITCH)
        set(RUST_TARGET aarch64-nintendo-switch-freestanding)
        set(RUST_LIB ${RUST_DIR}/target/${RUST_TARGET}/release/libyomi_core.a)
        set(RUST_CMD cargo build --release -Zbuild-std=core,alloc --target ${RUST_TARGET})
    else ()
        set(RUST_LIB ${RUST_DIR}/target/release/libyomi_core.a)
        set(RUST_CMD cargo build --release)
    endif ()
    file(GLOB_RECURSE RUST_SRC CONFIGURE_DEPENDS ${RUST_DIR}/src/*.rs)
    if (PLATFORM_PSV)
        add_custom_target(yomi_core_rust)
    else ()
    add_custom_command(OUTPUT ${RUST_LIB}
            COMMAND ${RUST_CMD}
            WORKING_DIRECTORY ${RUST_DIR}
            DEPENDS ${RUST_SRC} ${RUST_DIR}/Cargo.toml
            COMMENT "Building the Rust core (yomi-core)"
            USES_TERMINAL)
    add_custom_target(yomi_core_rust DEPENDS ${RUST_LIB})
    endif ()
endif ()
if (PLATFORM_SWITCH)
    list(APPEND MAIN_SRC ${BOREALIS_LIBRARY}/lib/platforms/switch/switch_wrapper.c)
endif ()

program_target(${PROJECT_NAME} "${MAIN_SRC}")
if (NOT YOMI_STUB_CORE)
    add_dependencies(${PROJECT_NAME} yomi_core_rust)
endif ()
set_target_properties(${PROJECT_NAME} PROPERTIES CXX_STANDARD 17)
# Version shown in the title bar; version.cpp is touched on every build so its build time is fresh.
target_compile_definitions(${PROJECT_NAME} PRIVATE YOMI_VERSION="${VERSION_MAJOR}.${VERSION_MINOR}.${VERSION_ALTER}")
add_custom_target(yomi_build_stamp COMMAND ${CMAKE_COMMAND} -E touch ${CMAKE_CURRENT_SOURCE_DIR}/src/app/version.cpp)
add_dependencies(${PROJECT_NAME} yomi_build_stamp)

target_include_directories(${PROJECT_NAME} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CURL_INCLUDE_DIRS} ${XML2_INCLUDE_DIRS} ${WEBP_INCLUDE_DIRS})
if (YOMI_STUB_CORE)
    # The stub implements the contract header itself.
    target_compile_definitions(${PROJECT_NAME} PRIVATE
            YOMI_STUB_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tools/stub")
elseif (EXISTS ${RUST_DIR}/include/yomi_core.h)
    target_include_directories(${PROJECT_NAME} PRIVATE ${RUST_DIR}/include)
    target_compile_definitions(${PROJECT_NAME} PRIVATE YOMI_REAL_HEADER=1)
endif ()

if (PLATFORM_PSV)
    # vitasdk's curl (mbedTLS), libxml2 and libwebp.
    nxzoo_psv_strip_pthread(WEBP_STATIC_LDFLAGS XML2_STATIC_LDFLAGS)
    target_link_libraries(${PROJECT_NAME} PRIVATE ${RUST_LIB} ${WEBP_STATIC_LDFLAGS} ${CURL_STATIC_LDFLAGS}
            ${XML2_STATIC_LDFLAGS} ${NXZOO_PSV_SYSTEM_LIBS})
elseif (PLATFORM_SWITCH)
    # Static link: use the full dependency lists from pkg-config --static.
    # tools/build_curl_switch.sh builds curl on mbedTLS: devkitPro's curl goes through the system
    # ssl service, which allows ~8 connections per app ("SSL connect error" past that).
    # It links our own mbedTLS 3.6 (TLS 1.3), not the portlibs' 2.28 (TLS 1.2 only).
    set(CURL_SWITCH_LIB ${CMAKE_CURRENT_SOURCE_DIR}/library/curl-switch/lib)
    set(MBED_SWITCH_LIB ${CMAKE_CURRENT_SOURCE_DIR}/library/mbedtls-switch/lib)
    if (EXISTS ${CURL_SWITCH_LIB}/libcurl.a AND EXISTS ${MBED_SWITCH_LIB}/libmbedtls.a)
        list(TRANSFORM CURL_STATIC_LDFLAGS REPLACE "^-lcurl$" "${CURL_SWITCH_LIB}/libcurl.a")
        list(APPEND CURL_STATIC_LDFLAGS ${MBED_SWITCH_LIB}/libmbedtls.a ${MBED_SWITCH_LIB}/libmbedx509.a
            ${MBED_SWITCH_LIB}/libmbedcrypto.a -lz -lnx)
    else ()
        message(WARNING "library/curl-switch missing: run tools/build_curl_switch.sh (system TLS, ~8 connections)")
    endif ()
    if (YOMI_STUB_CORE)
        target_link_libraries(${PROJECT_NAME} PRIVATE ${WEBP_STATIC_LDFLAGS} ${CURL_STATIC_LDFLAGS} ${XML2_STATIC_LDFLAGS})
    else ()
        target_link_libraries(${PROJECT_NAME} PRIVATE ${RUST_LIB} ${WEBP_STATIC_LDFLAGS} ${CURL_STATIC_LDFLAGS} ${XML2_STATIC_LDFLAGS})
    endif ()
else ()
    target_link_directories(${PROJECT_NAME} PRIVATE ${WEBP_LIBRARY_DIRS} ${CURL_LIBRARY_DIRS} ${XML2_LIBRARY_DIRS})
    if (YOMI_STUB_CORE)
        target_link_libraries(${PROJECT_NAME} PRIVATE ${WEBP_LIBRARIES} ${CURL_LIBRARIES} ${XML2_LIBRARIES})
    else ()
        target_link_libraries(${PROJECT_NAME} PRIVATE ${RUST_LIB} ${WEBP_LIBRARIES} ${CURL_LIBRARIES} ${XML2_LIBRARIES})
        if (APPLE)
            target_link_libraries(${PROJECT_NAME} PRIVATE "-framework Security" "-framework CoreFoundation" resolv)
        endif ()
    endif ()
endif ()
target_include_directories(${PROJECT_NAME} PRIVATE ${APP_PLATFORM_INCLUDE})
target_compile_options(${PROJECT_NAME} PRIVATE -ffunction-sections -fdata-sections ${APP_PLATFORM_OPTION})
target_link_libraries(${PROJECT_NAME} PRIVATE borealis ${APP_PLATFORM_LIB} ${CMAKE_THREAD_LIBS_INIT})

if (PLATFORM_DESKTOP)
    add_custom_target(${PROJECT_NAME}.data
            COMMAND "${CMAKE_COMMAND}" -E copy_directory ${PROJECT_RESOURCES} ${CMAKE_CURRENT_BINARY_DIR}/resources
            # The desktop build uses the Switch system fonts that borealis ships (not kept in this repo).
            COMMAND "${CMAKE_COMMAND}" -E copy_directory ${BOREALIS_DIR}/resources/font ${CMAKE_CURRENT_BINARY_DIR}/resources/font)
    add_dependencies(${PROJECT_NAME} ${PROJECT_NAME}.data)
elseif (PLATFORM_SWITCH)
    add_custom_target(${PROJECT_NAME}.nro DEPENDS ${PROJECT_NAME}
            COMMAND ${NX_NACPTOOL_EXE} --create "${PROJECT_TITLE}" "${PROJECT_AUTHOR}"
                "${VERSION_MAJOR}.${VERSION_MINOR}.${VERSION_ALTER}" ${PROJECT_NAME}.nacp --titleid=${PROJECT_TITLEID}
            COMMAND ${CMAKE_COMMAND} -E copy_directory ${PROJECT_RESOURCES} ${CMAKE_BINARY_DIR}/resources
            # The Switch has these two as system shared fonts; font/font.ttf (Noto Sans SC) stays.
            COMMAND ${CMAKE_COMMAND} -E remove -f ${CMAKE_BINARY_DIR}/resources/font/switch_font.ttf
                ${CMAKE_BINARY_DIR}/resources/font/switch_icons.ttf
            COMMAND ${NX_ELF2NRO_EXE} ${PROJECT_NAME}.elf ${PROJECT_NAME}.nro --icon=${PROJECT_ICON}
                --nacp=${PROJECT_NAME}.nacp --romfsdir=${CMAKE_BINARY_DIR}/resources
            ALL)
elseif (PLATFORM_PSV)
    nxzoo_psv_package(${PROJECT_NAME})
endif ()
