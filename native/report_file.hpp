#pragma once

#include <windows.h>
#include <filesystem>
#include <string>
#include <string_view>

namespace desktop {

struct ReportDestination {
    std::filesystem::path path;
    bool replace = false;
    HRESULT error = S_OK;
};

ReportDestination chooseReportDestination(HWND owner, const std::filesystem::path& lastDirectory);
DWORD writeReportFile(const std::filesystem::path& path, bool replace, std::string_view utf8);
std::wstring describeReportError(DWORD error);

} // namespace desktop
