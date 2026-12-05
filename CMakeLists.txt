cmake_minimum_required(VERSION 3.20)
project(FileIndexer VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 两个 XGstudio 库的位置，换机器时 -DVCUI_DIR=... -DXGCORE_DIR=... 覆盖即可
set(VCUI_DIR    "D:/XGstudio/VCUI"      CACHE PATH "XGStudio-cpp-UI 源码目录")
set(XGCORE_DIR  "D:/XGstudio/cpploclib" CACHE PATH "cpploclib 源码目录")

# --- XGStudio-cpp-UI：只要静态库，不要它的示例 ---
set(VCUI_BUILD_DEMO OFF CACHE BOOL "" FORCE)
set(VCUI_BUILD_SHARED OFF CACHE BOOL "" FORCE)
add_subdirectory(${VCUI_DIR} ${CMAKE_BINARY_DIR}/vcui)

# --- cpploclib：只编我们用的四个模块 ---
foreach(mod LOG PROC CRYPTO PATCH NET SECURE SHELL CRASH CORE)
    set(CPPLOCLIB_BUILD_${mod} OFF CACHE BOOL "" FORCE)
endforeach()
set(CPPLOCLIB_BUILD_FS ON CACHE BOOL "" FORCE)
set(CPPLOCLIB_BUILD_CFG ON CACHE BOOL "" FORCE)
set(CPPLOCLIB_BUILD_THREAD ON CACHE BOOL "" FORCE)
set(CPPLOCLIB_BUILD_WATCH ON CACHE BOOL "" FORCE)
set(CPPLOCLIB_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
set(CPPLOCLIB_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(${XGCORE_DIR} ${CMAKE_BINARY_DIR}/cpploclib)

add_executable(FileIndexer WIN32
    src/main.cpp
    src/Indexer.cpp
    src/Pinyin.cpp
    src/TextFile.cpp
)

target_include_directories(FileIndexer PRIVATE src)
target_compile_definitions(FileIndexer PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(FileIndexer PRIVATE /utf-8 /W3)
target_link_libraries(FileIndexer PRIVATE
    VCUI::vcui
    XGFS::xgfs
    XGCFG::xgcfg
    XGTHREAD::xgthread
    XGWATCH::xgwatch
    shell32 ole32 shlwapi
)

# 调试时把 index.json 放在 exe 旁边，Release 也一样，绿色便携
set_target_properties(FileIndexer PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
