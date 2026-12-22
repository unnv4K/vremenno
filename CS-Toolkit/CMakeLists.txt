cmake_minimum_required(VERSION 3.24)
project(CSToolkit VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Git REQUIRED)
set(IMGUI_DIR "${CMAKE_BINARY_DIR}/_deps/imgui-src")
if(NOT EXISTS "${IMGUI_DIR}/imgui.cpp")
  file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/_deps")
  execute_process(
    COMMAND "${GIT_EXECUTABLE}" clone --depth 1 --branch v1.91.9b https://github.com/ocornut/imgui.git "${IMGUI_DIR}"
    RESULT_VARIABLE IMGUI_CLONE_RESULT
  )
  if(NOT IMGUI_CLONE_RESULT EQUAL 0)
    message(FATAL_ERROR "Failed to fetch Dear ImGui")
  endif()
endif()

add_executable(CSToolkit WIN32
  src/main.cpp
  src/app.rc
  ${IMGUI_DIR}/imgui.cpp
  ${IMGUI_DIR}/imgui_draw.cpp
  ${IMGUI_DIR}/imgui_tables.cpp
  ${IMGUI_DIR}/imgui_widgets.cpp
  ${IMGUI_DIR}/backends/imgui_impl_win32.cpp
  ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp
)

target_include_directories(CSToolkit PRIVATE "${IMGUI_DIR}" "${IMGUI_DIR}/backends")
target_compile_definitions(CSToolkit PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_link_libraries(CSToolkit PRIVATE d3d11 dxgi dwmapi)

if(MSVC)
  target_compile_options(CSToolkit PRIVATE /W4 /permissive- /utf-8)
endif()

set_target_properties(CSToolkit PROPERTIES OUTPUT_NAME "CS-Toolkit")
