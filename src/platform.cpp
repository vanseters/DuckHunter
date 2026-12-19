// Platform bits outside SDL: the "open file" dialog for the first run (Windows and Linux; macOS is in
// platform_mac.mm) and the app icon, which only macOS can change.
#include <string>

#include "host.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>

namespace host {
std::string pickFile(const std::string& title) {
    wchar_t file[MAX_PATH] = L"";
    std::wstring wtitle(title.begin(), title.end());
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof ofn;
    ofn.lpstrFilter = L"CD images (*.iso;*.cue;*.bin)\0*.iso;*.cue;*.bin\0All files\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle = wtitle.c_str();
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, file, -1, nullptr, 0, nullptr, nullptr);
    std::string out(n > 0 ? n - 1 : 0, '\0');
    WideCharToMultiByte(CP_UTF8, 0, file, -1, out.data(), n, nullptr, nullptr);
    return out;
}
}  // namespace host

#elif !defined(__APPLE__)
#include <cstdio>

namespace host {
std::string pickFile(const std::string& title) {
    std::string cmd = "zenity --file-selection --title=\"" + title +
                      "\" --file-filter='CD images | *.iso *.ISO *.cue *.CUE *.bin *.BIN' 2>/dev/null || "
                      "kdialog --getopenfilename . '*.iso *.cue *.bin' 2>/dev/null";
    FILE* p = popen(cmd.c_str(), "r");
    if (!p) return "";
    char buf[4096];
    std::string out;
    while (fgets(buf, sizeof buf, p)) out += buf;
    pclose(p);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
}
}  // namespace host
#endif

#ifndef __APPLE__
namespace host {
bool setAppFileIcon(const uint32_t*, int, int) { return false; }  // macOS only (see platform_mac.mm)
}  // namespace host
#endif
