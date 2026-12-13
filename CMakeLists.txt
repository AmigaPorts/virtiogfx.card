# SPDX-License-Identifier: MPL-2.0
cmake_minimum_required(VERSION 3.14.0)
project(virtiogfx.card LANGUAGES C VERSION 0.1)

set(CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")

include(CPM-init)
get_verstring(VERSTRING)

if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    set(CMAKE_INSTALL_PREFIX "${CMAKE_SOURCE_DIR}/install" CACHE PATH "Install path" FORCE)
endif()

add_library(virtiogfx_core STATIC
    src/transport.c
    src/display.c
)
target_include_directories(virtiogfx_core PRIVATE include/internal)
target_compile_options(virtiogfx_core PRIVATE -O2 -ffreestanding -fno-common -Wall -Wextra -Werror)

if(AMIGAOS4)
    target_sources(virtiogfx_core PRIVATE src/os4/dma.c src/os4/mode.c src/os4/scanout.c src/os4/board.c)
    target_compile_options(virtiogfx_core PRIVATE -msdata=none -fno-pic -fno-unwind-tables -fno-asynchronous-unwind-tables)

    option(VIRTIOGPU_OS4_DIAGNOSTIC "Build the pre-DOS VirtIO scanout diagnostic" OFF)
    option(VIRTIOGPU_OS4_CARD "Build the native Picasso96 Kickstart module" OFF)
    if((VIRTIOGPU_OS4_DIAGNOSTIC OR VIRTIOGPU_OS4_CARD) AND NOT TARGET pcie)
        CPMGetPackage(pcie.library)
    endif()

    if(TARGET pcie)
        target_sources(virtiogfx_core PRIVATE src/os4/pci.c)
        target_link_libraries(virtiogfx_core PRIVATE pcie)
    endif()

    function(add_virtio_module target source)
        add_executable(${target} ${source})
        target_include_directories(${target} PRIVATE include/internal)
        target_link_libraries(${target} PRIVATE virtiogfx_core gcc)
        target_compile_options(${target} PRIVATE -O2 -ffreestanding -fno-common -fno-pic -msdata=none
            -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror)
        target_link_options(${target} PRIVATE -nostdlib -nostartfiles -Wl,--emit-relocs,-e,0
            -Wl,-T${CMAKE_CURRENT_SOURCE_DIR}/src/os4/module.lds)
        set_target_properties(${target} PROPERTIES LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/os4/module.lds)
    endfunction()

    if(VIRTIOGPU_OS4_DIAGNOSTIC)
        add_virtio_module(VirtioGpuTest.kmod src/os4/diagnostic.c)
    endif()

    if(VIRTIOGPU_OS4_CARD)
        add_virtio_module(virtiogfx.card src/os4/resident.c)
        target_compile_definitions(virtiogfx.card PRIVATE
            VERSION_STRING="${VERSTRING}"
            LIBRARY_VERSION=${PROJECT_VERSION_MAJOR}
            LIBRARY_REVISION=${PROJECT_VERSION_MINOR}
            LIBRARY_NAME="${PROJECT_NAME}"
        )
        install(TARGETS virtiogfx.card DESTINATION Kickstart)
    endif()
    return()
endif()

target_compile_options(virtiogfx_core PRIVATE -m68040 -fomit-frame-pointer -fno-builtin)

if(NOT TARGET pcie)
    CPMGetPackage(pcie.library)
endif()

sfdc(sfd/virtiogfxcard_lib.sfd)

add_executable(virtiogfx.card
    src/m68k/main.c
    src/m68k/hardware.c
)
target_include_directories(virtiogfx.card PRIVATE include/internal)
target_compile_definitions(virtiogfx.card PRIVATE
    VERSION_STRING="${VERSTRING}"
    LIBRARY_VERSION=${PROJECT_VERSION_MAJOR}
    LIBRARY_REVISION=${PROJECT_VERSION_MINOR}
    LIBRARY_NAME="${PROJECT_NAME}"
)
target_compile_options(virtiogfx.card PRIVATE -Os -m68040 -fomit-frame-pointer
    -ffreestanding -fno-builtin -fno-common -Wall -Wextra -Werror)
set_property(TARGET virtiogfx.card APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/ldscript.lds")
target_link_options(virtiogfx.card PRIVATE -m68020 -nostdlib -nostartfiles -s
    "-Wl,-T${CMAKE_CURRENT_SOURCE_DIR}/ldscript.lds"
    "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/virtiogfx.card.map")
target_link_libraries(virtiogfx.card PRIVATE virtiogfx_core virtiogfxcard pcie gcc)

check_rom(virtiogfx.card virtiogfx.card)

enable_testing()
add_test(NAME virtiogfxcard_abi COMMAND "${CMAKE_COMMAND}"
    "-DCARD_PRAGMAS=${CMAKE_CURRENT_BINARY_DIR}/include/pragmas/virtiogfxcard_pragmas.h"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_abi.cmake")

install(TARGETS virtiogfx.card DESTINATION Libs/Picasso96)
install(DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/include/" DESTINATION include)
install(FILES sfd/virtiogfxcard_lib.sfd DESTINATION sfd)
install(FILES README.md LICENSE DESTINATION .)
