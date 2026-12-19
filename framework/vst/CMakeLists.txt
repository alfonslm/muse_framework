# SPDX-License-Identifier: GPL-3.0-only
# MuseScore-Studio-CLA-applies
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
# along with this program. If not, see <https://www.gnu.org/licenses/>.

muse_create_module(muse_vst ALIAS muse::vst)

add_subdirectory(sdk)

if (MUSE_MODULE_VST_ARA)
    add_subdirectory(ara/sdk)
endif()

target_sources(muse_vst PRIVATE
    ivstmodulesrepository.h
    ivstconfiguration.h
    ivstinstancesregister.h
    ivstplugininstance.h
    vsterrors.h
    vstpluginattrs.h
    # FontDaw: the ARA bind hooks, compiled in every configuration (no SDK includes)
    ara/arapluginattrs.h
    ara/arabindhook.h
    ara/araplugincapability.h
    ara/araplugincapability.cpp
    ara/arabindcontext.h
    ara/arabindcontext.cpp
    vsttypes.h
    vstcommands.h
    vstmodule.cpp
    vstmodule.h

    internal/vstactionscontroller.cpp
    internal/vstactionscontroller.h
    internal/vstcommandsregister.cpp
    internal/vstcommandsregister.h
    internal/vstcommandsstate.cpp
    internal/vstcommandsstate.h
    internal/vstmodulesrepository.cpp
    internal/vstmodulesrepository.h
    internal/vstinstancesregister.cpp
    internal/vstinstancesregister.h
    internal/vstconfiguration.cpp
    internal/vstconfiguration.h
    internal/vstplugininstance.cpp
    internal/vstpluginstate.cpp
    internal/vstpluginstate.h
    internal/vstplugininstance.h
    internal/vstprocesscontext.cpp
    internal/vstprocesscontext.h
    internal/vstcomponenthandler.cpp
    internal/vstcomponenthandler.h
    internal/vsthostcontext.cpp
    internal/vsthostcontext.h
    internal/vsttrace.cpp
    internal/vsttrace.h
    internal/vstaudioclient.cpp
    internal/vstaudioclient.h
    internal/vstpluginprovider.cpp
    internal/vstpluginprovider.h
    internal/vstpluginsscanner.cpp
    internal/vstpluginsscanner.h
    internal/vstpluginmetareader.cpp
    internal/vstpluginmetareader.h

    internal/synth/vstsynthesiser.cpp
    internal/synth/vstsynthesiser.h
    internal/synth/vstiresolver.cpp
    internal/synth/vstiresolver.h
    internal/synth/vstsequencer.cpp
    internal/synth/vstsequencer.h
    internal/synth/keyswitchmap.cpp
    internal/synth/keyswitchmap.h
    internal/synth/keyswitchmapregistry.cpp
    internal/synth/keyswitchmapregistry.h

    internal/fx/vstfxprocessor.cpp
    internal/fx/vstfxprocessor.h
    internal/fx/vstfxresolver.cpp
    internal/fx/vstfxresolver.h

    widgets/vstviewdialog_qwidget.cpp
    widgets/vstviewdialog_qwidget.h
)

qt_add_resources(muse_vst muse_vst_keyswitch_resources
    PREFIX
        /vst
    FILES
        "resources/keyswitch/Default Example.json"
)

target_link_libraries(muse_vst PRIVATE vst3sdk)
if (MUSE_MODULE_VST_ARA)
    target_link_libraries(muse_vst PRIVATE arasdk)
    target_sources(muse_vst PRIVATE
        ara/araplugininfo.h
        ara/araplugininfo.cpp
        # FontDaw: the ARA host
        ara/arahost.cpp
        ara/iaradocumentmodel.h
        ara/arahost.h
        ara/aradocumentcontroller.h
        ara/aradocumentcontroller.cpp
        ara/arahostinterfaces.h
        ara/arahostinterfaces.cpp
        ara/aramusicalcontext.h
        ara/aramusicalcontext.cpp
    )
endif()

if (MUSE_QT_SUPPORT)
    target_link_libraries(muse_vst PRIVATE Qt::Qml Qt::Widgets)
endif()

target_no_warning(muse_vst -Wno-deprecated-declarations)

if (MUSE_MODULE_VST_TESTS)
    add_subdirectory(tests)
endif()

if (MUSE_MODULE_VST_QML)
    add_subdirectory(qml/Muse/Vst)
endif()
