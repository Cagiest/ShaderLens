#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <algorithm>
#include <cwctype>
#include <filesystem>

namespace lens {

inline std::wstring FromUtf8(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

inline std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

inline std::wstring ToLower(std::wstring s) {
    for (auto& c : s) c = (wchar_t)std::towlower(c);
    return s;
}

inline std::wstring Trim(const std::wstring& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::iswspace(s[b])) ++b;
    while (e > b && std::iswspace(s[e - 1])) --e;
    return s.substr(b, e - b);
}

inline std::wstring Unquote(const std::wstring& s) {
    if (s.size() >= 2 && ((s.front() == L'"' && s.back() == L'"') || (s.front() == L'\'' && s.back() == L'\'')))
        return s.substr(1, s.size() - 2);
    return s;
}

inline std::vector<std::wstring> Split(const std::wstring& s, wchar_t sep) {
    std::vector<std::wstring> out;
    size_t start = 0;
    for (;;) {
        size_t p = s.find(sep, start);
        out.push_back(Trim(s.substr(start, p == std::wstring::npos ? std::wstring::npos : p - start)));
        if (p == std::wstring::npos) break;
        start = p + 1;
    }
    return out;
}

inline bool ParseBool(const std::wstring& v, bool fallback = false) {
    auto l = ToLower(Trim(v));
    if (l == L"1" || l == L"true" || l == L"yes" || l == L"on") return true;
    if (l == L"0" || l == L"false" || l == L"no" || l == L"off") return false;
    return fallback;
}

inline std::filesystem::path ExeDir() {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(nullptr, buf, (DWORD)std::size(buf));
    return std::filesystem::path(std::wstring(buf, n)).parent_path();
}

inline bool ReadTextFile(const std::filesystem::path& p, std::wstring& out) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    GetFileSizeEx(h, &size);
    std::string bytes((size_t)size.QuadPart, '\0');
    DWORD read = 0;
    BOOL ok = bytes.empty() ? TRUE : ReadFile(h, bytes.data(), (DWORD)bytes.size(), &read, nullptr);
    CloseHandle(h);
    if (!ok) return false;
    bytes.resize(read);
    if (bytes.size() >= 3 && (unsigned char)bytes[0] == 0xEF && (unsigned char)bytes[1] == 0xBB && (unsigned char)bytes[2] == 0xBF)
        bytes.erase(0, 3);
    out = FromUtf8(bytes);
    return true;
}

inline unsigned long long FileWriteTime(const std::filesystem::path& p) {
    WIN32_FILE_ATTRIBUTE_DATA d{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &d)) return 0;
    return ((unsigned long long)d.ftLastWriteTime.dwHighDateTime << 32) | d.ftLastWriteTime.dwLowDateTime;
}

// Makes a user-typed name safe to use as a file name (letters, digits, space, - _ .).
inline std::wstring SanitizeFileName(const std::wstring& in) {
    std::wstring out;
    for (wchar_t c : Trim(in))
        out += (std::iswalnum(c) || c == L'-' || c == L'_' || c == L' ' || c == L'.') ? c : L'-';
    while (!out.empty() && (out.back() == L'.' || out.back() == L' ')) out.pop_back();
    if (out == L"." || out == L"..") out.clear();
    return out;
}

// Case-insensitive wildcard match supporting '*' and '?', and '|' for alternatives
// e.g. "javaw.exe|java.exe".
inline bool WildcardMatchOne(const wchar_t* p, const wchar_t* s) {
    const wchar_t* star = nullptr;
    const wchar_t* ss = s;
    while (*s) {
        if (*p == L'?' || std::towlower(*p) == std::towlower(*s)) { ++p; ++s; continue; }
        if (*p == L'*') { star = p++; ss = s; continue; }
        if (star) { p = star + 1; s = ++ss; continue; }
        return false;
    }
    while (*p == L'*') ++p;
    return *p == 0;
}

inline bool WildcardMatch(const std::wstring& pattern, const std::wstring& text) {
    if (pattern.empty()) return true;
    for (auto& alt : Split(pattern, L'|'))
        if (!alt.empty() && WildcardMatchOne(alt.c_str(), text.c_str())) return true;
    return false;
}

} // namespace lens

#include "DataDir.h" // DataDir(): where shaders, presets, profiles and settings live
