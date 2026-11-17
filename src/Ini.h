#pragma once
#include <string>
#include <vector>
#include <filesystem>

namespace lens {

// Minimal INI reader. Also reads RetroArch-style .slangp/.preset files (keys with no section).
// Sections and keys are matched case-insensitively; original key spelling is preserved so
// shader parameter names keep their case.
struct IniEntry {
    std::wstring section; // lower-case
    std::wstring key;     // original case
    std::wstring value;   // trimmed, unquoted
};

class Ini {
public:
    bool Load(const std::filesystem::path& path);
    const std::wstring* Get(const std::wstring& section, const std::wstring& key) const;
    std::wstring GetOr(const std::wstring& section, const std::wstring& key, const std::wstring& fallback) const;
    const std::vector<IniEntry>& Entries() const { return m_entries; }

private:
    std::vector<IniEntry> m_entries;
};

// Line-based INI editor used when saving from the settings panel: it changes only the keys
// it's told to and keeps comments, ordering and everything else exactly as the user wrote it.
class IniEditor {
public:
    bool Load(const std::filesystem::path& path); // a missing file starts empty
    void SetText(const std::wstring& text);
    // Replaces the key's value in `section` ("" = before the first [section]) or appends it.
    void Set(const std::wstring& section, const std::wstring& key, const std::wstring& value);
    // Removes the key lines of a section (comments stay) and writes `entries` in their place.
    void ReplaceKeys(const std::wstring& section, const std::vector<std::pair<std::wstring, std::wstring>>& entries);
    // Removes every key (in any section) for which `pred(key)` is true.
    template <class Pred> void RemoveKeysIf(Pred pred) {
        for (size_t i = 0; i < m_lines.size();) {
            std::wstring key;
            if (KeyOf(m_lines[i], key) && pred(key)) m_lines.erase(m_lines.begin() + i);
            else ++i;
        }
    }
    void AppendLine(const std::wstring& line) { m_lines.push_back(line); }
    bool Save(const std::filesystem::path& path) const;

private:
    static bool KeyOf(const std::wstring& line, std::wstring& key);
    // [begin, end) of a section's body; creates the section at the end if missing.
    void SectionRange(const std::wstring& section, size_t& begin, size_t& end);
    std::vector<std::wstring> m_lines;
};

} // namespace lens
