# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.16)

if(DEFINED ENV{VITASDK} AND NOT DEFINED CMAKE_TOOLCHAIN_FILE)
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "VitaSDK toolchain file")
endif()

project(VitaGCM VERSION 1.0.0 LANGUAGES C)

if(NOT VITA)
    message(FATAL_ERROR "VitaGCM requires the PS Vita (VitaSDK) toolchain")
endif()

add_library(VitaGCM STATIC
    src/vgcm_os.c
    src/vgcm_mem.c
    src/vgcm_dvd.c
    src/vgcm_card.c
)
add_library(VitaGCM::VitaGCM ALIAS VitaGCM)

set_target_properties(VitaGCM PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
)

target_include_directories(VitaGCM
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_compile_options(VitaGCM PRIVATE
    -Wall -Wextra -Wno-unused-parameter
    -ffunction-sections -fdata-sections
    -mcpu=cortex-a9 -mfpu=neon
)

target_link_libraries(VitaGCM PUBLIC
    SceKernelThreadMgr_stub
    SceSysmem_stub
    SceIofilemgr_stub
    m
)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

install(TARGETS VitaGCM
    EXPORT VitaGCMTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/vitagcm DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT VitaGCMTargets
    FILE VitaGCMTargets.cmake
    NAMESPACE VitaGCM::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/VitaGCM
)
configure_package_config_file(
    cmake/VitaGCMConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/VitaGCMConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/VitaGCM
)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/VitaGCMConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/VitaGCMConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/VitaGCMConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/VitaGCM
)
configure_file(
    cmake/vitagcm.pc.in
    "${CMAKE_CURRENT_BINARY_DIR}/vitagcm.pc"
    @ONLY
)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/vitagcm.pc"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
)
