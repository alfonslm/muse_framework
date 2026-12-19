/*
 * SPDX-License-Identifier: GPL-3.0-only
 * MuseScore-CLA-applies
 *
 * MuseScore Studio
 * Music Composition & Notation
 *
 * Copyright (C) 2021 MuseScore Limited and others
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#pragma once

#include <memory>

// FontDaw: for MUSE_MODULE_VST_ARA
#include "muse_framework_config.h"

#include "modularity/imodulesetup.h"

namespace muse::vst {
// FontDaw: the ARA host, built only with MUSE_MODULE_VST_ARA
#ifdef MUSE_MODULE_VST_ARA
namespace ara {
class AraHost;
}
#endif
class VstConfiguration;
class VstModulesRepository;
class VstInstancesRegister;
class VSTModule : public modularity::IModuleSetup
{
public:
    // FontDaw: out of line, for the AraHost member
    VSTModule();
    ~VSTModule();

    std::string moduleName() const override;

    void registerExports() override;
    void resolveImports() override;
    void onInit(const IApplication::RunMode& mode) override;
    void onDeinit() override;

    modularity::IContextSetup* newContext(const muse::modularity::ContextPtr& ctx) const override;

private:
    std::shared_ptr<VstConfiguration> m_configuration;
    std::shared_ptr<VstModulesRepository> m_pluginModulesRepo;
    std::shared_ptr<VstInstancesRegister> m_pluginInstancesRegister;
    // FontDaw: the ARA host
#ifdef MUSE_MODULE_VST_ARA
    std::unique_ptr<ara::AraHost> m_araHost;
#endif
};

class VstActionsController;
class VSTContext : public modularity::IContextSetup
{
public:
    VSTContext(const muse::modularity::ContextPtr& ctx)
        : modularity::IContextSetup(ctx) {}

    void registerExports() override;
    void resolveImports() override;
    void onInit(const IApplication::RunMode& mode) override;

private:
    std::shared_ptr<VstActionsController> m_actionsController;
};
}
