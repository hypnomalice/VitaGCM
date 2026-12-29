# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.16)

option(VITAGCM_HOST_ONLY "Build host-only VitaGCM library and tests without VitaSDK" OFF)
option(VITAGCM_BUILD_TESTS "Build VitaGCM host unit tests (CTest)" ON)

if(NOT VITAGCM_HOST_ONLY AND DEFINED ENV{VITASDK} AND NOT DEFINED CMAKE_TOOLCHAIN_FILE)
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "VitaSDK toolchain file")
endif()

project(VitaGCM VERSION 1.0.0 LANGUAGES C)

if(NOT VITAGCM_HOST_ONLY AND NOT VITA)
    message(STATUS "VitaSDK toolchain not active; enabling VITAGCM_HOST_ONLY=ON")
    set(VITAGCM_HOST_ONLY ON CACHE BOOL "" FORCE)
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

if(VITAGCM_HOST_ONLY)
    find_package(Threads REQUIRED)
    target_compile_definitions(VitaGCM PUBLIC VITAGCM_HOST_ONLY=1)
    target_compile_options(VitaGCM PRIVATE -Wall -Wextra -Wno-unused-parameter)
    target_link_libraries(VitaGCM PUBLIC Threads::Threads m)
else()
    target_compile_options(VitaGCM PRIVATE
        -Wall -Wextra -Wno-unused-parameter
        -ffunction-sections -fdata-sections
        -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
    )
    target_link_libraries(VitaGCM PUBLIC
        SceKernelThreadMgr_stub
        SceKernelDmacMgr_stub
        SceSysmem_stub
        SceIofilemgr_stub
        m
    )
endif()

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
if(VITAGCM_HOST_ONLY)
    if(UNIX)
        set(VITAGCM_PC_LIBS " -lm -lpthread")
    else()
        set(VITAGCM_PC_LIBS "")
    endif()
    set(VITAGCM_PC_CFLAGS " -DVITAGCM_HOST_ONLY=1")
else()
    set(VITAGCM_PC_LIBS " -lSceKernelThreadMgr_stub -lSceKernelDmacMgr_stub -lSceSysmem_stub -lSceIofilemgr_stub -lm")
    set(VITAGCM_PC_CFLAGS " -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard")
endif()
configure_file(
    cmake/vitagcm.pc.in
    "${CMAKE_CURRENT_BINARY_DIR}/vitagcm.pc"
    @ONLY
)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/vitagcm.pc"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
)

if(VITAGCM_HOST_ONLY AND VITAGCM_BUILD_TESTS)
    enable_testing()
    add_executable(test_vitagcm tests/test_vitagcm.c)
    target_link_libraries(test_vitagcm PRIVATE VitaGCM::VitaGCM)
    set_target_properties(test_vitagcm PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
    target_compile_options(test_vitagcm PRIVATE -Wall -Wextra -Wno-unused-parameter)
    add_test(NAME test_vitagcm COMMAND test_vitagcm)
endif()
