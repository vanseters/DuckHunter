#include "vfs.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace dos {

Vfs g_vfs;

std::string upper(std::string s) {
    for (auto& c : s) c = (char)toupper((unsigned char)c);
    return s;
}

std::string Vfs::cwd() const {
    auto it = curDir.find(curDrive);
    return std::string(1, curDrive) + ":" + (it == curDir.end() ? std::string("\\") : it->second);
}

std::string Vfs::absolute(const std::string& p0) const {
    std::string p = p0;
    for (auto& c : p) if (c == '/') c = '\\';
    char drive = curDrive;
    if (p.size() >= 2 && p[1] == ':') { drive = (char)toupper((unsigned char)p[0]); p = p.substr(2); }
    std::string dir;
    if (p.empty() || p[0] != '\\') {
        auto it = curDir.find(drive);
        dir = it == curDir.end() ? "\\" : it->second;
        if (dir.empty() || dir.back() != '\\') dir += "\\";
        p = dir + p;
    }
    // normalize . and ..
    std::vector<std::string> parts;
    std::stringstream ss(p);
    std::string part;
    while (std::getline(ss, part, '\\')) {
        if (part.empty() || part == ".") continue;
        if (part == "..") { if (!parts.empty()) parts.pop_back(); continue; }
        parts.push_back(upper(part));
    }
    std::string out = std::string(1, drive) + ":";
    if (parts.empty()) return out + "\\";
    for (auto& x : parts) out += "\\" + x;
    return out;
}

static std::string findCI(const std::string& dir, const std::string& name) {
    std::error_code ec;
    if (fs::exists(dir + "/" + name, ec)) return name;
    std::string un = upper(name);
    for (auto& e : fs::directory_iterator(dir, ec)) {
        std::string n = e.path().filename().string();
        if (upper(n) == un) return n;
    }
    return "";
}

std::string Vfs::toHost(const std::string& dosPath, bool create) const {
    std::string a = absolute(dosPath);
    auto it = drives.find(a[0]);
    if (it == drives.end()) return "";
    std::string host = it->second;
    std::stringstream ss(a.substr(3));
    std::string part;
    std::vector<std::string> parts;
    while (std::getline(ss, part, '\\')) if (!part.empty()) parts.push_back(part);
    for (size_t i = 0; i < parts.size(); i++) {
        std::string f = findCI(host, parts[i]);
        if (f.empty()) {
            if (!create) return "";
            if (i + 1 < parts.size()) return "";
            f = parts[i];
        }
        host += "/" + f;
    }
    return host;
}

bool Vfs::exists(const std::string& dosPath) const {
    std::string h = toHost(dosPath);
    std::error_code ec;
    return !h.empty() && fs::exists(h, ec);
}

bool Vfs::isDir(const std::string& dosPath) const {
    std::string h = toHost(dosPath);
    std::error_code ec;
    return !h.empty() && fs::is_directory(h, ec);
}

std::vector<std::string> Vfs::list(const std::string& dosDir) const {
    std::vector<std::string> out;
    std::string h = toHost(dosDir);
    std::error_code ec;
    if (h.empty()) return out;
    for (auto& e : fs::directory_iterator(h, ec)) out.push_back(e.path().filename().string());
    std::sort(out.begin(), out.end());
    return out;
}

int Vfs::open(const std::string& dosPath, int mode, bool create, bool truncate) {
    std::string h = toHost(dosPath, create);
    if (h.empty()) return -1;
    const char* m;
    std::error_code ec;
    bool ex = fs::exists(h, ec);
    if (truncate || (create && !ex)) m = "w+b";
    else if ((mode & 3) == 0) m = "rb";
    else m = "r+b";
    FILE* f = fopen(h.c_str(), m);
    if (!f && (mode & 3) != 0 && !truncate) f = fopen(h.c_str(), "rb");
    if (!f) return -1;
    int handle = 5;
    while (files.count(handle)) handle++;
    files[handle] = File{f, absolute(dosPath), mode};
    return handle;
}

bool Vfs::close(int h) {
    auto it = files.find(h);
    if (it == files.end()) return false;
    fclose(it->second.f);
    files.erase(it);
    return true;
}

Vfs::File* Vfs::get(int h) {
    auto it = files.find(h);
    return it == files.end() ? nullptr : &it->second;
}

// ---------------------------------------------------------------------------
// INI files
struct IniLine {
    std::string raw;
};

static std::vector<std::string> readLines(const std::string& path) {
    std::vector<std::string> lines;
    std::ifstream f(path, std::ios::binary);
    std::string l;
    while (std::getline(f, l)) {
        if (!l.empty() && l.back() == '\r') l.pop_back();
        lines.push_back(l);
    }
    return lines;
}

static std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

std::string iniGet(const std::string& path, const std::string& section, const std::string& key, bool& found) {
    found = false;
    auto lines = readLines(path);
    bool in = false;
    for (auto& l : lines) {
        std::string t = trim(l);
        if (t.empty() || t[0] == ';') continue;
        if (t[0] == '[') { in = upper(trim(t.substr(1, t.find(']') - 1))) == upper(section); continue; }
        if (!in) continue;
        size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        if (upper(trim(t.substr(0, eq))) == upper(key)) { found = true; return trim(t.substr(eq + 1)); }
    }
    return "";
}

std::vector<std::string> iniKeys(const std::string& path, const std::string& section) {
    std::vector<std::string> out;
    auto lines = readLines(path);
    bool in = false;
    for (auto& l : lines) {
        std::string t = trim(l);
        if (t.empty() || t[0] == ';') continue;
        if (t[0] == '[') { in = upper(trim(t.substr(1, t.find(']') - 1))) == upper(section); continue; }
        if (!in) continue;
        size_t eq = t.find('=');
        if (eq != std::string::npos) out.push_back(trim(t.substr(0, eq)));
    }
    return out;
}

void iniSet(const std::string& path, const std::string& section, const std::string& key, const char* value) {
    auto lines = readLines(path);
    int secStart = -1, secEnd = (int)lines.size();
    for (int i = 0; i < (int)lines.size(); i++) {
        std::string t = trim(lines[i]);
        if (!t.empty() && t[0] == '[') {
            if (secStart >= 0) { secEnd = i; break; }
            if (upper(trim(t.substr(1, t.find(']') - 1))) == upper(section)) secStart = i;
        }
    }
    if (secStart < 0) {
        if (!value && !key.empty()) return;
        if (!lines.empty() && !trim(lines.back()).empty()) lines.push_back("");
        lines.push_back("[" + section + "]");
        secStart = (int)lines.size() - 1;
        secEnd = (int)lines.size();
    }
    if (key.empty()) {  // delete section
        lines.erase(lines.begin() + secStart, lines.begin() + secEnd);
    } else {
        int found = -1;
        for (int i = secStart + 1; i < secEnd; i++) {
            std::string t = trim(lines[i]);
            size_t eq = t.find('=');
            if (eq != std::string::npos && upper(trim(t.substr(0, eq))) == upper(key)) { found = i; break; }
        }
        if (!value) { if (found >= 0) lines.erase(lines.begin() + found); }
        else if (found >= 0) lines[found] = key + "=" + value;
        else {
            int at = secEnd;
            while (at > secStart + 1 && trim(lines[at - 1]).empty()) at--;
            lines.insert(lines.begin() + at, key + "=" + value);
        }
    }
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    for (auto& l : lines) f << l << "\r\n";
}

}  // namespace dos
