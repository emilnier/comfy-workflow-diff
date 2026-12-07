#include "../report_file.hpp"

#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
using desktop::writeReportFile;

namespace {
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
std::string contents(const fs::path& file) {
    std::ifstream input(file, std::ios::binary);
    require(bool(input), "Unable to read back report");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 2;
    const auto folder = fs::path(argv[1]) / (L"report-io-test-" + std::to_wstring(GetCurrentProcessId()));
    try {
        require(fs::create_directory(folder), "Unable to create test directory");
        const auto report = folder / L"导出测试.md";
        struct Cleanup {
            const fs::path& report;
            const fs::path& folder;
            ~Cleanup() {
                SetFileAttributesW(report.c_str(), FILE_ATTRIBUTE_NORMAL);
                std::error_code ignored;
                fs::remove(report, ignored);
                fs::remove(folder, ignored);
            }
        } cleanup{report, folder};
        const std::string original = "# 参数\n种子 123456789012345678912345678901\n\n" + std::string(1024 * 1024, 'x');
        const std::string replacement = "# 已更新\n";
        require(writeReportFile(report, false, original) == ERROR_SUCCESS, "Initial write failed");
        require(contents(report) == original, "UTF-8 bytes changed");
        require(writeReportFile(report, false, replacement) != ERROR_SUCCESS, "Existing report was replaced without confirmation");
        require(contents(report) == original, "Refused overwrite changed the report");
        require(SetFileAttributesW(report.c_str(), FILE_ATTRIBUTE_READONLY), "Unable to set read-only test attribute");
        require(writeReportFile(report, true, replacement) == ERROR_ACCESS_DENIED, "Read-only overwrite did not return access denied");
        require(contents(report) == original, "Access-denied overwrite changed the report");
        require(SetFileAttributesW(report.c_str(), FILE_ATTRIBUTE_NORMAL), "Unable to clear read-only test attribute");
        require(writeReportFile(report, true, replacement) == ERROR_SUCCESS, "Explicit overwrite failed");
        require(contents(report) == replacement, "Overwrite left old bytes");
        for (const auto& entry : fs::directory_iterator(folder))
            require(entry.path() == report, "Staging file remained after save attempt");
        std::cout << "[PASS] Markdown write, overwrite, access denied and cleanup\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "[FAIL] " << error.what() << '\n';
        return 1;
    }
}
