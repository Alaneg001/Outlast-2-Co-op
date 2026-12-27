#pragma once
#include "../common/Detour64.hpp"
#include "CollarPose.hpp"
#include "MenuCanvas.hpp"

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace o2coop {

struct NameplateOverlayData {
    bool        visible         = false;
    bool        onScreen        = false;
    float       screenX         = 0.0f;
    float       screenY         = 0.0f;
    float       clipX           = 1920.0f;
    float       clipY           = 1080.0f;
    float       distMeters      = 0.0f;
    std::string playerName;
    std::string subLine;        // np. "2.4m · BAT 98% · NV"
    float       hpRatio         = 1.0f;
    bool        isSpeaking      = false;
    float       speakLevel      = 0.0f; // 0.0 .. 1.0
    bool        localSpeaking   = false;
};

struct Head3DOverlayData {
    CollarPose collar{};
    float   pitch            = 0.0f;  // radians, positive looks up
    bool    visible          = false;
    uint64_t generation = 0;
    float headScale = 1.0f;   // UE3 body variant (Blake / Blake12).
    float modelSize = 1.06f;  // Custom mesh only. The neck base and light probe stay on the body.
    bool    localNightVision = false;
    bool    localCamRaised   = false;
};

// Miejsce zaznaczone klawiszem ping, juz zrzutowane na ekran
struct WorldMarkerUi {
    float       screenX  = 0.0f;
    float       screenY  = 0.0f;
    float       clipX    = 1920.0f;
    float       clipY    = 1080.0f;
    bool        visible  = false;
    bool        onScreen = false;
    std::string label;            // np. "Blake · 12 m"
};

struct HudUiOverlayData {
    bool        visible          = false;

    // Gorny lewy pasek statusu
    uint8_t     statusKind       = 0; // 0=idle/ready, 1=connected, 2=steam lobby, 3=udp connecting
    std::string roleBadge;            // "CO-OP", "STEAM HOST", "STEAM CLIENT", "HOST", "CLIENT"
    std::string statusPrimary;        // Nick partnera lub komunikat oczekiwania
    bool        isConnected      = false;
    bool        steamReady       = false;
    bool        steamInLobby     = false;
    int         voiceMode        = 0; // 0=PTT [V], 1=Open Mic, 2=Muted
    bool        localSpeaking    = false;
    float       localMicLevel    = 0.0f;

    // [0] = zaznaczenie partnera, [1] = wlasne
    WorldMarkerUi markers[2];

    // Toast
    bool        hasToast         = false;
    std::string toastMsg;

    // Czat (lewy dolny rog)
    std::vector<std::string> chatLines;
    bool        chatTyping       = false;
    std::string chatBuf;

    // Menu Co-op albo (gdy zamkniete) przycisk Co-op nad menu gry. Kursor jako ulamek ekranu.
    bool        menuOpen         = false;
    float       cursorX          = 0.5f;
    float       cursorY          = 0.5f;
    std::shared_ptr<const ui::Canvas> menu;
};

// Natywna nakladka DirectX 11 (hook IDXGISwapChain::Present/ResizeBuffers + DeviceContext SceneDepth):
// 1. Renderuje wysokiej jakosci, teksturowany model 3D glowy mezczyzny (Diffuse + Normal Map) na kosci Hero_Head
//    z prawdziwym testem glebi SceneDepth Outlast 2 (zaslanianie przez sciany/drzwi/cialo) oraz trybem Noktowizora IR!
// 2. Renderuje wizytowke 2x Retina nad partnerem z awatarem Steam po lewej i nienaruszona ostroscia.
// 3. Renderuje pelny, wydaniowy interfejs HUD Co-op (pasek statusu, live MIC 3D, toasty, czat, menu Co-op).
class D3D11Overlay {
    friend struct HeadTest;
public:
    D3D11Overlay() = default;
    ~D3D11Overlay();

    D3D11Overlay(const D3D11Overlay&) = delete;
    D3D11Overlay& operator=(const D3D11Overlay&) = delete;

    bool Initialize();
    void Shutdown();
    bool IsActive() const { return m_renderedOnce.load(std::memory_order_acquire); }
    bool Has3DHeadMesh() const {
        return m_renderedOnce.load(std::memory_order_acquire) && m_headReady.load(std::memory_order_acquire);
    }

    void SetPartnerAvatarRGBA(uint64_t steamId, const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h);
    void ClearPartnerAvatar();
    void UpdateNameplate(const NameplateOverlayData& data);
    void SetGameHudLayers(bool menu, bool subtitles);
    void UpdateHead(const Head3DOverlayData& data);
    void UpdateHudUi(const HudUiOverlayData& data);

private:
    using PresentFn       = long(__stdcall*)(void* pSwapChain, unsigned int SyncInterval, unsigned int Flags);
    using ResizeBuffersFn = long(__stdcall*)(void* pSwapChain, unsigned int BufferCount, unsigned int Width,
                                             unsigned int Height, int NewFormat, unsigned int SwapChainFlags);
    using DrawFn = void(__stdcall*)(void*, unsigned, unsigned);
    static void __stdcall HookedDraw(void*, unsigned, unsigned);
    static void __stdcall HookedDrawAlt(void*, unsigned, unsigned);
    using DrawIndexedFn          = void(__stdcall*)(void* pCtx, unsigned int IndexCount, unsigned int StartIndexLocation, int BaseVertexLocation);
    using DrawIndexedInstancedFn = void(__stdcall*)(void* pCtx, unsigned int IndexCountPerInstance, unsigned int InstanceCount,
                                                    unsigned int StartIndexLocation, int BaseVertexLocation, unsigned int StartInstanceLocation);
    using ClearDSVFn             = void(__stdcall*)(void* pCtx, void* pDSV, unsigned int ClearFlags, float Depth, uint8_t Stencil);

    static long __stdcall HookedPresent(void* pSwapChain, unsigned int SyncInterval, unsigned int Flags);
    static long __stdcall HookedResizeBuffers(void* pSwapChain, unsigned int BufferCount, unsigned int Width,
                                              unsigned int Height, int NewFormat, unsigned int SwapChainFlags);
    static void __stdcall HookedDrawIndexed(void* pCtx, unsigned int IndexCount, unsigned int StartIndexLocation, int BaseVertexLocation);
    static void __stdcall HookedDrawIndexedAlt(void* pCtx, unsigned int IndexCount, unsigned int StartIndexLocation, int BaseVertexLocation);
    static void __stdcall HookedDrawIndexedInstanced(void* pCtx, unsigned int IndexCountPerInstance, unsigned int InstanceCount,
                                                     unsigned int StartIndexLocation, int BaseVertexLocation, unsigned int StartInstanceLocation);
    static void __stdcall HookedDrawIndexedInstancedAlt(void*, unsigned, unsigned, unsigned, int, unsigned);
    static void __stdcall HookedClearDepthStencilView(void* pCtx, void* pDSV, unsigned int ClearFlags, float Depth, uint8_t Stencil);

    void RefreshDrawHooks();
    void ResetHeadFrame();
    void InstallContextDepthHooks(void* pCtx);
    void RemoveContextDepthHooks();

    bool EnsureResources(void* pSwapChain);
    bool Ensure3DHeadResources();
    void ReleaseRenderTarget();
    void ReleaseDepthTracking();
    void ReleaseAllD3D();

    void CaptureSceneDepthSnapshot(void* pCtx, void* pTex2D);
    bool EnsureSceneDepthCopy(void* pTex2D, uint32_t w, uint32_t h, int fmt);
    bool EnsureSceneColorCopy(void* srcBackBuf, uint32_t w, uint32_t h, int fmt);
    bool EnsureLightProbeResources();
    void* UpdateLightProbe(void* sceneColorSrv, bool useHistory);
    bool Render3DHead(const Head3DOverlayData& h, void* pSwapChain, bool protectText = false);

    // 2D UI layers (buforowane tekstury RGBA - przebudowywane tylko przy zmianie stanu!)
    void RebuildCardBitmapIfNeeded(const NameplateOverlayData& d);
    void RebuildTopBarIfNeeded(const HudUiOverlayData& ui);
    void RebuildChatIfNeeded(const HudUiOverlayData& ui);
    void RebuildMarkerIfNeeded(int index, const WorldMarkerUi& marker);
    bool PrepareMenu(const HudUiOverlayData& ui);
    void UploadDynamicTexture(void* texPtr, const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h, bool& dirtyFlag);
    void DrawTexturedQuad(void* srvPtr, float x0, float y0, float x1, float y1, float uMax, float vMax);

    void RenderAllOnSwapChain(void* pSwapChain, bool beforeHud = false);
    void BeforeGameDraw(void* context);
    void MaybeDumpBackBufferBmp(void* pSwapChain);

    void**          m_vtable            = nullptr;
    PresentFn       m_origPresent       = nullptr;
    ResizeBuffersFn m_origResizeBuffers = nullptr;

    Detour64 m_clearHook, m_clearHookAlt;
    void* m_clearTarget = nullptr;
    ClearDSVFn m_origClearAlt = nullptr;
    static void __stdcall HookedClearAlt(void*, void*, unsigned, float, uint8_t);
    void BeforeDepthClear(void*, void*, unsigned);
    void*                   m_drawIdxTarget1         = nullptr;
    void*                   m_drawIdxTarget2         = nullptr;
    DrawIndexedFn           m_origDrawIndexed        = nullptr;
    DrawIndexedFn           m_origDrawIndexedAlt     = nullptr;
    DrawIndexedInstancedFn  m_origDrawIdxInst        = nullptr;
    DrawIndexedInstancedFn  m_origDrawIdxInstAlt = nullptr;
    void* m_instTarget = nullptr;
    ClearDSVFn              m_origClearDSV           = nullptr;
    Detour64 m_drawHook, m_drawHookAlt;
    void* m_drawTarget = nullptr;
    DrawFn m_origDraw = nullptr, m_origDrawAlt = nullptr;
    Detour64                m_detourDrawIndexed;
    Detour64                m_detourDrawIndexedAlt;
    Detour64                m_detourDrawIdxInst;
    Detour64                m_detourDrawIdxInstAlt;
    std::atomic<bool>       m_ctxHooked{ false };
    std::atomic<bool>       m_inOwnRender{ false };

    bool InspectDrawCallForHead(void* ctx, unsigned count, unsigned first, int base);
    // Owned by the immediate context thread. Never retain a pointer into UE3's buffers.
    void* m_poseCB = nullptr;
    void* m_viewCB = nullptr;
    void* m_cardVs = nullptr;
    uint64_t m_headEpoch = 0;
    uint64_t m_captureEpoch = 0;
    CollarPose m_capturedCollar{};
    float m_passScore = 0;
    float m_viewRect[4]{}; // depth texels: left, top, width, height
    uint64_t m_drawnHeads = 0;
    uint64_t m_missingHeads = 0;
    uint64_t m_rejectedPasses = 0;
    bool m_probeCbEnabled = false;
    bool m_gpuHeadCapturedThisFrame = false;
    bool m_worldSubmitted = false;
    bool m_menuInFrame = false;
    std::atomic<bool> m_waitingForHud{false};
    uint64_t m_preHudFrames = 0;
    bool m_gameMenu = false, m_subtitles = false; // m_dataMutex
    std::recursive_mutex m_renderMutex;

    std::atomic<bool> m_hooked{ false };
    std::atomic<bool> m_shuttingDown{ false };
    std::atomic<bool> m_renderedOnce{ false };
    std::atomic<bool> m_headReady{ false };

    // Zasoby D3D11 (uzywane wylacznie z watku Present!)
    void*    m_swapChain       = nullptr;
    void*    m_device          = nullptr;
    void*    m_context         = nullptr;
    void*    m_rtv             = nullptr;
    void*    m_vs              = nullptr;
    void*    m_ps              = nullptr;
    void*    m_inputLayout     = nullptr;
    void*    m_sampler         = nullptr;
    void*    m_blendState      = nullptr;
    void*    m_rasterState     = nullptr;
    void*    m_depthState      = nullptr;
    void*    m_vertexBuffer    = nullptr;
    uint32_t m_rtWidth         = 0;
    uint32_t m_rtHeight        = 0;

    // Zasoby 3D Head + lokalny self-depth + przechwycony SceneDepth gry
    void*    m_headVs          = nullptr;
    void*    m_headPs          = nullptr;
    void*    m_headIL          = nullptr;
    void*    m_headVb          = nullptr;
    void*    m_headIb          = nullptr;
    void*    m_headCb          = nullptr;
    void*    m_headDiffTex     = nullptr;
    void*    m_headDiffSrv     = nullptr;
    void*    m_headNormTex     = nullptr;
    void*    m_headNormSrv     = nullptr;
    void*    m_headSampler     = nullptr;
    void*    m_headRaster      = nullptr;
    void*    m_headRasterNoCull = nullptr;
    void*    m_headDepthState  = nullptr;
    void*    m_lensBlend       = nullptr;
    void*    m_lensDepth       = nullptr;
    uint32_t m_lensIndexCount  = 0;
    void*    m_headBlendOpaque = nullptr;
    void*    m_headDepthTex    = nullptr;
    void*    m_headDsv         = nullptr;
    uint32_t m_headOpaqueIndexCount = 0;
    uint32_t m_headDetailIndexCount  = 0;

    void*      m_gameDepthTex = nullptr;
    void*      m_sceneDepthCopyTex    = nullptr;
    void*      m_sceneDepthCopySrv    = nullptr;
    uint32_t   m_sceneDepthCopyW      = 0;
    uint32_t   m_sceneDepthCopyH      = 0;
    int        m_sceneDepthCopyFmt    = 0;
    void*      m_sceneColorCopyTex    = nullptr;
    void*      m_sceneColorCopySrv    = nullptr;
    uint32_t   m_sceneColorCopyW      = 0;
    uint32_t   m_sceneColorCopyH      = 0;
    int        m_sceneColorCopyFmt    = 0;
    // Two 1x1 GPU targets. Each frame samples the previous exposure.
    void*      m_lightProbeRtv[2]{};
    void*      m_lightProbeSrv[2]{};
    void*      m_lightProbePs = nullptr;
    uint32_t   m_lightProbeWriteIdx = 0;
    uint64_t   m_lightEpoch = 0;
    float      m_nightVisionMix = 0.f;
    uint64_t   m_lastLightTickMs = 0;
    bool       m_hasDepthSnapshot = false;

    // 1. Wizytowka 2x Retina (560x84 RGBA -> wyswietlana na polowie wymiaru dla zyletowej ostrosci!)
    static constexpr uint32_t kCardW = 560;
    static constexpr uint32_t kCardH = 84;
    void*                m_cardTexture = nullptr;
    void*                m_cardSrv     = nullptr;
    std::vector<uint8_t> m_cardRgba;
    std::string          m_lastCardSig;
    uint32_t             m_drawnCardW  = 320;
    bool                 m_cardDirty   = false;

    // 2. Gorny lewy pasek statusu + live MIC + Toast (1120x168 @ 2x Retina -> 560x84 logiczne)
    static constexpr uint32_t kTopW = 1120;
    static constexpr uint32_t kTopH = 168;
    void*                m_topTex      = nullptr;
    void*                m_topSrv      = nullptr;
    std::vector<uint8_t> m_topRgba;
    std::string          m_lastTopSig;
    uint32_t             m_drawnTopW   = 760;
    uint32_t             m_drawnTopH   = 80;
    bool                 m_topDirty    = false;

    // 3. Czat (560x260)
    static constexpr uint32_t kChatW = 560;
    static constexpr uint32_t kChatH = 260;
    void*                m_chatTex     = nullptr;
    void*                m_chatSrv     = nullptr;
    std::vector<uint8_t> m_chatRgba;
    std::string          m_lastChatSig;
    uint32_t             m_drawnChatH  = 0;
    bool                 m_chatDirty   = false;

    // Znaczniki miejsc (2x Retina, 480x96 -> 240x48 logiczne)
    static constexpr uint32_t kMarkerW = 480;
    static constexpr uint32_t kMarkerH = 96;
    struct MarkerLayer {
        void*                tex = nullptr;
        void*                srv = nullptr;
        std::vector<uint8_t> rgba;
        std::string          lastSig;
        bool                 dirty = false;
    };
    MarkerLayer          m_markers[2];

    // 4. Menu Co-op. Tekstura ma tyle pikseli, ile menu zajmuje na ekranie, wiec napisy sa ostre.
    ui::Raster           m_menuRaster;
    std::shared_ptr<const ui::Canvas> m_menuDrawn;
    void*                m_menuTex     = nullptr;
    void*                m_menuSrv     = nullptr;
    std::vector<uint8_t> m_menuRgba;
    uint32_t             m_menuW       = 0;
    uint32_t             m_menuH       = 0;
    uint32_t             m_menuScreenH = 0;
    bool                 m_menuDirty   = false;
    static constexpr uint32_t kCursorSize = 48;
    void*                m_cursorTex   = nullptr;
    void*                m_cursorSrv   = nullptr;
    void*                m_dimTex      = nullptr;
    void*                m_dimSrv      = nullptr;

    // Opcjonalny zrzut klatki BackBuffer do testow wizualnych (O2COOP_DUMP_BMP / O2COOP_DUMP_MENU_BMP)
    std::string          m_dumpBmpPath;
    std::string          m_dumpMenuBmpPath;
    uint32_t             m_dumpTargetFrame  = 25;
    uint32_t             m_dumpFrameCounter = 0;
    uint32_t             m_dumpHeadFrames   = 0;
    uint32_t             m_dumpMenuFrames   = 0;
    bool                 m_dumpDone         = false;
    bool                 m_dumpMenuDone     = false;

    std::mutex            m_dataMutex;
    NameplateOverlayData  m_data{};
    Head3DOverlayData     m_headData{};
    uint64_t              m_presentSeq = 0;
    HudUiOverlayData      m_hudUi{};
    uint64_t             m_avatarSteamId = 0;
    uint32_t             m_avatarW       = 0;
    uint32_t             m_avatarH       = 0;
    uint32_t             m_avatarGen     = 0;
    std::vector<uint8_t> m_avatarRgba;
};

} // namespace o2coop
