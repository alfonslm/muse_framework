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

# Celemony's ARATestPlugIn (ARA_Examples, Apache-2.0), a real ARA plug-in for the VST tests. Test
# only: built just for the VST tests with ARA on (Linux), never installed or shipped. Pinned to the
# commit of the releases/2.3.0 tag. The plug-in needs none of the examples' 3rdParty submodules.
#
# Offline builds: point FETCHCONTENT_SOURCE_DIR_ARA_EXAMPLES at a checkout of that commit (in a
# folder named ARA_Examples), or set FETCHCONTENT_FULLY_DISCONNECTED=ON once _deps/arasdk is filled.

include(FetchContent)

FetchContent_Declare(
    ara_examples
    GIT_REPOSITORY https://github.com/Celemony/ARA_Examples.git
    GIT_TAG        abd7c8aa5854591995e1fbf16f854c65b0998e8d # releases/2.3.0
    GIT_SUBMODULES ""
    SOURCE_DIR     ${CMAKE_BINARY_DIR}/_deps/arasdk/ARA_Examples
    SOURCE_SUBDIR  no-cmake-project # sources only: the examples' own CMake projects are not used
)
FetchContent_MakeAvailable(ara_examples)

get_property(VST3_SDK_PATH GLOBAL PROPERTY vst3sdk_SOURCE_DIR)
if (NOT VST3_SDK_PATH)
    message(FATAL_ERROR "[aratestplugin] vst3sdk not populated; ExtDepsManifest.cmake must run before this module")
endif()

# ara_api and ara_library are fetched by framework/vst/ara/sdk (the arasdk module)
if (NOT ara_api_SOURCE_DIR OR NOT ara_library_SOURCE_DIR)
    FetchContent_GetProperties(ara_api)
    FetchContent_GetProperties(ara_library)
endif()
get_filename_component(ARA_API_PARENT_DIR "${ara_api_SOURCE_DIR}" DIRECTORY)
get_filename_component(ARA_LIBRARY_PARENT_DIR "${ara_library_SOURCE_DIR}" DIRECTORY)

set(EX ${ara_examples_SOURCE_DIR})
set(V ${VST3_SDK_PATH})
set(L ${ara_library_SOURCE_DIR})

file(GLOB VST3_BASE_SRC ${V}/base/source/*.cpp ${V}/base/thread/source/*.cpp)
file(GLOB VST3_INTERFACES_SRC ${V}/pluginterfaces/base/*.cpp)

add_library(muse_aratestplugin MODULE
    ${EX}/TestPlugIn/ARATestAudioSource.cpp
    ${EX}/TestPlugIn/ARATestDocumentController.cpp
    ${EX}/TestPlugIn/ARATestPlaybackRenderer.cpp
    ${EX}/TestPlugIn/TestAnalysis.cpp
    ${EX}/TestPlugIn/TestPersistency.cpp
    ${EX}/TestPlugIn/VST3/TestVST3Entry.cpp
    ${EX}/TestPlugIn/VST3/TestVST3Processor.cpp
    ${EX}/ExamplesCommon/SignalProcessing/PulsedSineSignal.c
    # the plug-in side of the ARA library (not ARAHostDispatch.cpp: that is the host side)
    ${L}/PlugIn/ARAPlug.cpp
    ${L}/Dispatch/ARAPlugInDispatch.cpp
    ${L}/Debug/ARADebug.c
    ${L}/Utilities/ARAChannelFormat.cpp
    ${L}/Utilities/ARAPitchInterpretation.cpp
    ${VST3_BASE_SRC}
    ${VST3_INTERFACES_SRC}
    ${V}/public.sdk/source/common/commoniids.cpp
    ${V}/public.sdk/source/common/pluginview.cpp
    ${V}/public.sdk/source/vst/vstaudioeffect.cpp
    ${V}/public.sdk/source/vst/vstbus.cpp
    ${V}/public.sdk/source/vst/vstcomponent.cpp
    ${V}/public.sdk/source/vst/vstcomponentbase.cpp
    ${V}/public.sdk/source/vst/vstinitiids.cpp
    ${V}/public.sdk/source/vst/vsteditcontroller.cpp
    ${V}/public.sdk/source/vst/vstparameters.cpp
    ${V}/public.sdk/source/main/pluginfactory.cpp
    ${V}/public.sdk/source/main/linuxmain.cpp
)

target_include_directories(muse_aratestplugin PRIVATE
    ${EX}
    ${EX}/TestPlugIn
    ${EX}/ExamplesCommon/SignalProcessing
    ${EX}/ExamplesCommon/Utilities
    ${ARA_API_PARENT_DIR}
    ${ARA_LIBRARY_PARENT_DIR}
    ${V}
)

include(${ara_api_SOURCE_DIR}/ARA_Version.cmake)
# The test plug-in refuses to compile without the three ARA_* switches
target_compile_definitions(muse_aratestplugin PRIVATE
    RELEASE=1
    ARA_TARGET_NAME="ARATestPlugIn"
    ARA_MAJOR_VERSION=${ARA_MAJOR_VERSION}
    ARA_MINOR_VERSION=${ARA_MINOR_VERSION}
    ARA_PATCH_VERSION=${ARA_PATCH_VERSION}
    ARA_BUILD_VERSION=${ARA_BUILD_VERSION}
    ARA_VALIDATE_API_CALLS=1
    ARA_ENABLE_INTERNAL_ASSERTS=1
    ARA_ENABLE_DEBUG_OUTPUT=1
)

set_target_properties(muse_aratestplugin PROPERTIES
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)
target_link_libraries(muse_aratestplugin PRIVATE pthread atomic dl)
# under Clang with ASan the runtime's symbols stay undefined in modules
if (NOT MUSE_COMPILE_ASAN)
    target_link_options(muse_aratestplugin PRIVATE -Wl,--no-undefined)
endif()
target_no_warning(muse_aratestplugin -w)

# A VST3 bundle: ARATestPlugIn.vst3/Contents/<arch>-linux/ARATestPlugIn.so
set(ARA_TEST_PLUGIN_BUNDLE ${CMAKE_CURRENT_BINARY_DIR}/ARATestPlugIn.vst3)
set_target_properties(muse_aratestplugin PROPERTIES
    OUTPUT_NAME ARATestPlugIn
    PREFIX ""
    SUFFIX ".so"
    LIBRARY_OUTPUT_DIRECTORY ${ARA_TEST_PLUGIN_BUNDLE}/Contents/${CMAKE_SYSTEM_PROCESSOR}-linux
)

set(MUSE_ARA_TEST_PLUGIN_PATH ${ARA_TEST_PLUGIN_BUNDLE} PARENT_SCOPE)
