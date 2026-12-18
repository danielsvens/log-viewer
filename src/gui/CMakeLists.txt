cmake_minimum_required(VERSION 3.16)
project(log_viewer_gui LANGUAGES C)
include(FetchContent)
set(RAVEN_BUILD_WEB OFF CACHE BOOL "" FORCE)
set(RAVEN_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(RAVEN_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(RAVEN_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(raven GIT_REPOSITORY https://github.com/oscar-soirey/Raven.git GIT_TAG 019ab35d039897ef427dee89092c5602b99f5abf)
FetchContent_MakeAvailable(raven)
find_package(Git REQUIRED)
set(LOG_VIEWER_MOLTENVK_LIBRARY "" CACHE FILEPATH "Optional macOS static MoltenVK library")
set(raven_patches raven-table-spans.patch raven-json-tokens.patch raven-table-header.patch raven-tab-strip.patch raven-splitter.patch)
if(APPLE AND LOG_VIEWER_MOLTENVK_LIBRARY)
  list(APPEND raven_patches raven-static-moltenvk.patch)
endif()
foreach(raven_patch IN LISTS raven_patches)
  set(patch_path "${CMAKE_CURRENT_SOURCE_DIR}/${raven_patch}")
  execute_process(
    COMMAND "${GIT_EXECUTABLE}" apply --reverse --check "${patch_path}"
    WORKING_DIRECTORY "${raven_SOURCE_DIR}"
    RESULT_VARIABLE patch_applied
    ERROR_QUIET
  )
  if(NOT patch_applied EQUAL 0)
    execute_process(
      COMMAND "${GIT_EXECUTABLE}" apply "${patch_path}"
      WORKING_DIRECTORY "${raven_SOURCE_DIR}"
      RESULT_VARIABLE patch_result
    )
    if(NOT patch_result EQUAL 0)
      message(FATAL_ERROR "Could not apply ${raven_patch} to Raven")
    endif()
  endif()
endforeach()

if(APPLE AND LOG_VIEWER_MOLTENVK_LIBRARY)
  target_compile_definitions(raven PRIVATE LOG_VIEWER_STATIC_MOLTENVK)
  target_link_libraries(raven PRIVATE "${LOG_VIEWER_MOLTENVK_LIBRARY}" c++ objc)
  foreach(framework IN ITEMS CoreFoundation CoreGraphics Foundation IOKit IOSurface)
    find_library(LOG_VIEWER_${framework} ${framework} REQUIRED)
    target_link_libraries(raven PRIVATE "${LOG_VIEWER_${framework}}")
  endforeach()
endif()

file(GLOB CORE CONFIGURE_DEPENDS ../core/*.c)
set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
add_library(gui_workspace STATIC field_mapping.c log_style.c keyboard.c workspace.c saved_queries.c saved_query_store.c viewport.c explorer.c tabs.c inspector.c ../app/session.c ../app/options.c ${CORE})
target_include_directories(gui_workspace PUBLIC . ../../include)
target_compile_definitions(gui_workspace PUBLIC _GNU_SOURCE _DEFAULT_SOURCE _FILE_OFFSET_BITS=64 _XOPEN_SOURCE=700)
target_link_libraries(gui_workspace PUBLIC raven::raven pthread)

if(APPLE)
  target_compile_definitions(gui_workspace PUBLIC _DARWIN_C_SOURCE)
endif()

add_executable(log-viewer-gui gui.c open_session.c)
target_link_libraries(log-viewer-gui PRIVATE gui_workspace)

add_executable(gui-test EXCLUDE_FROM_ALL ../../tests/gui_test.c)
target_link_libraries(gui-test PRIVATE gui_workspace)

if(APPLE AND LOG_VIEWER_MOLTENVK_LIBRARY AND CMAKE_C_COMPILER_ID STREQUAL "GNU")
  execute_process(
    COMMAND xcrun clang -print-resource-dir
    OUTPUT_VARIABLE clang_resource_dir
    OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE clang_result
  )
  set(clang_runtime "${clang_resource_dir}/lib/darwin/libclang_rt.osx.a")
  if(NOT clang_result EQUAL 0 OR NOT EXISTS "${clang_runtime}")
    message(FATAL_ERROR "Could not find Clang's macOS runtime for Raven and MoltenVK")
  endif()
  target_link_libraries(raven PRIVATE "${clang_runtime}")
  target_link_options(log-viewer-gui PRIVATE -static-libgcc)
  target_link_options(gui-test PRIVATE -static-libgcc)
endif()
