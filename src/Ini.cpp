#include "Ini.h"
#include "Util.h"

namespace lens {

bool Ini::Load(const std::filesystem::path& path) {
    m_entries.clear();
    std::wstring text;
    if (!ReadTextFile(path, text)) return false;

    std::wstring section;
    for (auto& raw : Split(text, L'\n')) {
        std::wstring line = Trim(raw);
        if (line.empty() || line[0] == L'#' || line[0] == L';') continue;
        if (line.front() == L'[' && line.back() == L']') {
            section = ToLower(Trim(line.substr(1, line.size() - 2)));
            continue;
        }
        size_t eq = line.find(L'=');
        if (eq == std::wstring::npos) continue;
        std::wstring key = Trim(line.substr(0, eq));
        std::wstring value = Trim(line.substr(eq + 1));
        // Strip trailing comments only for unquoted values ("  # comment").
        if (!value.empty() && value[0] != L'"') {
            size_t c = value.find(L" #");
            if (c == std::wstring::npos) c = value.find(L" ;");
            if (c != std::wstring::npos) value = Trim(value.substr(0, c));
        }
        m_entries.push_back({section, key, Unquote(value)});
    }
    return true;
}

const std::wstring* Ini::Get(const std::wstring& section, const std::wstring& key) const {
    std::wstring s = ToLower(section), k = ToLower(key);
    const std::wstring* found = nullptr;
    for (auto& e : m_entries)
        if (e.section == s && ToLower(e.key) == k) found = &e.value; // last one wins
    return found;
}

bool IniEditor::Load(const std::filesystem::path& path) {
    std::wstring text;
    if (!ReadTextFile(path, text)) { m_lines.clear(); return false; }
    SetText(text);
    return true;
}

void IniEditor::SetText(const std::wstring& text) {
    m_lines.clear();
    for (auto& l : Split(text, L'\n')) {
        std::wstring line = l;
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        m_lines.push_back(line);
    }
    while (!m_lines.empty() && Trim(m_lines.back()).empty()) m_lines.pop_back();
}

bool IniEditor::KeyOf(const std::wstring& line, std::wstring& key) {
    std::wstring t = Trim(line);
    if (t.empty() || t[0] == L'#' || t[0] == L';' || t[0] == L'[') return false;
    size_t eq = t.find(L'=');
    if (eq == std::wstring::npos) return false;
    key = Trim(t.substr(0, eq));
    return !key.empty();
}

void IniEditor::SectionRange(const std::wstring& section, size_t& begin, size_t& end) {
    std::wstring want = ToLower(section);
    auto isHeader = [](const std::wstring& l, std::wstring* name) {
        std::wstring t = Trim(l);
        if (t.size() < 2 || t.front() != L'[' || t.back() != L']') return false;
        if (name) *name = ToLower(Trim(t.substr(1, t.size() - 2)));
        return true;
    };
    if (want.empty()) {
        begin = 0;
        end = 0;
        while (end < m_lines.size() && !isHeader(m_lines[end], nullptr)) ++end;
        return;
    }
    for (size_t i = 0; i < m_lines.size(); ++i) {
        std::wstring name;
        if (!isHeader(m_lines[i], &name) || name != want) continue;
        begin = i + 1;
        end = begin;
        while (end < m_lines.size() && !isHeader(m_lines[end], nullptr)) ++end;
        return;
    }
    if (!m_lines.empty()) m_lines.push_back(L"");
    m_lines.push_back(L"[" + section + L"]");
    begin = end = m_lines.size();
}

void IniEditor::Set(const std::wstring& section, const std::wstring& key, const std::wstring& value) {
    size_t begin, end;
    SectionRange(section, begin, end);
    std::wstring k;
    for (size_t i = begin; i < end; ++i) {
        if (KeyOf(m_lines[i], k) && ToLower(k) == ToLower(key)) {
            m_lines[i] = key + L" = " + value;
            return;
        }
    }
    // Insert after the last non-blank line of the section so blank separators stay put.
    size_t at = end;
    while (at > begin && Trim(m_lines[at - 1]).empty()) --at;
    m_lines.insert(m_lines.begin() + at, key + L" = " + value);
}

void IniEditor::ReplaceKeys(const std::wstring& section, const std::vector<std::pair<std::wstring, std::wstring>>& entries) {
    size_t begin, end;
    SectionRange(section, begin, end);
    std::wstring k;
    for (size_t i = begin; i < end;) {
        if (KeyOf(m_lines[i], k)) { m_lines.erase(m_lines.begin() + i); --end; }
        else ++i;
    }
    size_t at = end;
    while (at > begin && Trim(m_lines[at - 1]).empty()) --at;
    for (auto& [key, value] : entries) m_lines.insert(m_lines.begin() + at++, key + L" = " + value);
}

bool IniEditor::Save(const std::filesystem::path& path) const {
    std::wstring text;
    for (auto& l : m_lines) text += l + L"\r\n";
    std::string bytes = ToUtf8(text);
    // Write to a temp file and swap it in, so a crash never leaves a half-written profile.
    std::filesystem::path tmp = path;
    tmp += L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    BOOL ok = WriteFile(h, bytes.data(), (DWORD)bytes.size(), &written, nullptr);
    CloseHandle(h);
    if (!ok || written != bytes.size()) { DeleteFileW(tmp.c_str()); return false; }
    return MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE;
}

std::wstring Ini::GetOr(const std::wstring& section, const std::wstring& key, const std::wstring& fallback) const {
    auto v = Get(section, key);
    return v ? *v : fallback;
}

} // namespace lens
