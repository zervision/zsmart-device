# zsmart-device host 单元测试（不依赖海思 SDK / 交叉工具链）。
#
#   cmake -S tests -B build-host-tests
#   cmake --build build-host-tests -j && ctest --test-dir build-host-tests
#
# 只测纯逻辑模块（配置加载/分层合并/归一化/校验/旧字段兼容），
# 被测源码直接取自 ../src，不复制、不 mock 内部实现。
cmake_minimum_required(VERSION 3.16)
project(zsmart_device_tests LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(ZDEVICE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." CACHE PATH "zsmart-device 仓库根")

if (NOT TARGET jsoncpp)
    add_library(jsoncpp STATIC
        "${ZDEVICE_ROOT}/3rdpart/jsoncpp/json_reader.cpp"
        "${ZDEVICE_ROOT}/3rdpart/jsoncpp/json_value.cpp"
        "${ZDEVICE_ROOT}/3rdpart/jsoncpp/json_writer.cpp")
    target_include_directories(jsoncpp PUBLIC "${ZDEVICE_ROOT}/3rdpart/jsoncpp")
    target_compile_options(jsoncpp PRIVATE -w)
endif ()

set(ZDEVICE_CONFIG_SOURCES
    "${ZDEVICE_ROOT}/src/config/runtime_config.cpp"
    "${ZDEVICE_ROOT}/src/config/config_json.cpp"
    "${ZDEVICE_ROOT}/src/config/config_parse.cpp"
    "${ZDEVICE_ROOT}/src/config/config_normalize.cpp"
    "${ZDEVICE_ROOT}/src/config/config_validate.cpp"
    "${ZDEVICE_ROOT}/src/config/config_legacy.cpp"
    "${ZDEVICE_ROOT}/src/config/config_apply.cpp"
    "${ZDEVICE_ROOT}/src/event/rules.cpp")

add_executable(test_runtime_config
    test_runtime_config.cpp
    ${ZDEVICE_CONFIG_SOURCES})
target_include_directories(test_runtime_config PRIVATE
    "${ZDEVICE_ROOT}/include"
    "${ZDEVICE_ROOT}/3rdpart/jsoncpp")
target_link_libraries(test_runtime_config PRIVATE jsoncpp)
target_compile_options(test_runtime_config PRIVATE -Wall -Wextra -Wno-unused-parameter)

add_executable(test_config_apply
    test_config_apply.cpp
    ${ZDEVICE_CONFIG_SOURCES})
target_include_directories(test_config_apply PRIVATE
    "${ZDEVICE_ROOT}/include"
    "${ZDEVICE_ROOT}/3rdpart/jsoncpp")
target_link_libraries(test_config_apply PRIVATE jsoncpp)
target_compile_options(test_config_apply PRIVATE -Wall -Wextra -Wno-unused-parameter)

enable_testing()
add_test(NAME runtime_config COMMAND test_runtime_config)
add_test(NAME config_apply COMMAND test_config_apply)

add_executable(test_config_secrets
    test_config_secrets.cpp
    "${ZDEVICE_ROOT}/src/web/config_secrets.cpp")
target_include_directories(test_config_secrets PRIVATE
    "${ZDEVICE_ROOT}/include"
    "${ZDEVICE_ROOT}/3rdpart/jsoncpp")
target_link_libraries(test_config_secrets PRIVATE jsoncpp)
target_compile_options(test_config_secrets PRIVATE -Wall -Wextra -Wno-unused-parameter)
add_test(NAME config_secrets COMMAND test_config_secrets)
