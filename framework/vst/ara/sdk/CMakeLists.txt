# SPDX-License-Identifier: GPL-3.0-only
#
# FontDaw
# The notation-first DAW
#
# Copyright (C) 2026 FontDaw contributors
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License version 3 as
# published by the Free Software Foundation.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.

# The ARA SDK (Celemony, Apache-2.0): ARA_API (the C interface) and the host dispatch helpers of
# ARA_Library, pinned to the commits of the releases/2.3.0 tags. Fetched by commit like other
# pinned sources (FontDaw: src/importexport/mnx); a full 40-character commit ID fixes the content,
# never a tag. Fetch only: no submodules, and the SDK's own CMake projects are not used.
#
# Offline builds: point FETCHCONTENT_SOURCE_DIR_ARA_API and FETCHCONTENT_SOURCE_DIR_ARA_LIBRARY at
# checkouts of those commits (in folders named ARA_API and ARA_Library), or set
# FETCHCONTENT_FULLY_DISCONNECTED=ON once _deps/arasdk is filled.

include(FetchContent)

# The default place: both side by side under the build folder
set(ARA_SDK_DEFAULT_DIR ${CMAKE_BINARY_DIR}/_deps/arasdk)

FetchContent_Declare(
    ara_api
    GIT_REPOSITORY https://github.com/Celemony/ARA_API.git
    GIT_TAG        65ec5c43b943a48cb5446f448a0492db6af8534b # releases/2.3.0
    GIT_SUBMODULES ""
    SOURCE_DIR     ${ARA_SDK_DEFAULT_DIR}/ARA_API
    SOURCE_SUBDIR  no-cmake-project # sources only: the SDK's own CMake projects are not used
)
FetchContent_Declare(
    ara_library
    GIT_REPOSITORY https://github.com/Celemony/ARA_Library.git
    GIT_TAG        d18a6a5e489816316be84a9de0eaf7307bc1abe4 # releases/2.3.0
    GIT_SUBMODULES ""
    SOURCE_DIR     ${ARA_SDK_DEFAULT_DIR}/ARA_Library
    SOURCE_SUBDIR  no-cmake-project
)

FetchContent_MakeAvailable(ara_api ara_library)

# Where the sources are: the default place, or the checkouts named by FETCHCONTENT_SOURCE_DIR_ARA_API
# and FETCHCONTENT_SOURCE_DIR_ARA_LIBRARY. The headers include each other as "ARA_API/..." and
# "ARA_Library/...", so each checkout must be in a folder of that name; the include paths are the
# folders that hold them.
foreach(_ara_dir IN ITEMS "${ara_api_SOURCE_DIR}|ARA_API" "${ara_library_SOURCE_DIR}|ARA_Library")
    string(REPLACE "|" ";" _ara_pair "${_ara_dir}")
    list(GET _ara_pair 0 _ara_path)
    list(GET _ara_pair 1 _ara_name)
    get_filename_component(_ara_leaf "${_ara_path}" NAME)
    if (NOT _ara_leaf STREQUAL _ara_name)
        message(FATAL_ERROR "[arasdk] the checkout ${_ara_path} must be in a folder named ${_ara_name}")
    endif()
endforeach()
get_filename_component(ARA_API_PARENT_DIR "${ara_api_SOURCE_DIR}" DIRECTORY)
get_filename_component(ARA_LIBRARY_PARENT_DIR "${ara_library_SOURCE_DIR}" DIRECTORY)

muse_create_thirdparty_module(arasdk)

target_sources(arasdk PRIVATE
    ${ara_library_SOURCE_DIR}/Dispatch/ARAHostDispatch.cpp
    ${ara_library_SOURCE_DIR}/Debug/ARADebug.c
)

target_include_directories(arasdk PUBLIC ${ARA_API_PARENT_DIR} ${ARA_LIBRARY_PARENT_DIR})

# The SDK's own debug output and internal asserts stay off in every build
target_compile_definitions(arasdk PUBLIC
    ARA_ENABLE_DEBUG_OUTPUT=0
    ARA_ENABLE_INTERNAL_ASSERTS=0
)
