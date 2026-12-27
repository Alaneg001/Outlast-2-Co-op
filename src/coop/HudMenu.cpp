#include "HudMenu.hpp"
#include "../common/Logger.hpp"
#include "KeyBinding.hpp"
#include "KeyCapture.hpp"
#include "MouseGate.hpp"
#include "TextEntry.hpp"
#include "Lang.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace o2coop {

namespace {

HudMenu* g_hudInstance = nullptr;
bool     g_antiPauseFlag = false;

WNDPROC  g_origWndProcFn = nullptr;

struct EnumHwndData {
    DWORD pid = 0;
    HWND  found = nullptr;
};

BOOL CALLBACK FindO2WindowProc(HWND hwnd, LPARAM lp) {
    auto* d = reinterpret_cast<EnumHwndData*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == d->pid && IsWindowVisible(hwnd)) {
        wchar_t cls[64]{};
        GetClassNameW(hwnd, cls, 64);
        if (wcsstr(cls, L"LaunchUnreal") != nullptr || wcsstr(cls, L"Unreal") != nullptr) {
            d->found = hwnd;
            return FALSE;
        }
        if (!d->found) d->found = hwnd;
    }
    return TRUE;
}

KeyCapture g_keys;

LRESULT CALLBACK AntiPauseWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    const MouseGate gate = g_mouseGate.Get(GetTickCount64());
    if (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) {
        if (gate != MouseGate::Menu) {
            std::lock_guard<std::mutex> lock(g_keys.mutex);
            g_keys.menu = false;
        }
        if (g_keys.Filter(msg, wParam, lParam)) return 0;
    }
    if (gate != MouseGate::Game && msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST &&
        g_keys.FilterMouse(msg, wParam, gate == MouseGate::Menu)) return 0;
    if (gate == MouseGate::Menu && msg == WM_SETCURSOR && LOWORD(lParam) == HTCLIENT) {
        SetCursor(nullptr); // menu rysuje wlasny kursor
        return TRUE;
    }
    if (g_antiPauseFlag) {
        if ((msg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE) ||
            (msg == WM_ACTIVATEAPP && wParam == FALSE) ||
            msg == WM_KILLFOCUS) {
            return 0;
        }
    }
    return CallWindowProcW(g_origWndProcFn, hwnd, msg, wParam, lParam);
}

} // namespace

void HudMenu::InstallAntiPauseHook() {
    if (m_gameHwnd) return;
    EnumHwndData d{ GetCurrentProcessId(), nullptr };
    EnumWindows(FindO2WindowProc, reinterpret_cast<LPARAM>(&d));
    if (!d.found) return;
    g_hudInstance   = this;
    LONG_PTR prev   = SetWindowLongPtrW(d.found, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&AntiPauseWndProc));
    if (prev) {
        m_gameHwnd      = d.found;
        m_origWndProc   = reinterpret_cast<void*>(prev);
        g_origWndProcFn = reinterpret_cast<WNDPROC>(prev);
        O2_LOG_INFO("HudMenu: podpieto Anti-Pause WndProc na oknie %p (brak pauzy przy Alt-Tab / 2 oknach)", m_gameHwnd);
    }
}

void HudMenu::RemoveAntiPauseHook() {
    g_antiPauseFlag = false;
    if (m_gameHwnd && m_origWndProc) {
        SetWindowLongPtrW(reinterpret_cast<HWND>(m_gameHwnd), GWLP_WNDPROC,
                          reinterpret_cast<LONG_PTR>(m_origWndProc));
    }
    m_gameHwnd      = nullptr;
    m_origWndProc   = nullptr;
    g_origWndProcFn = nullptr;
    std::lock_guard<std::mutex> lock(g_keys.mutex);
    g_keys.typing = g_keys.menu = false;
    g_mouseGate.Set(MouseGate::Game, 0);
    if (g_hudInstance == this) g_hudInstance = nullptr;
}

void HudMenu::ResolveSymbols(ue3::Reflection& refl) {
    m_fnSetPos       = refl.FindFunction("Function Engine.Canvas.SetPos");
    m_fnSetDrawColor = refl.FindFunction("Function Engine.Canvas.SetDrawColor");
    m_fnDrawText     = refl.FindFunction("Function Engine.Canvas.DrawText");
    m_fnDrawRect     = refl.FindFunction("Function Engine.Canvas.DrawRect");
    m_fnProject      = refl.FindFunction("Function Engine.Canvas.Project");

    if (auto* clsHud = refl.FindClass("Class Engine.HUD")) {
        m_hudCanvasOff = refl.FindPropertyOffset(clsHud, "Canvas");
    }
    if (auto* clsOlHud = refl.FindClass("Class OLGame.OLHUD")) {
        m_olHudSmallFontOff = refl.FindPropertyOffset(clsOlHud, "SmallFont");
    }
    if (auto* clsCanvas = refl.FindClass("Class Engine.Canvas")) {
        m_canvasFontOff   = refl.FindPropertyOffset(clsCanvas, "Font");
        m_canvasDefTexOff = refl.FindPropertyOffset(clsCanvas, "DefaultTexture");
        m_canvasClipXOff  = refl.FindPropertyOffset(clsCanvas, "ClipX");
        m_canvasClipYOff  = refl.FindPropertyOffset(clsCanvas, "ClipY");
    }

    if (m_fnSetPos) {
        m_setPosXOff = refl.FindPropertyOffset(m_fnSetPos, "PosX");
        m_setPosYOff = refl.FindPropertyOffset(m_fnSetPos, "PosY");
        m_setPosSize = refl.GetFunctionParmsSize(m_fnSetPos);
    }
    if (m_fnSetDrawColor) {
        m_setColROff = refl.FindPropertyOffset(m_fnSetDrawColor, "R");
        m_setColGOff = refl.FindPropertyOffset(m_fnSetDrawColor, "G");
        m_setColBOff = refl.FindPropertyOffset(m_fnSetDrawColor, "B");
        m_setColAOff = refl.FindPropertyOffset(m_fnSetDrawColor, "A");
        m_setColSize = refl.GetFunctionParmsSize(m_fnSetDrawColor);
    }
    if (m_fnDrawText) {
        m_dtTextOff   = refl.FindPropertyOffset(m_fnDrawText, "Text");
        m_dtXScaleOff = refl.FindPropertyOffset(m_fnDrawText, "XScale");
        m_dtYScaleOff = refl.FindPropertyOffset(m_fnDrawText, "YScale");
        m_dtSize      = refl.GetFunctionParmsSize(m_fnDrawText);
    }
    if (m_fnDrawRect) {
        m_drWOff   = refl.FindPropertyOffset(m_fnDrawRect, "RectX");
        m_drHOff   = refl.FindPropertyOffset(m_fnDrawRect, "RectY");
        m_drTexOff = refl.FindPropertyOffset(m_fnDrawRect, "Tex");
        m_drSize   = refl.GetFunctionParmsSize(m_fnDrawRect);
    }
    if (m_fnProject) {
        m_projLocOff = refl.FindPropertyOffset(m_fnProject, "Location");
        if (m_projLocOff < 0) m_projLocOff = refl.FindPropertyOffset(m_fnProject, "L");
        if (m_projLocOff < 0) m_projLocOff = 0;
        m_projRetOff = refl.FindPropertyOffset(m_fnProject, "ReturnValue");
        if (m_projRetOff < 0) m_projRetOff = 12;
        m_projSize   = refl.GetFunctionParmsSize(m_fnProject);
        if (m_projSize < 24) m_projSize = 24;
    }

    if (auto* clsFont = refl.FindClass("Class Engine.Font")) {
        auto fonts = refl.FindInstancesOfClass(clsFont, true);
        for (auto* f : fonts) {
            std::string fn = refl.GetObjectName(f);
            if (!m_fallbackFont) m_fallbackFont = f;
            if (fn.find("SmallFont") != std::string::npos || fn.find("TinyFont") != std::string::npos) {
                m_fallbackFont = f;
                break;
            }
        }
    }

    O2_LOG_INFO("HudMenu: CanvasOff=0x%X FontOff=0x%X DefTexOff=0x%X FallbackFont=%s DrawText=%p(sz=%d) Project=%p(sz=%d)",
                m_hudCanvasOff, m_olHudSmallFontOff, m_canvasDefTexOff,
                m_fallbackFont ? refl.GetObjectName(m_fallbackFont).c_str() : "NONE",
                m_fnDrawText, m_dtSize, m_fnProject, m_projSize);
}

void HudMenu::AddChatLine(const std::string& sender, const std::string& text) {
    ChatEntry ce{};
    ce.line   = sender.empty() ? text : (sender + ": " + text);
    ce.ttlSec = 9.0f;
    m_chatLog.push_back(std::move(ce));
    while (m_chatLog.size() > 7) m_chatLog.pop_front();
}

void HudMenu::ShowToast(const std::string& msg, float durationSec) {
    m_toastMsg   = msg;
    m_toastTimer = durationSec;
}

void HudMenu::DrawCanvasRect(ue3::ProcessEventFn origPE, ue3::UObject* canvas,
                             float x, float y, float w, float h, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (!canvas || !origPE || !m_fnSetPos || !m_fnSetDrawColor || !m_fnDrawRect) return;
    if (m_setPosSize > 64 || m_setColSize > 64 || m_drSize > 64) return;

    uint8_t pPos[64]{};
    if (m_setPosXOff >= 0) std::memcpy(pPos + m_setPosXOff, &x, 4);
    if (m_setPosYOff >= 0) std::memcpy(pPos + m_setPosYOff, &y, 4);
    origPE(canvas, m_fnSetPos, pPos, nullptr);

    uint8_t pCol[64]{};
    if (m_setColROff >= 0) pCol[m_setColROff] = r;
    if (m_setColGOff >= 0) pCol[m_setColGOff] = g;
    if (m_setColBOff >= 0) pCol[m_setColBOff] = b;
    if (m_setColAOff >= 0) pCol[m_setColAOff] = a;
    origPE(canvas, m_fnSetDrawColor, pCol, nullptr);

    uint8_t pRect[64]{};
    if (m_drWOff >= 0) std::memcpy(pRect + m_drWOff, &w, 4);
    if (m_drHOff >= 0) std::memcpy(pRect + m_drHOff, &h, 4);
    if (m_drTexOff >= 0 && m_canvasDefTexOff >= 0) {
        ue3::UObject* defTex = nullptr;
        if (ue3::Reflection::Get().ReadAt(canvas, m_canvasDefTexOff, defTex) && defTex) {
            std::memcpy(pRect + m_drTexOff, &defTex, sizeof(ue3::UObject*));
        }
    }
    origPE(canvas, m_fnDrawRect, pRect, nullptr);
}

void HudMenu::DrawCanvasText(ue3::ProcessEventFn origPE, ue3::UObject* canvas,
                             float x, float y, const std::string& text,
                             uint8_t r, uint8_t g, uint8_t b, uint8_t a, float scale) {
    if (!canvas || !origPE || !m_fnSetPos || !m_fnSetDrawColor || !m_fnDrawText) return;
    if (m_setPosSize > 64 || m_setColSize > 64 || m_dtSize > 192 || m_dtTextOff < 0) return;

    uint8_t pPos[64]{};
    if (m_setPosXOff >= 0) std::memcpy(pPos + m_setPosXOff, &x, 4);
    if (m_setPosYOff >= 0) std::memcpy(pPos + m_setPosYOff, &y, 4);
    origPE(canvas, m_fnSetPos, pPos, nullptr);

    uint8_t pCol[64]{};
    if (m_setColROff >= 0) pCol[m_setColROff] = r;
    if (m_setColGOff >= 0) pCol[m_setColGOff] = g;
    if (m_setColBOff >= 0) pCol[m_setColBOff] = b;
    if (m_setColAOff >= 0) pCol[m_setColAOff] = a;
    origPE(canvas, m_fnSetDrawColor, pCol, nullptr);

    uint8_t pTxt[192]{};
    ue3::FStringView view(text);
    std::memcpy(pTxt + m_dtTextOff, &view.ue, sizeof(ue3::FString));
    if (m_dtXScaleOff >= 0) std::memcpy(pTxt + m_dtXScaleOff, &scale, 4);
    if (m_dtYScaleOff >= 0) std::memcpy(pTxt + m_dtYScaleOff, &scale, 4);
    origPE(canvas, m_fnDrawText, pTxt, nullptr);
}

bool HudMenu::ProjectWorld(ue3::ProcessEventFn origPE, ue3::UObject* canvas,
                           const ue3::FVector& worldPos, ue3::FVector& outScreen) {
    if (!canvas || !origPE || !m_fnProject || m_projLocOff < 0 || m_projRetOff < 0 || m_projSize > 128) return false;
    uint8_t parms[128]{};
    std::memcpy(parms + m_projLocOff, &worldPos, sizeof(ue3::FVector));
    origPE(canvas, m_fnProject, parms, nullptr);
    std::memcpy(&outScreen, parms + m_projRetOff, sizeof(ue3::FVector));
    return true;
}

void HudMenu::BeginTextInput() {
    std::lock_guard<std::mutex> lock(g_keys.mutex);
    g_keys.queue.clear();
    g_keys.typing = true;
    // The key that opened the field must not become its first letter.
    for (int vk = 1; vk < 256; ++vk) if (GetAsyncKeyState(vk) & 0x8000) g_keys.Hold(vk);
}

void HudMenu::EndTextInput() {
    std::lock_guard<std::mutex> lock(g_keys.mutex);
    g_keys.typing = false;
    g_keys.queue.clear();
    for (int vk = 1; vk < 256; ++vk) {
        m_prevKey[vk] = (GetAsyncKeyState(vk) & 0x8000) != 0;
        if (m_prevKey[vk]) g_keys.Hold(vk);
    }
}

HudMenu::TextResult HudMenu::EditText(std::string& target, size_t maxBytes, TextFilter filter) {
    if (!m_gameHwnd) {
        // No window hook: only plain letters, read directly from the keyboard state.
        auto pressed = [&](int vk) {
            const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
            const bool edge = down && !m_prevKey[vk];
            m_prevKey[vk] = down;
            return edge;
        };
        if (pressed(VK_ESCAPE)) return TextResult::Cancel;
        if (pressed(VK_RETURN)) return TextResult::Accept;
        HandleTextEditInput(target, maxBytes, filter);
        return TextResult::Editing;
    }

    std::vector<TypedKey> typed;
    {
        std::lock_guard<std::mutex> lock(g_keys.mutex);
        typed.swap(g_keys.queue);
    }
    for (const auto& key : typed) {
        if (key.vk == VK_ESCAPE) return TextResult::Cancel;
        if (key.vk == VK_RETURN) return TextResult::Accept;
        if (key.vk == VK_BACK) {
            text::Utf8PopBack(target);
            continue;
        }
        for (int i = 0; i < key.count; ++i) {
            uint32_t cp = key.chars[i];
            if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < key.count) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (static_cast<uint32_t>(key.chars[++i]) - 0xDC00);
            }
            const bool digit = cp >= '0' && cp <= '9';
            if (filter == TextFilter::Digits && !digit) continue;
            if (filter == TextFilter::Ip && !digit && cp != '.') continue;
            text::AppendCodepoint(target, cp, maxBytes);
        }
    }
    return TextResult::Editing;
}

void HudMenu::HandleTextEditInput(std::string& target, size_t maxLen, TextFilter filter) {
    auto keyPressed = [&](int vk) -> bool {
        bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
        bool edge = down && !m_prevKey[vk];
        m_prevKey[vk] = down;
        return edge;
    };

    if (keyPressed(VK_BACK)) text::Utf8PopBack(target);
    if (target.size() >= maxLen) return;

    bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    for (int vk = '0'; vk <= '9'; ++vk) {
        if (keyPressed(vk)) target.push_back(static_cast<char>(vk));
    }
    for (int vk = VK_NUMPAD0; vk <= VK_NUMPAD9; ++vk) {
        if (keyPressed(vk)) target.push_back(static_cast<char>('0' + (vk - VK_NUMPAD0)));
    }
    if (filter == TextFilter::Digits) return;

    if (keyPressed(VK_OEM_PERIOD) || keyPressed(VK_DECIMAL)) target.push_back('.');
    if (filter == TextFilter::Ip) return;

    for (int vk = 'A'; vk <= 'Z'; ++vk) {
        if (keyPressed(vk)) target.push_back(static_cast<char>(shift ? vk : (vk + 32)));
    }
    if (keyPressed(VK_SPACE)) target.push_back(' ');
    if (keyPressed(VK_OEM_MINUS)) target.push_back(shift ? '_' : '-');
    if (keyPressed(VK_OEM_COMMA)) target.push_back(',');
}

void HudMenu::OpenMenu(const HudSnapshot& snap) {
    if (!snap.d3dOverlayActive) {
        // Menu rysuje nakladka DX11. Bez niej byloby niewidoczne, a zabraloby klawiature i mysz.
        ShowToast(Tr("Menu Co-op jeszcze sie laduje. Sprobuj za chwile.", "The Co-op menu is still loading. Try again in a moment."));
        return;
    }
    m_menu.Open(snap);
    m_entryPicture.reset();
    // Klawisz albo przycisk, ktory otworzyl menu, nie moze od razu czegos w nim nacisnac.
    for (int vk = 1; vk < 256; ++vk) m_prevKey[vk] = (GetAsyncKeyState(vk) & 0x8000) != 0;
}

// Gra trzyma systemowy kursor w miejscu, wiec menu ma wlasny: zbiera przesuniecia i odstawia kursor na srodek okna.
void HudMenu::TrackMouse(MenuInput& in, float screenW) {
    HWND hwnd = reinterpret_cast<HWND>(m_gameHwnd);
    RECT rc{};
    if (!hwnd || !GetClientRect(hwnd, &rc) || rc.right <= 0 || rc.bottom <= 0) return;
    const float unit = ui::Canvas::kScreenH / static_cast<float>(rc.bottom);
    POINT origin{ 0, 0 }, now{};
    ClientToScreen(hwnd, &origin);
    if (!GetCursorPos(&now)) return;

    const auto park = [&] {
        SetCursorPos(origin.x + rc.right / 2, origin.y + rc.bottom / 2);
        POINT placed{};
        GetCursorPos(&placed); // gra moze go przyciac do okna
        m_mouseHomeX = placed.x;
        m_mouseHomeY = placed.y;
    };
    if (!m_mouseTracked) {
        m_mouseTracked = true;
        m_mouseBackX   = now.x;
        m_mouseBackY   = now.y;
        m_mouseX       = std::clamp(static_cast<float>(now.x - origin.x) * unit, 0.0f, screenW);
        m_mouseY       = std::clamp(static_cast<float>(now.y - origin.y) * unit, 0.0f, ui::Canvas::kScreenH);
        m_mouseRepeat  = m_mouseBiasX = m_mouseBiasY = m_mouseLastX = m_mouseLastY = 0;
        park();
    } else {
        const int dx = now.x - m_mouseHomeX, dy = now.y - m_mouseHomeY;
        // Gdyby gra tez ustawiala kursor, ale o piksel obok, to samo male przesuniecie wracaloby w kazdej klatce.
        const bool same = (dx || dy) && dx == m_mouseLastX && dy == m_mouseLastY && std::abs(dx) <= 2 && std::abs(dy) <= 2;
        m_mouseRepeat = same ? m_mouseRepeat + 1 : 0;
        if (m_mouseRepeat >= 20)  { m_mouseBiasX = dx; m_mouseBiasY = dy; }
        else if (!dx && !dy)      { m_mouseBiasX = m_mouseBiasY = 0; }
        m_mouseLastX = dx;
        m_mouseLastY = dy;
        const float mx = static_cast<float>(dx - m_mouseBiasX) * unit, my = static_cast<float>(dy - m_mouseBiasY) * unit;
        in.mouseMoved = mx != 0.0f || my != 0.0f;
        m_mouseX = std::clamp(m_mouseX + mx, 0.0f, screenW);
        m_mouseY = std::clamp(m_mouseY + my, 0.0f, ui::Canvas::kScreenH);
        if (dx || dy) park();
    }
    in.mouseX = m_mouseX;
    in.mouseY = m_mouseY;
}

void HudMenu::ReleaseMouse() {
    if (!m_mouseTracked) return;
    m_mouseTracked = false;
    SetCursorPos(m_mouseBackX, m_mouseBackY);
}

// Przycisk "Co-op" w prawym gornym rogu menu glownego i menu pauzy. Tu obowiazuje zwykly kursor gry.
bool HudMenu::UpdateEntry(bool click) {
    m_entryHover = false;
    if (!m_showEntry) {
        m_entryPicture.reset();
        return false;
    }
    const ui::Rect r{ m_screenW - 292.0f, 34.0f, 252.0f, 50.0f };
    HWND  hwnd = reinterpret_cast<HWND>(m_gameHwnd);
    RECT  rc{};
    POINT p{};
    if (hwnd && GetClientRect(hwnd, &rc) && rc.bottom > 0 && GetCursorPos(&p) && ScreenToClient(hwnd, &p)) {
        const float unit = ui::Canvas::kScreenH / static_cast<float>(rc.bottom);
        m_entryHover = r.Contains(static_cast<float>(p.x) * unit, static_cast<float>(p.y) * unit);
    }
    ui::Canvas c{};
    c.area = r;
    c.Fill(r, m_entryHover ? ui::Color{ 34, 72, 45, 225 } : ui::Color{ 6, 8, 7, 190 }, { 72, 82, 75, 200 });
    c.Corners(r, { 222, 230, 224, 255 }, 12.0f, 2.0f);
    c.Text({ r.x + 22.0f, r.y, 130.0f, r.h }, "Co-op", { 216, 223, 217, 255 }, 27.0f);
    c.Text({ r.x + 130.0f, r.y, 100.0f, r.h }, "F1", { 124, 214, 138, 255 }, 21.0f, ui::Align::Right);
    if (!m_entryPicture || !(*m_entryPicture == c)) m_entryPicture = std::make_shared<const ui::Canvas>(std::move(c));
    return click && m_entryHover;
}

void HudMenu::PollInput(CoopConfig& cfg, const HudMenuCallbacks& cb,
                        const std::function<HudSnapshot()>& snapshot, float deltaTime) {
    if (!m_autoMenuChecked) {
        m_autoMenuChecked = true;
        char buf[32]{};
        DWORD n = GetEnvironmentVariableA("O2COOP_AUTO_OPEN_MENU_SEC", buf, sizeof(buf));
        if (n > 0 && n < sizeof(buf)) {
            float sec = static_cast<float>(std::atof(buf));
            if (sec > 0.0f) m_autoMenuTimer = sec;
        }
    }
    if (m_autoMenuTimer > 0.0f) {
        m_autoMenuTimer -= deltaTime;
        if (m_autoMenuTimer <= 0.0f) OpenMenu(snapshot());
    }

    if (m_toastTimer > 0.0f) m_toastTimer -= deltaTime;
    for (auto& ce : m_chatLog) ce.ttlSec -= deltaTime;
    while (!m_chatLog.empty() && m_chatLog.front().ttlSec <= 0.0f) {
        m_chatLog.pop_front();
    }

    // Closing the menu with Esc must not open the pause menu of the game.
    struct MenuCapture {
        HudMenu& hud;
        ~MenuCapture() {
            const bool open = hud.m_menu.IsOpen();
            {
                std::lock_guard<std::mutex> lock(g_keys.mutex);
                if (g_keys.menu && !open) {
                    for (int vk = 1; vk < 256; ++vk)
                        if (KeyCapture::IsMenuKey(vk) && (GetAsyncKeyState(vk) & 0x8000)) g_keys.Hold(vk);
                }
                g_keys.menu = open;
            }
            if (!open) hud.ReleaseMouse();
            g_mouseGate.Set(open ? MouseGate::Menu : (hud.m_entryHover ? MouseGate::NoClicks : MouseGate::Game), GetTickCount64());
        }
    } menuCapture{ *this };

    HWND fg = GetForegroundWindow();
    DWORD fgPid = 0;
    if (fg) GetWindowThreadProcessId(fg, &fgPid);
    if (fgPid != GetCurrentProcessId()) {
        std::memset(m_prevKey, 0, sizeof(m_prevKey));
        m_mouseTracked = false; // po powrocie kursor zaczyna tam, gdzie zostawil go system
        m_entryHover   = false;
        return;
    }

    auto keyEdge = [&](int vk) -> bool {
        bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
        bool edge = down && !m_prevKey[vk];
        m_prevKey[vk] = down;
        return edge;
    };

    if (m_chatTyping) {
        const auto result = EditText(m_chatBuf, sizeof(net::PacketChatMessage::text) - 1, TextFilter::Any);
        if (result == TextResult::Editing) return;
        if (result == TextResult::Accept && !m_chatBuf.empty() && cb.onSendChat) cb.onSendChat(m_chatBuf);
        m_chatTyping = false;
        m_chatBuf.clear();
        EndTextInput();
        return;
    }

    MenuInput in{};
    in.nowMs = GetTickCount64();
    const bool editing = m_menu.IsOpen() && m_menu.IsEditing();
    if (editing) {
        const auto filter = m_menu.EditField() == CoopMenu::Field::Digits ? TextFilter::Digits
                          : (m_menu.EditField() == CoopMenu::Field::Ip ? TextFilter::Ip : TextFilter::Any);
        const auto result = EditText(m_menu.EditBuffer(), m_menu.EditLimit(), filter);
        in.edit = result == TextResult::Editing ? MenuInput::Edit::Typing
                : (result == TextResult::Accept ? MenuInput::Edit::Accept : MenuInput::Edit::Cancel);
    } else {
        // Globalne skroty klawiszowe
        if (keyEdge(VK_F1)) {
            if (m_menu.IsOpen()) m_menu.Close();
            else                 OpenMenu(snapshot());
            return;
        }
        if (!m_menu.IsOpen() && keyEdge('T')) {
            m_chatTyping = true;
            m_chatBuf.clear();
            BeginTextInput();
            return;
        }
        if (keyEdge(VK_F6) && cb.onTeleportToPartner) cb.onTeleportToPartner();
        if (keyEdge(VK_F7) && cb.onForceSyncMap)      cb.onForceSyncMap();
        if (keyEdge(VK_F8) && cb.onSummonPartner)     cb.onSummonPartner();
        if (!m_menu.IsOpen()) {
            if (cfg.pingKey && keyEdge(cfg.pingKey) && cb.onPing) cb.onPing();
            if (cfg.giveBatteryKey && keyEdge(cfg.giveBatteryKey) && cb.onGiveItem) cb.onGiveItem(0);
            if (cfg.giveBandageKey && keyEdge(cfg.giveBandageKey) && cb.onGiveItem) cb.onGiveItem(1);
        }
    }

    in.click      = keyEdge(VK_LBUTTON);
    in.rightClick = keyEdge(VK_RBUTTON);
    if (!m_menu.IsOpen()) {
        if (UpdateEntry(in.click)) {
            m_entryHover = false;
            OpenMenu(snapshot());
        }
        return;
    }

    TrackMouse(in, m_screenW);
    {
        std::lock_guard<std::mutex> lock(g_keys.mutex);
        in.wheel     = g_keys.wheel;
        g_keys.wheel = 0;
    }
    if (!editing) {
        // Przytrzymana strzalka przewija liste
        const auto held = [&](int vk) {
            if (keyEdge(vk)) {
                m_repeatKey = vk;
                m_repeatAt  = in.nowMs + 380;
                return true;
            }
            if (m_repeatKey != vk || !m_prevKey[vk] || in.nowMs < m_repeatAt) return false;
            m_repeatAt = in.nowMs + 70;
            return true;
        };
        in.up      = held(VK_UP);
        in.down    = held(VK_DOWN);
        in.left    = held(VK_LEFT);
        in.right   = held(VK_RIGHT);
        in.enter   = keyEdge(VK_RETURN);
        in.back    = keyEdge(VK_ESCAPE);
        in.tab     = keyEdge(VK_TAB) && !(GetAsyncKeyState(VK_MENU) & 0x8000);
        in.refresh = keyEdge(VK_F5);
    }
    m_menu.Frame(in, m_screenW, cfg, cb, snapshot());

    const bool nowEditing = m_menu.IsOpen() && m_menu.IsEditing();
    if (editing && !nowEditing) EndTextInput();
    if (!editing && nowEditing) BeginTextInput();
}

void HudMenu::RenderOnHud(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                          ue3::UObject* hudObj, const CoopConfig& cfg, const HudSnapshot& snap,
                          NameplateOverlayData* outOverlay, HudUiOverlayData* outUi) {
    if (!hudObj || !origPE || m_hudCanvasOff < 0) return;
    ue3::UObject* canvas = nullptr;
    if (!refl.ReadAt(hudObj, m_hudCanvasOff, canvas) || !refl.IsReadablePtr(canvas, 0x100)) return;
    RenderOnCanvas(refl, origPE, canvas, hudObj, cfg, snap, outOverlay, outUi);
}

HudMenu::ScreenPoint HudMenu::ProjectForHud(ue3::ProcessEventFn origPE, ue3::UObject* canvas, const HudSnapshot& snap,
                                            const ue3::FVector& world, float clipX, float clipY) {
    ue3::FVector scr{};
    if (snap.hasCamera) {
        constexpr float kUruToRad = 3.14159265358979323846f / 32768.0f;
        float p = static_cast<float>(snap.camRot.Pitch) * kUruToRad;
        float y = static_cast<float>(snap.camRot.Yaw)   * kUruToRad;
        float r = static_cast<float>(snap.camRot.Roll)  * kUruToRad;
        float sp = std::sin(p), cp = std::cos(p);
        float sy = std::sin(y), cy = std::cos(y);
        float srA = std::sin(r), crA = std::cos(r);

        float fwdX   = cp * cy,  fwdY   = cp * sy,  fwdZ   = sp;
        float rightX = srA * sp * cy - crA * sy;
        float rightY = srA * sp * sy + crA * cy;
        float rightZ = -srA * cp;
        float upX    = -(crA * sp * cy + srA * sy);
        float upY    = -(crA * sp * sy - srA * cy);
        float upZ    = crA * cp;

        float vx = world.X - snap.camLoc.X;
        float vy = world.Y - snap.camLoc.Y;
        float vz = world.Z - snap.camLoc.Z;

        float tz = vx * fwdX   + vy * fwdY   + vz * fwdZ;
        float tx = vx * rightX + vy * rightY + vz * rightZ;
        float ty = vx * upX    + vy * upY    + vz * upZ;

        float fovRad = std::clamp(snap.camFovDeg, 45.0f, 130.0f) * (3.14159265358979323846f / 180.0f);
        float tanHalfFov = std::tan(fovRad * 0.5f);
        float safeZ = (std::fabs(tz) < 1.0f) ? (tz >= 0.0f ? 1.0f : -1.0f) : tz;
        float halfW = clipX * 0.5f;
        float halfH = clipY * 0.5f;
        scr.X = halfW + (tx / (safeZ * tanHalfFov)) * halfW;
        scr.Y = halfH - (ty / (safeZ * tanHalfFov)) * halfW;
        scr.Z = tz;
    } else if (!ProjectWorld(origPE, canvas, world, scr)) {
        return {};
    }

    ScreenPoint out{};
    out.valid    = true;
    out.onScreen = scr.Z > 0.0f && scr.X >= 30.0f && scr.X <= clipX - 30.0f && scr.Y >= 30.0f && scr.Y <= clipY - 30.0f;
    out.x = scr.X;
    out.y = scr.Y;
    if (!out.onScreen) {
        float cx = clipX * 0.5f, cy = clipY * 0.5f;
        float dx = scr.X - cx, dy = scr.Y - cy;
        if (scr.Z <= 0.0f) { dx = -dx; dy = -dy; }
        float mag = std::sqrt(dx * dx + dy * dy);
        if (mag > 1.0f) { dx /= mag; dy /= mag; }
        out.x = std::clamp(cx + dx * (cx - 115.0f), 115.0f, clipX - 115.0f);
        out.y = std::clamp(cy + dy * (cy - 55.0f), 55.0f, clipY - 55.0f);
    }
    return out;
}

void HudMenu::RenderOnCanvas(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                             ue3::UObject* canvas, ue3::UObject* hudObj,
                             const CoopConfig& cfg, const HudSnapshot& snap,
                             NameplateOverlayData* outOverlay, HudUiOverlayData* outUi) {
    g_antiPauseFlag = m_antiPauseActive;
    if (outOverlay) outOverlay->visible = false;
    if (outUi)      *outUi = HudUiOverlayData{};
    if (!canvas || !origPE || !refl.IsReadablePtr(canvas, 0x100)) return;

    if (!m_loggedFirstRender) {
        m_loggedFirstRender = true;
        O2_LOG_INFO("HudMenu: pierwsze renderowanie HUD na Canvas=%p (HUD=%s)",
                    canvas, hudObj ? refl.GetFullName(hudObj).c_str() : "GameViewportClient");
    }

    float clipX = 1920.0f, clipY = 1080.0f;
    if (m_canvasClipXOff >= 0) refl.ReadAt(canvas, m_canvasClipXOff, clipX);
    if (m_canvasClipYOff >= 0) refl.ReadAt(canvas, m_canvasClipYOff, clipY);
    if (clipX < 320.0f) clipX = 1280.0f;
    if (clipY < 200.0f) clipY = 720.0f;
    m_screenW   = ui::Canvas::kScreenH * clipX / clipY;
    m_showEntry = snap.onGameMenu && snap.d3dOverlayActive;

    // A. Zawsze wypelniamy pelny stan nowoczesnego wydaniowego interfejsu DX11 (HudUiOverlayData)
    if (outUi) {
        outUi->visible        = true;
        outUi->isConnected    = snap.isConnected;
        outUi->steamReady     = snap.steamReady;
        outUi->steamInLobby   = snap.steamInLobby;
        outUi->voiceMode      = cfg.voiceMode;
        outUi->localSpeaking  = snap.localSpeaking;
        outUi->localMicLevel  = snap.localMicLevel;
        outUi->hasToast       = (m_toastTimer > 0.0f && !m_toastMsg.empty());
        outUi->toastMsg       = outUi->hasToast ? m_toastMsg : std::string();
        outUi->chatTyping     = m_chatTyping;
        outUi->chatBuf        = m_chatBuf;
        for (const auto& ce : m_chatLog) outUi->chatLines.push_back(ce.line);

        if (snap.isConnected) {
            outUi->statusKind    = 1;
            outUi->roleBadge     = snap.isSteamP2P
                ? (snap.isHost ? "STEAM HOST" : Tr("STEAM KLIENT", "STEAM CLIENT"))
                : (snap.isHost ? "HOST" : Tr("KLIENT", "CLIENT"));
            if (snap.rttMs >= 0)       outUi->roleBadge += " · " + std::to_string(snap.rttMs) + " ms";
            if (snap.lossPercent >= 3) outUi->roleBadge += Tr(" · straty ", " · loss ") + std::to_string(snap.lossPercent) + "%";
            outUi->statusPrimary = snap.partnerName;
        } else if (snap.steamInLobby) {
            outUi->statusKind    = 2;
            outUi->roleBadge     = "STEAM LOBBY";
            outUi->statusPrimary = snap.steamIsLobbyHost ? Tr("Oczekiwanie na kolege...", "Waiting for a friend...") : Tr("Laczenie z hostem...", "Connecting to the host...");
        } else if (snap.isRunning) {
            outUi->statusKind    = 3;
            outUi->roleBadge     = snap.isHost ? "HOST UDP" : Tr("LACZENIE", "CONNECTING");
            outUi->statusPrimary = snap.isHost
                ? ("Port :" + std::to_string(cfg.port) + Tr(" · oczekiwanie...", " · waiting..."))
                : (cfg.hostIp + ":" + std::to_string(cfg.port));
        } else {
            outUi->statusKind    = 0;
            outUi->roleBadge     = "CO-OP";
            outUi->statusPrimary = snap.steamReady ? Tr("Outlast 2 · Gotowy", "Outlast 2 · Ready") : "Outlast 2 · Offline";
        }

        outUi->menuOpen = m_menu.IsOpen();
        outUi->menu     = m_menu.IsOpen() ? m_menu.Picture() : m_entryPicture;
        outUi->cursorX  = m_mouseX / m_screenW;
        outUi->cursorY  = m_mouseY / ui::Canvas::kScreenH;
    }

    // B. Projekcja 3D partnera (zawsze wyliczana dla D3D11Overlay + ewentualnego fallbacku Canvas)
    bool  hasProj     = false;
    bool  onScreen    = false;
    float drawX       = 0.0f;
    float drawY       = 0.0f;
    float hpRatio     = 1.0f;
    char  distBuf[32]{};
    std::string tags;

    // B. Projekcja 3D partnera (tylko w aktywnej grze — bez wiszacej wizytowki na ekranie Menu Glownego!)
    if (snap.isConnected && snap.hasRemoteState && snap.hasLocalHero && !snap.checkpointName.empty()) {
        float headOffZ = 180.0f;
        if (snap.remoteState.moveFlags & net::MF_Crawling)       headOffZ = 70.0f;
        else if (snap.remoteState.moveFlags & net::MF_Crouching) headOffZ = 130.0f;
        ue3::FVector partnerHead{
            snap.remoteState.posX,
            snap.remoteState.posY,
            snap.remoteState.posZ + snap.remoteState.meshOriginOffsetZ + headOffZ
        };
        float distMeters = snap.localPos.Dist({ snap.remoteState.posX, snap.remoteState.posY, snap.remoteState.posZ }) / 100.0f;

        const ScreenPoint point = ProjectForHud(origPE, canvas, snap, partnerHead, clipX, clipY);
        hasProj = point.valid;

        if (hasProj) {
            std::snprintf(distBuf, sizeof(distBuf), "%.1fm", distMeters);
            if (snap.remoteState.camFlags & net::CF_NightVision) tags += " · NV";
            else if (snap.remoteState.camFlags & net::CF_Raised) tags += " · CAM";
            if (snap.remoteState.camFlags & net::CF_MicActive)   tags += " · MIC";
            if (snap.remoteState.moveFlags & net::MF_Swimming)   tags += Tr(" · PLYWA", " · SWIMMING");
            if (snap.remoteState.moveFlags & net::MF_Crawling)   tags += Tr(" · PELZA", " · CRAWLING");
            else if (snap.remoteState.moveFlags & net::MF_Crouching) tags += Tr(" · KUCA", " · CROUCHING");
            if (snap.remoteState.moveFlags & net::MF_Hiding)     tags += Tr(" · UKRYTY", " · HIDING");
            if (snap.remoteState.moveFlags & net::MF_Dead)       tags += Tr(" · MARTWY", " · DEAD");

            hpRatio = std::clamp(static_cast<float>(snap.remoteState.health) / 100.0f, 0.0f, 1.0f);
            onScreen = point.onScreen;
            drawX    = point.x;
            drawY    = point.y;

            if (outOverlay) {
                char subBuf[128]{};
                std::snprintf(subBuf, sizeof(subBuf), "%s  ·  BAT %u%%%s",
                              distBuf, snap.remoteState.batteryPercent, tags.c_str());
                outOverlay->visible       = true;
                outOverlay->onScreen      = onScreen;
                outOverlay->screenX       = drawX;
                outOverlay->screenY       = drawY;
                outOverlay->clipX         = clipX;
                outOverlay->clipY         = clipY;
                outOverlay->distMeters    = distMeters;
                outOverlay->playerName    = snap.partnerName;
                outOverlay->subLine       = subBuf;
                outOverlay->hpRatio       = hpRatio;
                outOverlay->isSpeaking    = snap.remoteSpeaking;
                outOverlay->speakLevel    = snap.remoteSpeakLevel;
                outOverlay->localSpeaking = snap.localSpeaking;
            }
        }
    }

    if (snap.isConnected && snap.hasLocalHero && !snap.checkpointName.empty()) {
        for (int i = 0; i < 2; ++i) {
            const WorldMarker& marker = snap.markers[i];
            if (marker.ttlSec <= 0.0f) continue;
            const ScreenPoint point = ProjectForHud(origPE, canvas, snap, marker.pos, clipX, clipY);
            if (!point.valid) continue;
            const std::string dist = std::to_string(static_cast<int>(std::lround(snap.localPos.Dist(marker.pos) / 100.0f))) + " m";
            const std::string label = (i == 0 ? snap.partnerName : std::string(Tr("Ty", "You"))) + "  ·  " + dist;
            if (outUi) {
                auto& ui    = outUi->markers[i];
                ui.visible  = true;
                ui.onScreen = point.onScreen;
                ui.screenX  = point.x;
                ui.screenY  = point.y;
                ui.clipX    = clipX;
                ui.clipY    = clipY;
                ui.label    = point.onScreen ? label : ">> " + label;
            }
            if (!snap.d3dOverlayActive) {
                DrawCanvasText(origPE, canvas, point.x - 40.0f, point.y - 8.0f, "[X] " + label, 255, 196, 84, 255, 0.95f);
            }
        }
    }

    // Jesli natywny wydaniowy DX11 Overlay jest aktywny, NIE rysujemy juz surowego HUD na UE3 Canvas!
    if (snap.d3dOverlayActive) {
        return;
    }

    // === AUTOMATYCZNY FALLBACK NA UE3 ENGINE.CANVAS (tylko przed pierwsza klatka DX11) ===
    if (m_canvasFontOff >= 0) {
        ue3::UObject* curFont = nullptr;
        refl.ReadAt(canvas, m_canvasFontOff, curFont);
        if (!curFont) {
            ue3::UObject* chosen = nullptr;
            if (hudObj && m_olHudSmallFontOff >= 0) refl.ReadAt(hudObj, m_olHudSmallFontOff, chosen);
            if (!chosen || !refl.IsReadablePtr(chosen, 0x60)) {
                auto* gObj = refl.GObjects();
                bool fallbackAlive = false;
                if (m_fallbackFont && gObj && gObj->Data && refl.IsReadablePtr(m_fallbackFont, 0x60)) {
                    int32_t fi = refl.GetObjectIndex(m_fallbackFont);
                    fallbackAlive = (fi >= 0 && fi < gObj->Count && gObj->Data[fi] == m_fallbackFont);
                }
                if (!fallbackAlive) {
                    m_fallbackFont = nullptr;
                    if (auto* clsFont = refl.FindClass("Class Engine.Font")) {
                        auto fonts = refl.FindInstancesOfClass(clsFont, true);
                        for (auto* f : fonts) {
                            std::string fn = refl.GetObjectName(f);
                            if (!m_fallbackFont) m_fallbackFont = f;
                            if (fn.find("SmallFont") != std::string::npos || fn.find("TinyFont") != std::string::npos) {
                                m_fallbackFont = f;
                                break;
                            }
                        }
                    }
                }
                chosen = m_fallbackFont;
            }
            if (chosen && refl.IsReadablePtr(chosen, 0x60)) refl.WriteAt(canvas, m_canvasFontOff, chosen);
        }
    }

    std::string statusTxt = snap.steamReady
        ? "OUTLAST 2 CO-OP [F1 Steam Lobby / Menu | T Chat]"
        : "OUTLAST 2 CO-OP [F1 Menu | T Chat]";
    uint8_t sr = 180, sg = 220, sb = 190;
    if (snap.isConnected) {
        std::string roleTag = snap.isSteamP2P
            ? (snap.isHost ? "[STEAM HOST] " : Tr("[STEAM KLIENT] ", "[STEAM CLIENT] "))
            : (snap.isHost ? "[HOST] " : Tr("[KLIENT] ", "[CLIENT] "));
        statusTxt = roleTag + snap.partnerName + " | [F1] Menu [F6] TP";
        sr = 110; sg = 255; sb = 140;
    } else if (snap.steamInLobby) {
        statusTxt = snap.steamIsLobbyHost ? Tr("[STEAM LOBBY] Oczekiwanie na kolege... [F1]", "[STEAM LOBBY] Waiting for a friend... [F1]") : Tr("[STEAM LOBBY] Laczenie... [F1]", "[STEAM LOBBY] Connecting... [F1]");
        sr = 125; sg = 220; sb = 255;
    } else if (snap.isRunning) {
        statusTxt = snap.isHost ? ("HOST UDP :" + std::to_string(cfg.port) + " [F1]") : (Tr("Laczenie... [F1]", "Connecting... [F1]"));
        sr = 255; sg = 215; sb = 95;
    }
    DrawCanvasRect(origPE, canvas, 16.0f, 14.0f, 520.0f, 26.0f, 10, 14, 12, 165);
    DrawCanvasText(origPE, canvas, 24.0f, 18.0f, statusTxt, sr, sg, sb, 235, 1.0f);

    if (m_toastTimer > 0.0f && !m_toastMsg.empty()) {
        DrawCanvasRect(origPE, canvas, 16.0f, 46.0f, 520.0f, 24.0f, 20, 45, 28, 195);
        DrawCanvasText(origPE, canvas, 24.0f, 50.0f, m_toastMsg, 190, 255, 200, 255, 1.0f);
    }

    if (hasProj) {
        char label[128]{};
        std::snprintf(label, sizeof(label), "%s (%s) BAT:%u%%%s",
                      snap.partnerName.c_str(), distBuf, snap.remoteState.batteryPercent, tags.c_str());
        if (onScreen) {
            float bx = drawX - 90.0f, by = drawY - 34.0f;
            DrawCanvasRect(origPE, canvas, bx - 4.0f, by - 2.0f, 228.0f, 30.0f, 8, 12, 10, 165);
            DrawCanvasText(origPE, canvas, bx, by, label, 130, 255, 165, 255, 0.95f);
            DrawCanvasRect(origPE, canvas, bx, by + 20.0f, 120.0f, 5.0f, 50, 20, 20, 200);
            DrawCanvasRect(origPE, canvas, bx, by + 20.0f, 120.0f * hpRatio, 5.0f, 80, 235, 110, 235);
        } else {
            std::string arrow = ">> " + snap.partnerName + " (" + distBuf + ")";
            DrawCanvasRect(origPE, canvas, drawX - 86.0f, drawY - 12.0f, 175.0f, 24.0f, 15, 28, 18, 185);
            DrawCanvasText(origPE, canvas, drawX - 80.0f, drawY - 8.0f, arrow, 255, 225, 110, 255, 0.95f);
        }
    }
}

ue3::UObject* HudMenu::GetHudCanvas(ue3::Reflection& refl, ue3::UObject* hudObj) const {
    if (!hudObj || m_hudCanvasOff < 0) return nullptr;
    ue3::UObject* canvas = nullptr;
    if (refl.ReadAt(hudObj, m_hudCanvasOff, canvas) && canvas && refl.IsReadablePtr(canvas, 0x80)) {
        return canvas;
    }
    return nullptr;
}

bool HudMenu::ProjectPointOnCanvas(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* canvas,
                                   const ue3::FVector& worldPos, ue3::FVector& outScreen,
                                   float& outClipX, float& outClipY) {
    if (!canvas || !origPE) return false;
    outClipX = 1920.0f;
    outClipY = 1080.0f;
    if (m_canvasClipXOff >= 0) {
        float cx = 0.0f;
        if (refl.ReadAt(canvas, m_canvasClipXOff, cx) && cx >= 320.0f && cx <= 8192.0f) outClipX = cx;
    }
    if (m_canvasClipYOff >= 0) {
        float cy = 0.0f;
        if (refl.ReadAt(canvas, m_canvasClipYOff, cy) && cy >= 240.0f && cy <= 4320.0f) outClipY = cy;
    }
    return ProjectWorld(origPE, canvas, worldPos, outScreen);
}

} // namespace o2coop
