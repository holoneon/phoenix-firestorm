/**
 * Local viewer diagnostics. No network access or automatic reporting.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "llviewerprecompiledheaders.h"
#include "llfloaterdiagnostics.h"

#include "llappviewer.h"
#include "llclipboard.h"
#include "lldir.h"
#include "llfile.h"
#include "lltextbox.h"
#include "lltexteditor.h"
#include "llstring.h"
#include "lluictrl.h"

#include <sstream>

namespace
{
    std::string sCurrentLog;
    std::string sPreviousLog;
    constexpr std::streamoff MAX_LOG_BYTES = 128 * 1024;

    const char* lastSessionStatus()
    {
        if (LLAppViewer::instance()->isSecondInstance())
            return "Unknown (additional viewer instance)";
        switch (gLastExecEvent)
        {
        case LAST_EXEC_NORMAL: return "No abnormal termination recorded";
        case LAST_EXEC_FROZE:
        case LAST_EXEC_LOGOUT_FROZE: return "Possible freeze";
        case LAST_EXEC_LLERROR_CRASH:
        case LAST_EXEC_OTHER_CRASH:
        case LAST_EXEC_LOGOUT_CRASH: return "Crash marker recorded";
        case LAST_EXEC_BAD_ALLOC: return "Memory allocation failure";
        case LAST_EXEC_INIT: return "Previous startup interrupted";
        case LAST_EXEC_MISSING_FILES: return "Required files missing";
        case LAST_EXEC_OS_EVENT: return "Shutdown or OS event interrupted";
        default: return "Previous session interrupted (cause unknown)";
        }
    }

    // Read only the last part of a known viewer log. Never interpret URLs,
    // process markup, upload the contents, or accept an arbitrary filename.
    std::string readLogTail(const std::string& filename)
    {
        if (filename.empty())
            return "No log is available for this session.";
        llifstream file(filename, std::ios::binary | std::ios::ate);
        if (!file)
            return "Unable to open this log. Try Open Log Folder.";
        const std::streamoff size = file.tellg();
        if (size < 0)
            return "Unable to determine the log size.";
        const std::streamoff start = size > MAX_LOG_BYTES ? size - MAX_LOG_BYTES : 0;
        file.seekg(start);
        if (!file)
            return "Unable to seek in this log.";
        std::string data(static_cast<size_t>(size - start), '\0');
        if (!data.empty())
        {
            file.read(data.data(), static_cast<std::streamsize>(data.size()));
            data.resize(static_cast<size_t>(file.gcount()));
        }
        if (start > 0)
        {
            const auto newline = data.find('\n');
            if (newline != std::string::npos)
                data.erase(0, newline + 1);
            else
                data.clear();
            data.insert(0, "[Showing the last 128 KiB; open the log folder for the full file.]\n\n");
        }
        // Strip ASCII control characters except newline and tab.
        for (char& c : data)
        {
            const auto ch = static_cast<unsigned char>(c);
            if ((ch < 32 && c != '\n' && c != '\t' && c != '\r') || ch == 127)
                c = ' ';
        }
        return data.empty() ? "The log is empty." : data;
    }
}

LLFloaterDiagnostics::LLFloaterDiagnostics(const LLSD& key)
    : LLFloater(key)
{
}

void LLFloaterDiagnostics::setLogFiles(const std::string& current, const std::string& previous)
{
    sCurrentLog = current;
    sPreviousLog = previous;
}

bool LLFloaterDiagnostics::postBuild()
{
    getChild<LLUICtrl>("summary_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&) { showSummary(); });
    getChild<LLUICtrl>("previous_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&) { showLog(true); });
    getChild<LLUICtrl>("current_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&) { showLog(false); });
    getChild<LLUICtrl>("folder_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&) { openLogFolder(); });
    getChild<LLUICtrl>("copy_btn")->setCommitCallback([this](LLUICtrl*, const LLSD&) { copySummary(); });
    auto* editor = getChild<LLTextEditor>("diagnostic_text");
    editor->setReadOnly(true);
    editor->setParseURLs(false);
    editor->setParseHighlights(false);
    return true;
}

void LLFloaterDiagnostics::onOpen(const LLSD&)
{
    getChild<LLUICtrl>("previous_btn")->setEnabled(!sPreviousLog.empty());
    getChild<LLUICtrl>("current_btn")->setEnabled(!sCurrentLog.empty());
    showSummary();
}

std::string LLFloaterDiagnostics::makeSummary() const
{
    const LLSD info = LLAppViewer::instance()->getViewerInfo();
    std::ostringstream out;
    out << "Holoneon viewer diagnostics\n"
        << "Previous session: " << lastSessionStatus() << "\n";
    // Explicit allowlist. Do not include the full About report, grid/region,
    // location, user identifiers, hostnames, or raw log contents.
    const char* fields[] = {
        "CHANNEL", "VIEWER_VERSION_STR", "BUILD_DATE", "ARCHITECTURE",
        "ADDRESS_SIZE", "OS_VERSION", "CPU", "MEMORY_MB",
        "GRAPHICS_CARD_VENDOR", "GRAPHICS_CARD", "GRAPHICS_DRIVER_VERSION",
        "GRAPHICS_CARD_MEMORY", "OPENGL_VERSION"
    };
    for (const char* field : fields)
    {
        if (info.has(field))
            out << field << ": " << info[field].asString() << '\n';
    }
    return out.str();
}

void LLFloaterDiagnostics::showSummary()
{
    getChild<LLTextBox>("diagnostic_status")->setText(
        LLStringExplicit("System summary (no raw log contents)"));

    getChild<LLTextEditor>("diagnostic_text")->setText(makeSummary());
}

void LLFloaterDiagnostics::showLog(bool previous)
{
    getChild<LLTextBox>("diagnostic_status")->setText(
        LLStringExplicit(previous ?
            "Previous session log (raw; review before sharing)" :
            "Current session log (raw; review before sharing)"));

    auto* editor = getChild<LLTextEditor>("diagnostic_text");
    editor->setText(readLogTail(previous ? sPreviousLog : sCurrentLog));
    editor->setCursorAndScrollToEnd();
}

void LLFloaterDiagnostics::copySummary()
{
    const LLWString summary = utf8str_to_wstring(makeSummary());

    if (LLClipboard::instance().copyToClipboard(
            summary, 0, static_cast<S32>(summary.size())))
    {
        getChild<LLTextBox>("diagnostic_status")->setText(
            LLStringExplicit("System summary copied. No raw logs were copied."));
    }
    else
    {
        getChild<LLTextBox>("diagnostic_status")->setText(
            LLStringExplicit("Unable to copy system summary."));
    }
}

void LLFloaterDiagnostics::openLogFolder()
{
    if (!sCurrentLog.empty())
        gDirUtilp->openDir(sCurrentLog);
    else if (!sPreviousLog.empty())
        gDirUtilp->openDir(sPreviousLog);
    else
        gDirUtilp->openDir(gDirUtilp->getExpandedFilename(LL_PATH_LOGS, "Firestorm.log"));
}
