#pragma once
#include <windows.h>
#include <shellapi.h>
#include <string>

namespace lens {

class Tray {
public:
    ~Tray() { Destroy(); }
    bool Create(HWND owner, UINT callbackMsg);
    void Destroy();
    void SetTooltip(const std::wstring& text);
    void Notify(const std::wstring& title, const std::wstring& text, bool error = false);

private:
    NOTIFYICONDATAW m_nid{};
    bool m_created = false;
};

} // namespace lens
