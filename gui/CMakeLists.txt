cmake_minimum_required(VERSION 3.22)
project(nitrosense_gui VERSION 2.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# BamboUI resolution order:
# 1) Prebuilt BamboUI via -DBAMBOO_SOURCE_DIR=... -DBAMBOO_BUILD_DIR=...
# 2) Local checkout under third_party/bamboui
# 3) Automatic FetchContent from https://github.com/Scrakk-Team/bamboui.git
set(BAMBOO_SOURCE_DIR "" CACHE PATH "Path to BamboUI source directory")
set(BAMBOO_BUILD_DIR "" CACHE PATH "Path to prebuilt BamboUI build directory containing libbamboo.so")

if(BAMBOO_SOURCE_DIR AND BAMBOO_BUILD_DIR AND EXISTS "${BAMBOO_BUILD_DIR}/libbamboo.so")
    message(STATUS "Using prebuilt BamboUI from ${BAMBOO_BUILD_DIR}")
    add_library(bamboo SHARED IMPORTED GLOBAL)
    set_target_properties(bamboo PROPERTIES
        IMPORTED_LOCATION "${BAMBOO_BUILD_DIR}/libbamboo.so"
        INTERFACE_INCLUDE_DIRECTORIES "${BAMBOO_SOURCE_DIR}/include;${BAMBOO_BUILD_DIR}/generated")
    set(NITROSENSE_BAMBOO_LIB_FILE "${BAMBOO_BUILD_DIR}/libbamboo.so")
else()
    if(NOT BAMBOO_SOURCE_DIR)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/bamboui/CMakeLists.txt")
            set(BAMBOO_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/bamboui")
        endif()
    endif()

    if(BAMBOO_SOURCE_DIR AND EXISTS "${BAMBOO_SOURCE_DIR}/CMakeLists.txt")
        message(STATUS "Building BamboUI from local source: ${BAMBOO_SOURCE_DIR}")
        set(BAMBOO_VENDOR_DEPS OFF CACHE BOOL "" FORCE)
        add_subdirectory("${BAMBOO_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/bamboui" EXCLUDE_FROM_ALL)
    else()
        include(FetchContent)
        set(BAMBOO_VENDOR_DEPS OFF CACHE BOOL "" FORCE)
        FetchContent_Declare(bamboui
            GIT_REPOSITORY https://github.com/Scrakk-Team/bamboui.git
            GIT_TAG main
            GIT_SHALLOW TRUE)
        FetchContent_MakeAvailable(bamboui)
    endif()
    set(NITROSENSE_BAMBOO_LIB_FILE "$<TARGET_FILE:bamboo>")
endif()

find_package(Threads REQUIRED)

set(NITROSENSE_COMMON_SOURCES
    src/backend_client.cpp
    src/charts.cpp
    src/app_state.cpp
    src/views.cpp
)

add_executable(nitrosense-gui
    src/main.cpp
    ${NITROSENSE_COMMON_SOURCES}
)
target_link_libraries(nitrosense-gui PRIVATE bamboo Threads::Threads)
target_compile_options(nitrosense-gui PRIVATE -Wall -Wextra -Wno-unused-parameter)
set_target_properties(nitrosense-gui PROPERTIES
    BUILD_RPATH "$ORIGIN:${BAMBOO_BUILD_DIR}"
    INSTALL_RPATH "$ORIGIN"
)

option(NITROSENSE_BUILD_VERIFY "Build headless offscreen screenshot verification binary" ON)
if(NITROSENSE_BUILD_VERIFY)
    add_executable(nitrosense-gui-verify
        src/verify_headless.cpp
        ${NITROSENSE_COMMON_SOURCES}
    )
    target_link_libraries(nitrosense-gui-verify PRIVATE bamboo Threads::Threads)
    target_compile_options(nitrosense-gui-verify PRIVATE -Wall -Wextra -Wno-unused-parameter)
    set_target_properties(nitrosense-gui-verify PROPERTIES
        BUILD_RPATH "$ORIGIN:${BAMBOO_BUILD_DIR}"
    )
endif()

# Copy libbamboo.so alongside the built binary for clean portable execution
add_custom_command(TARGET nitrosense-gui POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${NITROSENSE_BAMBOO_LIB_FILE}"
        "$<TARGET_FILE_DIR:nitrosense-gui>/libbamboo.so"
    COMMENT "Staging libbamboo.so next to nitrosense-gui"
)
