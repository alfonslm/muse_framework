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
)

set(MODULE_TEST_INCLUDE ${CMAKE_CURRENT_LIST_DIR}/..)

set(MODULE_TEST_LINK muse_vst vst3sdk muse_uicomponents muse_ui muse_audio_engine)

if (MUSE_MODULE_VST_ARA)
    list(APPEND MODULE_TEST_SRC ${CMAKE_CURRENT_LIST_DIR}/arasdk_tests.cpp)
    list(APPEND MODULE_TEST_SRC ${CMAKE_CURRENT_LIST_DIR}/araplugininfo_tests.cpp)
    list(APPEND MODULE_TEST_LINK arasdk)
endif()

include(SetupGTest)
