cmake_minimum_required(VERSION 3.16)
project(omniscope_sdk VERSION 1.0.0 LANGUAGES C CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(OMNISCOPE_BUILD_TESTS "Build OmniScope C++ unit tests" OFF)
if(OMNISCOPE_BUILD_TESTS)
    enable_testing()
endif()

# 同一配置内同时提供两个版本；用户工程通过链接目标选择：
#   target_link_libraries(robot_node PRIVATE OmniScope::Cpp)       # 主机端 C++17 遥测/标记/录放
#   target_link_libraries(mcu_fw     PRIVATE OmniScope::Embedded)  # 单片机纯 C99 SWD 邮箱
add_subdirectory(cpp)
# Watch 表把变量地址写成 4 字节。64 位主机（x86_64 / Jetson NX）上 void* 是 8 字节，
# 布局断言会失败。这些目标只链接 OmniScope::Cpp，不编 Embedded。
if(CMAKE_SIZEOF_VOID_P EQUAL 4)
  add_subdirectory(embedded)
else()
  message(STATUS "[OmniScope] Embedded SDK skipped (pointer is ${CMAKE_SIZEOF_VOID_P} bytes, need 4)")
endif()

# -----------------------------------------------------------------------------
# 安装与导出配置
# -----------------------------------------------------------------------------
export(EXPORT OmniScopeTargets
    FILE "${CMAKE_CURRENT_BINARY_DIR}/OmniScopeTargets.cmake"
    NAMESPACE OmniScope::
)

set(PACKAGE_CONFIG_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/OmniScope")

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/OmniScopeConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/OmniScopeConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/OmniScopeConfig.cmake"
    INSTALL_DESTINATION "${PACKAGE_CONFIG_DESTINATION}"
)

install(EXPORT OmniScopeTargets
    FILE OmniScopeTargets.cmake
    NAMESPACE OmniScope::
    DESTINATION "${PACKAGE_CONFIG_DESTINATION}"
)

install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/OmniScopeConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/OmniScopeConfigVersion.cmake"
    DESTINATION "${PACKAGE_CONFIG_DESTINATION}"
)
