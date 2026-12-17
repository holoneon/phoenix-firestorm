/**
 * Holoneon experimental AI chat delegate.
 * This feature is opt-in, session-local and only operates on OpenSim.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef FS_AI_DELEGATE_H
#define FS_AI_DELEGATE_H

#include "lluuid.h"
#include <string>

class FSAIDelegate
{
public:
    static bool canToggle();
    static bool isActive();
    static void toggle();
    static void humanInput();
    static void nearby(const LLUUID& sender, const std::string& name, const std::string& message);
    static void directIM(const LLUUID& sender, const LLUUID& session,
                         const std::string& name, const std::string& message);
};
#endif
