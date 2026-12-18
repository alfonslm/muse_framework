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
# checkouts of those commits, or set FETCHCONTENT_FULLY_DISCONNECTED=ON once _deps/arasdk is filled.
# The two repositories must sit side by side in folders named ARA_API and ARA_Library: their
# headers include each other as "ARA_API/..." and "ARA_Library/...".

include(FetchContent)

set(ARA_SDK_DIR ${CMAKE_BINARY_DIR}/_deps/arasdk)

FetchContent_Declare(
    ara_api
    GIT_REPOSITORY https://github.com/Celemony/ARA_API.git
    GIT_TAG        65ec5c43b943a48cb5446f448a0492db6af8534b # releases/2.3.0
    SOURCE_DIR     ${ARA_SDK_DIR}/ARA_API
    GIT_SUBMODULES ""
    SOURCE_SUBDIR  no-cmake-project # sources only: the SDK's own CMake projects are not used
)
FetchContent_Declare(
    ara_library
    GIT_REPOSITORY https://github.com/Celemony/ARA_Library.git
    GIT_TAG        d18a6a5e489816316be84a9de0eaf7307bc1abe4 # releases/2.3.0
    SOURCE_DIR     ${ARA_SDK_DIR}/ARA_Library
    GIT_SUBMODULES ""
    SOURCE_SUBDIR  no-cmake-project
)

FetchContent_MakeAvailable(ara_api ara_library)

muse_create_thirdparty_module(arasdk)

target_sources(arasdk PRIVATE
    ${ARA_SDK_DIR}/ARA_Library/Dispatch/ARAHostDispatch.cpp
    ${ARA_SDK_DIR}/ARA_Library/Debug/ARADebug.c
)

target_include_directories(arasdk PUBLIC ${ARA_SDK_DIR})

# The SDK's own debug output and internal asserts stay off in every build
target_compile_definitions(arasdk PUBLIC
    ARA_ENABLE_DEBUG_OUTPUT=0
    ARA_ENABLE_INTERNAL_ASSERTS=0
)

set_property(GLOBAL PROPERTY arasdk_SOURCE_DIR ${ARA_SDK_DIR})
