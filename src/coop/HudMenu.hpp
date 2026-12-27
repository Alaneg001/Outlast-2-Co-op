#pragma once
#include "../ue3/UE3Reflection.hpp"
#include "Config.hpp"
#include "CoopMenu.hpp"
#include "D3D11Overlay.hpp"
#include "HudModel.hpp"

#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace o2coop {

// Natywny interfejs HUD renderowany na UE3 Engine.Canvas + przekazanie pozycji 3D do D3D11Overlay:
// - Gdy D3D11Overlay jest aktywny, wizytowke nad graczem (Awatar Steam po lewej + czcionka Georgia Bold)
//   rysuje natywny DX11 overlay; Canvas pozostaje jako automatyczny fallback + menu F1 + czat T.
class HudMenu {
public:
    void ResolveSymbols(ue3::Reflection& refl);
    void InstallAntiPauseHook();
    void RemoveAntiPauseHook();
    void SetAntiPauseActive(bool active) { m_antiPauseActive = active; }
    void AddChatLine(const std::string& sender, const std::string& text);
    void ShowToast(const std::string& msg, float durationSec = 4.0f);

    bool IsMenuOpen() const     { return m_menu.IsOpen(); }
    bool IsChatTyping() const   { return m_chatTyping; }
    bool IsInputBlocked() const { return m_chatTyping || (m_menu.IsOpen() && m_menu.IsEditing()); }

    // Obsluga wejscia klawiatury (wywolywane co klatke na Game Threadzie)
    void PollInput(CoopConfig& cfg, const HudMenuCallbacks& cb,
                   const std::function<HudSnapshot()>& snapshot, float deltaTime);

    // Rysowanie na Engine.Canvas (fallback) + wypelnienie NameplateOverlayData i HudUiOverlayData dla D3D11Overlay
    void RenderOnCanvas(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                        ue3::UObject* canvas, ue3::UObject* hudObj,
                        const CoopConfig& cfg, const HudSnapshot& snap,
                        NameplateOverlayData* outOverlay = nullptr,
                        HudUiOverlayData* outUi = nullptr);

    void RenderOnHud(ue3::Reflection& refl, ue3::ProcessEventFn origPE,
                     ue3::UObject* hudObj, const CoopConfig& cfg, const HudSnapshot& snap,
                     NameplateOverlayData* outOverlay = nullptr,
                     HudUiOverlayData* outUi = nullptr);

    ue3::UObject* GetHudCanvas(ue3::Reflection& refl, ue3::UObject* hudObj) const;
    bool ProjectPointOnCanvas(ue3::Reflection& refl, ue3::ProcessEventFn origPE, ue3::UObject* canvas,
                              const ue3::FVector& worldPos, ue3::FVector& outScreen,
                              float& outClipX, float& outClipY);

private:
    void DrawCanvasRect(ue3::ProcessEventFn origPE, ue3::UObject* canvas,
                        float x, float y, float w, float h, uint8_t r, uint8_t g, uint8_t b, uint8_t a);
    void DrawCanvasText(ue3::ProcessEventFn origPE, ue3::UObject* canvas,
                        float x, float y, const std::string& text,
                        uint8_t r, uint8_t g, uint8_t b, uint8_t a, float scale = 1.0f);
    bool ProjectWorld(ue3::ProcessEventFn origPE, ue3::UObject* canvas,
                      const ue3::FVector& worldPos, ue3::FVector& outScreen);

    void OpenMenu(const HudSnapshot& snap);
    void TrackMouse(MenuInput& in, float screenW);
    void ReleaseMouse();
    bool UpdateEntry(bool click); // true = klikniety

    enum class TextFilter { Any, Digits, Ip };
    enum class TextResult { Editing, Accept, Cancel };
    void       BeginTextInput();
    void       EndTextInput();
    TextResult EditText(std::string& target, size_t maxBytes, TextFilter filter);
    void       HandleTextEditInput(std::string& target, size_t maxBytes, TextFilter filter);

    // Rzut punktu swiata na ekran. Punkt poza kadrem trafia na jego krawedz (onScreen = false).
    struct ScreenPoint {
        bool  valid    = false;
        bool  onScreen = false;
        float x = 0.0f, y = 0.0f;
    };
    ScreenPoint ProjectForHud(ue3::ProcessEventFn origPE, ue3::UObject* canvas, const HudSnapshot& snap,
                              const ue3::FVector& world, float clipX, float clipY);

    struct ChatEntry {
        std::string line;
        float       ttlSec = 8.0f;
    };

    // Rozwiazane pola i funkcje HUD / Canvas
    ue3::UObject* m_fnSetPos         = nullptr;
    ue3::UObject* m_fnSetDrawColor   = nullptr;
    ue3::UObject* m_fnDrawText       = nullptr;
    ue3::UObject* m_fnDrawRect       = nullptr;
    ue3::UObject* m_fnProject        = nullptr;

    int m_hudCanvasOff      = -1;
    int m_olHudSmallFontOff = -1;
    int m_canvasFontOff     = -1;
    int m_canvasDefTexOff   = -1;
    int m_canvasClipXOff    = -1;
    int m_canvasClipYOff    = -1;

    ue3::UObject* m_fallbackFont = nullptr;

    int m_setPosXOff = -1, m_setPosYOff = -1, m_setPosSize = 0;
    int m_setColROff = -1, m_setColGOff = -1, m_setColBOff = -1, m_setColAOff = -1, m_setColSize = 0;
    int m_dtTextOff = -1, m_dtXScaleOff = -1, m_dtYScaleOff = -1, m_dtSize = 0;
    int m_drWOff = -1, m_drHOff = -1, m_drTexOff = -1, m_drSize = 0;
    int m_projLocOff = -1, m_projRetOff = -1, m_projSize = 0;

    void* m_gameHwnd          = nullptr;
    void* m_origWndProc       = nullptr;
    bool  m_antiPauseActive   = false;
    bool  m_loggedFirstRender = false;

    CoopMenu    m_menu;
    bool        m_chatTyping         = false;
    std::string m_chatBuf;
    std::string m_toastMsg;
    float       m_toastTimer         = 0.0f;

    std::deque<ChatEntry> m_chatLog;
    bool     m_prevKey[256]{};
    int      m_repeatKey = 0;
    uint64_t m_repeatAt  = 0;

    // Obraz gry w jednostkach ui::Canvas ma wysokosc 1080, szerokosc zalezy od proporcji ekranu
    float m_screenW      = 1920.0f;
    float m_mouseX       = 0.0f, m_mouseY = 0.0f;
    bool  m_mouseTracked = false;
    int   m_mouseHomeX = 0, m_mouseHomeY = 0; // tu odstawiamy kursor systemowy
    int   m_mouseBackX = 0, m_mouseBackY = 0; // tu stal przed otwarciem menu
    int   m_mouseLastX = 0, m_mouseLastY = 0, m_mouseBiasX = 0, m_mouseBiasY = 0, m_mouseRepeat = 0;
    bool  m_showEntry    = false;
    bool  m_entryHover   = false;
    std::shared_ptr<const ui::Canvas> m_entryPicture;

    bool  m_autoMenuChecked   = false;
    float m_autoMenuTimer     = -1.0f;
};

} // namespace o2coop
