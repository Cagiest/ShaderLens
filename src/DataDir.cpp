#include "DataDir.h"
#include "Util.h"
#include <windows.h>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace lens {

namespace {

constexpr int kIndexId = 999; // "id<TAB>relative/path" per line, written by CMakeLists.txt

bool Portable() {
    std::error_code ec;
    return fs::is_directory(ExeDir() / L"shaders", ec);
}

std::string ResourceBytes(int id) {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10) /*RT_RCDATA*/);
    if (!r) return {};
    HGLOBAL g = LoadResource(nullptr, r);
    const void* p = g ? LockResource(g) : nullptr;
    return p ? std::string(static_cast<const char*>(p), SizeofResource(nullptr, r)) : std::string();
}

unsigned long long Hash(const std::string& bytes) { // FNV-1a, enough to tell versions apart
    unsigned long long h = 14695981039346656037ull;
    for (unsigned char c : bytes) h = (h ^ c) * 1099511628211ull;
    return h;
}

bool ReadBytes(const fs::path& p, std::string& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream s;
    s << f.rdbuf();
    out = s.str();
    return true;
}

bool WriteBytes(const fs::path& p, const std::string& bytes) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(bytes.data(), (std::streamsize)bytes.size());
    return (bool)f;
}

} // namespace

fs::path DataDir() {
    static const fs::path dir = [] {
        if (Portable()) return ExeDir();
        wchar_t buf[MAX_PATH];
        DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) return ExeDir(); // nowhere better; behave like a folder install
        return fs::path(buf) / L"ShaderLens";
    }();
    return dir;
}

void PrepareDataDir() {
    if (Portable()) return;
    fs::path dir = DataDir();
    std::string index = ResourceBytes(kIndexId);
    if (index.empty()) return;

    // What we unpacked last time (path -> hash), to tell untouched files from edited ones.
    fs::path manifestPath = dir / L".builtin-files";
    std::map<std::string, unsigned long long> manifest;
    {
        std::string text;
        if (ReadBytes(manifestPath, text)) {
            std::istringstream in(text);
            std::string line;
            while (std::getline(in, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                size_t tab = line.find('\t');
                if (tab != std::string::npos) manifest[line.substr(tab + 1)] = strtoull(line.c_str(), nullptr, 16);
            }
        }
    }

    std::istringstream in(index);
    std::string line;
    int written = 0;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t tab = line.find('\t');
        if (tab == std::string::npos) continue;
        int id = std::atoi(line.c_str());
        std::string rel = line.substr(tab + 1);
        std::string bytes = ResourceBytes(id);
        unsigned long long h = Hash(bytes);
        fs::path target = dir / fs::path(FromUtf8(rel)).make_preferred();

        std::string current;
        bool exists = ReadBytes(target, current);
        auto known = manifest.find(rel);
        bool untouched = exists && known != manifest.end() && Hash(current) == known->second;
        if (!exists || (untouched && Hash(current) != h)) {
            if (WriteBytes(target, bytes)) {
                manifest[rel] = h;
                ++written;
            }
        } else if (Hash(current) == h && (known == manifest.end() || known->second != h)) {
            manifest[rel] = h;
            ++written; // only the manifest changes
        } // else: the user changed it; keep theirs and remember the old built-in hash
    }

    if (written) {
        std::ostringstream out;
        for (auto& [rel, h] : manifest) {
            char hex[24];
            snprintf(hex, sizeof hex, "%016llx", h);
            out << hex << '\t' << rel << '\n';
        }
        WriteBytes(manifestPath, out.str());
    }
}

} // namespace lens
