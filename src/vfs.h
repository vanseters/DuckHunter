// Virtual DOS/Windows file system: maps drive letters to host directories (case-insensitive).
// From The Yukon Trail port.
#pragma once
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace dos {

struct Vfs {
    std::map<char, std::string> drives;  // 'C' -> host directory (no trailing slash)
    char curDrive = 'C';
    std::map<char, std::string> curDir;  // drive -> "\\MECC\\YUKON"

    std::string absolute(const std::string& dosPath) const;            // "C:\\DIR\\FILE.EXT" uppercase
    std::string toHost(const std::string& dosPath, bool create = false) const;
    bool exists(const std::string& dosPath) const;
    bool isDir(const std::string& dosPath) const;
    std::vector<std::string> list(const std::string& dosDir) const;   // names in a directory
    std::string cwd() const;

    // open files
    struct File {
        FILE* f = nullptr;
        std::string dosPath;
        int mode = 0;
    };
    std::map<int, File> files;
    int open(const std::string& dosPath, int mode, bool create, bool truncate);
    bool close(int h);
    File* get(int h);
};

extern Vfs g_vfs;

// INI file helpers (Windows profile API semantics)
std::string iniGet(const std::string& hostPath, const std::string& section, const std::string& key, bool& found);
std::vector<std::string> iniKeys(const std::string& hostPath, const std::string& section);
void iniSet(const std::string& hostPath, const std::string& section, const std::string& key, const char* value);

std::string upper(std::string s);

}  // namespace dos
