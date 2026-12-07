#include "report_file.hpp"

#include <shlobj.h>
#include <wrl/client.h>
#include <algorithm>
#include <memory>

namespace desktop {
namespace {
using Microsoft::WRL::ComPtr;
}

ReportDestination chooseReportDestination(HWND owner, const std::filesystem::path& lastDirectory) {
    ReportDestination result;
    result.error = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(result.error)) return result;
    struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;

    ComPtr<IFileSaveDialog> dialog;
    result.error = CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dialog.GetAddressOf()));
    if (FAILED(result.error)) return result;
    constexpr COMDLG_FILTERSPEC formats[]{{L"Markdown 报告", L"*.md"}};
    // Use the dialog to choose a path and confirm overwrite. The actual
    // writer reports Windows errors for the chosen destination.
    result.error = dialog->SetOptions(FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_OVERWRITEPROMPT |
        FOS_NOCHANGEDIR | FOS_DONTADDTORECENT | FOS_NOTESTFILECREATE);
    if (FAILED(result.error)) return result;
    dialog->SetTitle(L"导出 UTF-8 Markdown 报告");
    dialog->SetFileTypes(1, formats);
    dialog->SetDefaultExtension(L"md");
    dialog->SetFileName(L"ComfyWorkflowDiff.md");
    ComPtr<IShellItem> folder;
    if (!lastDirectory.empty()) SHCreateItemFromParsingName(lastDirectory.c_str(), nullptr, IID_PPV_ARGS(folder.GetAddressOf()));
    if (!folder) SHGetKnownFolderItem(FOLDERID_Documents, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(folder.GetAddressOf()));
    if (folder) dialog->SetFolder(folder.Get());

    result.error = dialog->Show(owner);
    if (FAILED(result.error)) return result;
    ComPtr<IShellItem> target;
    result.error = dialog->GetResult(target.GetAddressOf());
    if (FAILED(result.error)) return result;
    PWSTR name = nullptr;
    result.error = target->GetDisplayName(SIGDN_FILESYSPATH, &name);
    if (FAILED(result.error)) return result;
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> ownedName(name, CoTaskMemFree);
    result.path = name;
    const DWORD attributes = GetFileAttributesW(name);
    result.replace = attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
    return result;
}

DWORD writeReportFile(const std::filesystem::path& path, bool replace, std::string_view utf8) {
    GUID id{};
    const HRESULT guidResult = CoCreateGuid(&id);
    if (FAILED(guidResult)) return ERROR_GEN_FAILURE;
    wchar_t suffix[40]{};
    StringFromGUID2(id, suffix, static_cast<int>(std::size(suffix)));
    auto staging = path.parent_path() / (std::wstring(L".ComfyWorkflowDiff-") + suffix + L".tmp");
    HANDLE file = CreateFileW(staging.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return GetLastError();
    // Keep an existing report intact until the new contents have been written.
    struct Cleanup {
        const std::filesystem::path& path;
        bool published = false;
        ~Cleanup() { if (!published) DeleteFileW(path.c_str()); }
    } cleanup{staging};
    DWORD error = ERROR_SUCCESS;
    while (!utf8.empty()) {
        const auto chunk = static_cast<DWORD>(std::min<size_t>(utf8.size(), 1024 * 1024));
        DWORD written = 0;
        if (!WriteFile(file, utf8.data(), chunk, &written, nullptr)) {
            error = GetLastError();
            break;
        }
        if (!written) { error = ERROR_WRITE_FAULT; break; }
        utf8.remove_prefix(written);
    }
    if (!error && !FlushFileBuffers(file)) error = GetLastError();
    if (!CloseHandle(file) && !error) error = GetLastError();
    if (error) return error;
    const DWORD flags = MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0);
    if (!MoveFileExW(staging.c_str(), path.c_str(), flags)) return GetLastError();
    cleanup.published = true;
    return ERROR_SUCCESS;
}

std::wstring describeReportError(DWORD error) {
    std::wstring message;
    switch (error) {
    case ERROR_ACCESS_DENIED:
    case ERROR_WRITE_PROTECT:
        message = L"Windows 拒绝写入。目录可能没有写入权限，或目标文件为只读。请重新导出并选择可写的目录或新文件名。";
        break;
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION:
        message = L"目标文件正被其他程序占用。请关闭占用程序，或重新导出到另一文件。";
        break;
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
        message = L"存储空间不足。请释放空间，或重新导出到另一个磁盘。";
        break;
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS:
        message = L"目标文件已经存在。请重新导出并确认覆盖，或更换文件名。";
        break;
    default:
        wchar_t system[512]{};
        if (FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error,
            0, system, static_cast<DWORD>(std::size(system)), nullptr)) {
            message = system;
            while (!message.empty() && (message.back() == L'\r' || message.back() == L'\n')) message.pop_back();
        } else message = L"写入报告时发生错误。";
        break;
    }
    return message + L"\n\nWindows 错误 " + std::to_wstring(error);
}

} // namespace desktop
