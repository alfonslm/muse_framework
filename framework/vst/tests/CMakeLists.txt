# SPDX-License-Identifier: GPL-3.0-only
#
# MuseScore Studio
# Music Composition & Notation
#
# Copyright (C) 2026 MuseScore Limited and others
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

set(MODULE_TEST muse_vst_tests)

set(MODULE_TEST_SRC
    ${CMAKE_CURRENT_LIST_DIR}/vsttrace_tests.cpp
    ${CMAKE_CURRENT_LIST_DIR}/vstprocesscontext_tests.cpp
    ${CMAKE_CURRENT_LIST_DIR}/vstaudioclient_tests.cpp
    ${CMAKE_CURRENT_LIST_DIR}/vstpluginstate_tests.cpp
    ${CMAKE_CURRENT_LIST_DIR}/arabindcontext_tests.cpp
)

set(MODULE_TEST_INCLUDE ${CMAKE_CURRENT_LIST_DIR}/..)

set(MODULE_TEST_LINK muse_vst vst3sdk muse_uicomponents muse_ui muse_audio_engine)

if (MUSE_MODULE_VST_ARA)
    list(APPEND MODULE_TEST_SRC ${CMAKE_CURRENT_LIST_DIR}/arasdk_tests.cpp)
    list(APPEND MODULE_TEST_SRC ${CMAKE_CURRENT_LIST_DIR}/araplugininfo_tests.cpp)
    list(APPEND MODULE_TEST_SRC ${CMAKE_CURRENT_LIST_DIR}/aramusicalcontext_tests.cpp)
    list(APPEND MODULE_TEST_SRC ${CMAKE_CURRENT_LIST_DIR}/arahostinterfaces_tests.cpp)
    list(APPEND MODULE_TEST_SRC ${CMAKE_CURRENT_LIST_DIR}/aradocumentcontroller_tests.cpp)
    list(APPEND MODULE_TEST_LINK arasdk)

    # Celemony's ARATestPlugIn, a real ARA plug-in for the scan tests. Linux only for now: macOS and
    # Windows wait for the self-hosted runner (FD-020), and the macOS bundle layout differs.
    if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_subdirectory(aratestplugin)
        list(APPEND MODULE_TEST_SRC ${CMAKE_CURRENT_LIST_DIR}/aratestplugin_tests.cpp)
        # The hooks of VstPluginInstance against ARATestPlugIn, and canRunInAraMode (with the known
        # plug-ins register mock, hence muse_audioplugins)
        list(APPEND MODULE_TEST_SRC ${CMAKE_CURRENT_LIST_DIR}/arahooks_tests.cpp)
        # The ARA host (bind, wait, release, lifetimes, deinit) against ARATestPlugIn with a fake model
        list(APPEND MODULE_TEST_SRC ${CMAKE_CURRENT_LIST_DIR}/arahost_tests.cpp)
        list(APPEND MODULE_TEST_LINK muse_audioplugins)
        # TODO(FontDaw ARA 4a): with the implementation, tests against ARATestPlugIn: binding before
        # activation (A3), the musical-map round trip through ARAContentValidator (the cases of the
        # design's "The musical map"), and ARA mode toggled by remove and re-add, with a state report
        # that keeps the new value (note B of #58).
    endif()
endif()

include(SetupGTest)

if (MUSE_MODULE_VST_ARA AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_dependencies(muse_vst_tests muse_aratestplugin)
    target_compile_definitions(muse_vst_tests PRIVATE MUSE_ARA_TEST_PLUGIN_PATH="${MUSE_ARA_TEST_PLUGIN_PATH}")
endif()
