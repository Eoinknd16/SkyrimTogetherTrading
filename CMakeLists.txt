cmake_minimum_required(VERSION 3.25)

project(
	TogetherTrade
	VERSION 0.1.0
	LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if("${PROJECT_SOURCE_DIR}" STREQUAL "${PROJECT_BINARY_DIR}")
	message(FATAL_ERROR "In-source builds are not allowed; use a build directory.")
endif()

# Anniversary-layout Skyrim only (1.6.629+, including 1.7.104), which is what Skyrim Together
# Reborn runs on. A combined SE+AE build leaves layout-dependent types such as ExtraDataList
# undersized (0x10 instead of the game's 0x20), so creating one corrupted the heap.
set(ENABLE_SKYRIM_SE OFF CACHE BOOL "" FORCE)
set(ENABLE_SKYRIM_AE ON CACHE BOOL "" FORCE)
set(ENABLE_SKYRIM_VR OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)

add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/lib/commonlibsse-ng" CommonLibSSE EXCLUDE_FROM_ALL)
get_target_property(COMMONLIB_SRC_DIR CommonLibSSE SOURCE_DIR)
include("${COMMONLIB_SRC_DIR}/cmake/CommonLibSSE.cmake")

set(SOURCES
	src/main.cpp
	src/Net.cpp
	src/Settings.cpp
	src/ItemCodec.cpp
	src/Ask.cpp
	src/Trade.cpp
)

add_commonlibsse_plugin(${PROJECT_NAME}
	AUTHOR "Eoinknd16"
	SOURCES ${SOURCES}
)

target_compile_features(${PROJECT_NAME} PRIVATE cxx_std_23)
target_compile_definitions(${PROJECT_NAME} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_include_directories(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_precompile_headers(${PROJECT_NAME} PRIVATE include/PCH.h)

if(MSVC)
	target_compile_options(${PROJECT_NAME} PRIVATE /permissive- /utf-8 /Zc:preprocessor /Zi)
	# Ship a .pdb with release builds so crash loggers can name our functions.
	target_link_options(${PROJECT_NAME} PRIVATE /DEBUG:FULL /OPT:REF /OPT:ICF)
endif()

# Lay out a ready-to-install mod folder:
#   dist/Data/SKSE/Plugins/TogetherTrade.dll (+ .pdb, .ini)
# CI adds dist/Data/TogetherTrade.esp (tools/make_esp.py).
set(DIST_DATA "${CMAKE_CURRENT_SOURCE_DIR}/dist/Data")
add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
	COMMAND "${CMAKE_COMMAND}" -E make_directory "${DIST_DATA}/SKSE/Plugins"
	COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:${PROJECT_NAME}>" "${DIST_DATA}/SKSE/Plugins"
	COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_PDB_FILE:${PROJECT_NAME}>" "${DIST_DATA}/SKSE/Plugins"
	COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/package/SKSE/Plugins/TogetherTrade.ini" "${DIST_DATA}/SKSE/Plugins"
	VERBATIM
)
