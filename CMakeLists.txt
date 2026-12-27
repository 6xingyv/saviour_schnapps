cmake_minimum_required(VERSION 3.24)

project(SaviourSchnapps LANGUAGES C CXX)

if(NOT WIN32 OR NOT MSVC)
    message(FATAL_ERROR "SaviourSchnapps requires the Windows MSVC toolchain.")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR
   NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "^(x64|X64|AMD64)$")
    message(FATAL_ERROR "SaviourSchnapps requires an x64 MSVC target.")
endif()

# Match the standalone ASI's static CRT; Debug uses the debug static CRT.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(minhook STATIC
    third_party/minhook/src/buffer.c
    third_party/minhook/src/hook.c
    third_party/minhook/src/trampoline.c
    third_party/minhook/src/hde/hde64.c
)
target_include_directories(minhook PUBLIC third_party/minhook/include)

add_library(SaviourSchnapps MODULE
    src/plugin.cpp
    src/checkpoint.hpp
    src/mission_names.hpp
    src/native.hpp
    src/rbf0.hpp
    src/replay.hpp
    src/signatures.hpp
    src/store.hpp
    src/story_ids.hpp
    src/thumbs.hpp
    src/vm_patch.hpp
    src/extras.inl
    src/flow.inl
    src/strip.inl
    src/tabs.inl
    src/writer.inl
)
target_compile_options(SaviourSchnapps PRIVATE /utf-8 /EHsc /W4)
target_link_libraries(SaviourSchnapps PRIVATE minhook user32 gdi32 psapi ole32)
target_link_options(SaviourSchnapps PRIVATE /INCREMENTAL:NO)
set_target_properties(SaviourSchnapps PROPERTIES PREFIX "" SUFFIX ".asi")

option(BUILD_TESTING "Build the standalone offline safety check" OFF)
include(CTest)
if(BUILD_TESTING)
    add_executable(SaviourSchnapps_safety tests/safety.cpp)
    target_include_directories(SaviourSchnapps_safety PRIVATE src)
    target_compile_options(SaviourSchnapps_safety PRIVATE /utf-8 /EHsc /W4)
    add_test(NAME SaviourSchnapps.safety COMMAND SaviourSchnapps_safety)
endif()

install(TARGETS SaviourSchnapps RUNTIME DESTINATION . LIBRARY DESTINATION .)
install(FILES SaviourSchnapps.ini README.md DESTINATION .)
install(FILES third_party/minhook/LICENSE.txt
    DESTINATION licenses RENAME MinHook-LICENSE.txt)
install(FILES third_party/story-notice.txt DESTINATION licenses)
