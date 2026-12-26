/**
 * Local viewer diagnostics. No network access or automatic reporting.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef LL_LLFLOATERDIAGNOSTICS_H
#define LL_LLFLOATERDIAGNOSTICS_H

#include "llfloater.h"
#include <string>

class LLFloaterDiagnostics : public LLFloater
{
public:
    explicit LLFloaterDiagnostics(const LLSD& key);
    bool postBuild() override;
    void onOpen(const LLSD& key) override;

    // Called only by the viewer's log initialization.
    static void setLogFiles(const std::string& current, const std::string& previous);

private:
    void showLog(bool previous);
    void showSummary();
    void copySummary();
    void openLogFolder();
    std::string makeSummary() const;
};

#endif
