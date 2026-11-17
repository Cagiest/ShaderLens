#include "Tray.h"

namespace lens {

bool Tray::Create(HWND owner, UINT callbackMsg) {
    m_nid = {};
    m_nid.cbSize = sizeof(m_nid);
    m_nid.hWnd = owner;
    m_nid.uID = 1;
    m_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    m_nid.uCallbackMessage = callbackMsg;
    m_nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(m_nid.szTip, L"ShaderLens");
    if (!Shell_NotifyIconW(NIM_ADD, &m_nid)) return false;
    m_nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &m_nid);
    m_created = true;
    return true;
}

void Tray::Destroy() {
    if (m_created) Shell_NotifyIconW(NIM_DELETE, &m_nid);
    m_created = false;
}

void Tray::SetTooltip(const std::wstring& text) {
    if (!m_created) return;
    m_nid.uFlags = NIF_TIP | NIF_SHOWTIP;
    wcsncpy_s(m_nid.szTip, text.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &m_nid);
}

void Tray::Notify(const std::wstring& title, const std::wstring& text, bool error) {
    if (!m_created) return;
    m_nid.uFlags = NIF_INFO;
    wcsncpy_s(m_nid.szInfoTitle, title.c_str(), _TRUNCATE);
    wcsncpy_s(m_nid.szInfo, text.c_str(), _TRUNCATE);
    m_nid.dwInfoFlags = (error ? NIIF_ERROR : NIIF_INFO) | NIIF_NOSOUND;
    Shell_NotifyIconW(NIM_MODIFY, &m_nid);
}

} // namespace lens
