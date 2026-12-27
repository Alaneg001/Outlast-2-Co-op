#include "D3D11Overlay.hpp"
#include "TextEntry.hpp"
#include "HeadAssetData.hpp"
#include "../common/Logger.hpp"
#include "Lang.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <type_traits>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace o2coop {

namespace {

D3D11Overlay* g_overlayInstance = nullptr;

using FnD3DCompile = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*,
                                      ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);

// Minimalne definicje ABI GDI+ i OLE32 do dekodowania wbudowanych tekstur PNG (zero dodatkowych bibliotek/naglowkow)
struct GpStartupInput {
    uint32_t GdiplusVersion;
    void*    DebugEventCallback;
    int32_t  SuppressBackgroundThread;
    int32_t  SuppressExternalCodecs;
};
struct GpRect { int32_t X, Y, Width, Height; };
struct GpBitmapData {
    uint32_t  Width;
    uint32_t  Height;
    int32_t   Stride;
    int32_t   PixelFormat;
    void*     Scan0;
    uintptr_t Reserved;
};

using FnCreateStreamOnHGlobal    = HRESULT(WINAPI*)(HGLOBAL, BOOL, void**);
using FnGdiplusStartup           = int32_t(WINAPI*)(uintptr_t*, const GpStartupInput*, void*);
using FnGdiplusShutdown          = void(WINAPI*)(uintptr_t);
using FnGdipCreateBitmapFromStm  = int32_t(WINAPI*)(void*, void**);
using FnGdipGetImageDim          = int32_t(WINAPI*)(void*, uint32_t*);
using FnGdipBitmapLockBits       = int32_t(WINAPI*)(void*, const GpRect*, uint32_t, int32_t, GpBitmapData*);
using FnGdipBitmapUnlockBits     = int32_t(WINAPI*)(void*, GpBitmapData*);
using FnGdipDisposeImage         = int32_t(WINAPI*)(void*);

bool DecodeImageMemoryToRGBA(const uint8_t* data, size_t size,
                            std::vector<uint8_t>& outRgba, uint32_t& outW, uint32_t& outH) {
    if (!data || size == 0) return false;
    HMODULE hOle = GetModuleHandleA("ole32.dll");
    if (!hOle) hOle = LoadLibraryA("ole32.dll");
    HMODULE hGdip = GetModuleHandleA("gdiplus.dll");
    if (!hGdip) hGdip = LoadLibraryA("gdiplus.dll");
    if (!hOle || !hGdip) return false;

    auto fnCreateStream = reinterpret_cast<FnCreateStreamOnHGlobal>(GetProcAddress(hOle, "CreateStreamOnHGlobal"));
    auto fnStartup      = reinterpret_cast<FnGdiplusStartup>(GetProcAddress(hGdip, "GdiplusStartup"));
    auto fnShutdown     = reinterpret_cast<FnGdiplusShutdown>(GetProcAddress(hGdip, "GdiplusShutdown"));
    auto fnFromStream   = reinterpret_cast<FnGdipCreateBitmapFromStm>(GetProcAddress(hGdip, "GdipCreateBitmapFromStream"));
    auto fnGetW         = reinterpret_cast<FnGdipGetImageDim>(GetProcAddress(hGdip, "GdipGetImageWidth"));
    auto fnGetH         = reinterpret_cast<FnGdipGetImageDim>(GetProcAddress(hGdip, "GdipGetImageHeight"));
    auto fnLock         = reinterpret_cast<FnGdipBitmapLockBits>(GetProcAddress(hGdip, "GdipBitmapLockBits"));
    auto fnUnlock       = reinterpret_cast<FnGdipBitmapUnlockBits>(GetProcAddress(hGdip, "GdipBitmapUnlockBits"));
    auto fnDispose      = reinterpret_cast<FnGdipDisposeImage>(GetProcAddress(hGdip, "GdipDisposeImage"));
    if (!fnCreateStream || !fnStartup || !fnShutdown || !fnFromStream || !fnGetW || !fnGetH || !fnLock || !fnUnlock || !fnDispose) {
        return false;
    }

    uintptr_t token = 0;
    GpStartupInput in{ 1, nullptr, 0, 0 };
    if (fnStartup(&token, &in, nullptr) != 0) return false;

    bool ok = false;
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, size);
    if (hMem) {
        void* pMem = GlobalLock(hMem);
        if (pMem) {
            std::memcpy(pMem, data, size);
            GlobalUnlock(hMem);
            void* pStream = nullptr;
            if (SUCCEEDED(fnCreateStream(hMem, TRUE, &pStream)) && pStream) {
                void* gpBmp = nullptr;
                if (fnFromStream(pStream, &gpBmp) == 0 && gpBmp) {
                    uint32_t w = 0, h = 0;
                    fnGetW(gpBmp, &w);
                    fnGetH(gpBmp, &h);
                    if (w > 0 && h > 0 && w <= 4096 && h <= 4096) {
                        GpRect rc{ 0, 0, static_cast<int32_t>(w), static_cast<int32_t>(h) };
                        GpBitmapData bd{};
                        constexpr int32_t kPixelFormat32bppARGB = 0x0026200A;
                        if (fnLock(gpBmp, &rc, 1 /*Read*/, kPixelFormat32bppARGB, &bd) == 0 && bd.Scan0) {
                            outW = w;
                            outH = h;
                            outRgba.resize(static_cast<size_t>(w) * h * 4);
                            const uint8_t* srcBase = static_cast<const uint8_t*>(bd.Scan0);
                            for (uint32_t y = 0; y < h; ++y) {
                                const uint8_t* row = srcBase + static_cast<intptr_t>(y) * bd.Stride;
                                uint8_t* dst = outRgba.data() + static_cast<size_t>(y) * w * 4;
                                for (uint32_t x = 0; x < w; ++x) {
                                    dst[x * 4 + 0] = row[x * 4 + 2]; // R
                                    dst[x * 4 + 1] = row[x * 4 + 1]; // G
                                    dst[x * 4 + 2] = row[x * 4 + 0]; // B
                                    dst[x * 4 + 3] = row[x * 4 + 3]; // A
                                }
                            }
                            fnUnlock(gpBmp, &bd);
                            ok = true;
                        }
                    }
                    fnDispose(gpBmp);
                }
                static_cast<IUnknown*>(pStream)->Release();
            } else {
                GlobalFree(hMem);
            }
        } else {
            GlobalFree(hMem);
        }
    }

    fnShutdown(token);
    return ok;
}

struct QuadVertex {
    float x, y;
    float u, v;
};

// BLK7, generated by tools/export_bound_v6.py. RGB is sRGB, A is a material ID.
struct HeadVertex {
    float position[3];
    int16_t normalAndSign[4];
    int8_t tangent[4]; // xyz tangent, w Hero_Neck influence
    uint16_t uvHalf[2];
    uint8_t colorAndMaterial[4];
};
static_assert(sizeof(HeadVertex) == 32);

struct HeadCB {
    float params[4];      // body scale, night vision mix, camera raised, head size
    float screen[4];      // inverse output size, source depth texture size
    float rect[4];        // viewport in the depth texture
    float lighting[4];    // temporal response, protect composited subtitles, head pitch in radians
    CollarPose collar;
};
static_assert(sizeof(HeadCB) == 112);

const char* kOverlayShaderSrc = R"(
struct VS_IN  { float2 pos : POSITION; float2 uv : TEXCOORD0; };
struct PS_IN  { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
Texture2D    gTex  : register(t0);
SamplerState gSamp : register(s0);

PS_IN VSMain(VS_IN i) {
    PS_IN o;
    o.pos = float4(i.pos, 0.0f, 1.0f);
    o.uv  = i.uv;
    return o;
}

float4 PSMain(PS_IN i) : SV_Target {
    return gTex.Sample(gSamp, i.uv);
}
)";

const char* kHeadShaderSrc = R"(
cbuffer HeadCB : register(b0) {
    float4 params;
    float4 screen;
    float4 rect;
    float4 lighting;
    float4 neck[3];
};

// GPU copies of the actual b0 and b1 at the proxy draw. The rest of the
// buffers (including the previous view at b1.c4) is intentionally inaccessible.
cbuffer ObjectCB : register(b1) { float4 obj[4]; };
cbuffer ViewCB   : register(b2) { float4 vp[4]; };

float4 projectWorld(float3 p) {
    return p.x * vp[0] + p.y * vp[1] + p.z * vp[2] + vp[3];
}
float3 mapAxis(float3 a) {
    return normalize(a.x * normalize(obj[0].xyz) + a.y * normalize(obj[1].xyz) + a.z * normalize(obj[2].xyz));
}
// Component axes with SetRotation(Yaw=-16384), zero socket rotation.
// Measured in the neutral pose. Do not recalibrate from a moving animation.
float3 forwardAxis() { return mapAxis(float3(0.917, 0.399, 0.003)); }
float3 rightAxis()   { return mapAxis(float3(0.000, 0.007, -1.0)); }
float3 upAxis()      { return normalize(cross(forwardAxis(), rightAxis())); }

struct CardIn { float2 pos : POSITION; float2 uv : TEXCOORD0; };
struct CardOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
CardOut VSCard(CardIn i) {
    float4 anchor = projectWorld(obj[3].xyz + upAxis() * (8.f + 16.f * params.w) * params.x);
    CardOut o;
    float2 center = anchor.xy / max(0.01f, anchor.w);
    // If the label would overlap the face at the top edge, put it beside
    // the head. All vertices use the same anchor and side.
    if (center.y > 1.0f - 120.0f * screen.y) {
        float projectedRadius = 15.0f * params.x * params.w * length(float3(vp[0].x, vp[1].x, vp[2].x)) / max(1.0f, anchor.w);
        center.x += (center.x > 0 ? -1 : 1) * (projectedRadius + 300.0f * screen.x);
        center.y = 1.0f;
    }
    o.pos = float4(center + i.pos, 0, 1);
    o.uv = i.uv;
    return o;
}

struct VS_IN {
    float3 pos : POSITION;
    float4 nrm : NORMAL;
    float4 tan : TANGENT;
    float4 pigment : COLOR0;
    float2 uv  : TEXCOORD0;
};

struct PS_IN {
    float4 pos      : SV_POSITION;
    float3 worldPos : TEXCOORD0;
    float3 worldNrm : TEXCOORD1;
    float3 worldTan : TEXCOORD2;
    float2 uv       : TEXCOORD3;
    float4 pigment  : COLOR0;
    float signB     : TEXCOORD4;
};

Texture2D        gDiffuse    : register(t0);
Texture2D        gNormal     : register(t1);
Texture2D<float> gSceneDepth : register(t2);
SamplerState     gSamp       : register(s0);
Texture2D<float4> gProbe     : register(t3);
Texture2D<float4> gFinal     : register(t4);

// Some paths composite UI into an intermediate target. At Present only,
// preserve high-contrast subtitle strokes and their outline in the lower HUD.
// No colour keying on ordinary scene frames or during pre-HUD rendering.
bool subtitleEdge(int2 pixel) {
    float hi = 0.f, lo = 1.f;
    int radius = clamp(int(.0018f / screen.y + .5f), 1, 3);
    int2 last = int2(round(1.f / screen.xy)) - 1;
    [unroll] for (int y = -1; y <= 1; ++y) {
        [unroll] for (int x = -1; x <= 1; ++x) {
            int2 q = clamp(pixel + radius * int2(x,y), int2(0,0), last);
            float3 rgb = gFinal.Load(int3(q,0)).rgb;
            float lum = dot(rgb, float3(.2126f,.7152f,.0722f));
            hi = max(hi, lum);
            lo = min(lo, lum);
        }
    }
    return hi > .64f && hi - lo > .42f;
}

// In this pass t0 is SceneColor and t1 is the previous 2x1 result:
// texel 0 = exposure, left/right gradient, green bias; texel 1 = light colour (luma 1).
// Sample below the actual head socket. Project each tap independently so that
// camera roll, zoom, depth padding and resolution scaling stay in sync.
float4 PSProbe(float4 target2d : SV_POSITION) : SV_Target {
    float3 right = normalize(float3(vp[0].x, vp[1].x, vp[2].x));
    float3 down = -normalize(0.65f * float3(0,0,1) + 0.35f * upAxis());
    float2 sums = 0, weights = 0;
    float greenSum = 0.f;
    float3 colorSum = 0.f;
    float ir = params.y;
    [loop] for (int row = 0; row < 5; ++row) {
        [loop] for (int col = -5; col <= 5; ++col) {
            float3 p = obj[3].xyz + params.x * (down * (14.f + 4.5f * row) + right * (3.4f * col));
            float4 clipPos = projectWorld(p);
            if (clipPos.w <= 1.f) continue;
            float2 uv = clipPos.xy / clipPos.w * float2(.5f,-.5f) + .5f;
            if (any(uv <= 0.f) || any(uv >= 1.f)) continue;
            int2 px = min(int2(rect.xy + uv * rect.zw), int2(screen.zw) - 1);
            float z = gSceneDepth.Load(int3(px, 0));
            // For a perspective projection z_ndc = A + B / w, including reversed Z.
            float B = vp[3].z;
            float A = (clipPos.z - B) / clipPos.w;
            if (z <= 0.f || abs(z - A) < 1e-8f || abs(B) < 1e-6f) continue;
            float delta = B / (z - A) - clipPos.w;
            // The shirt is usually in front of the bone. A wall just behind
            // the actor should have much less influence than the shoulders.
            float limit = delta > 0.f ? 22.f : 30.f;
            float w = 1.f - smoothstep(12.f, limit, abs(delta) / max(.5f,params.x));
            if (w <= 0.f) continue;
            float3 rgb = saturate(gDiffuse.SampleLevel(gSamp, uv, 0).rgb);
            float peak = max(rgb.r, max(rgb.g, rgb.b));
            float chroma = peak - min(rgb.r, min(rgb.g, rgb.b));
            // IR footage may be strongly green. Accept that tint without
            // sampling arbitrary saturated objects or the camcorder's white OSD.
            float y = dot(rgb, float3(.2126f,.7152f,.0722f));
            float green = saturate((rgb.g - .5f * (rgb.r + rgb.b)) / max(.06f, rgb.g));
            float untrusted = max(0.f, chroma / max(.06f, peak) - ir * green);
            // Fire and coloured lamps tint the whole shirt. Weigh such samples down against neutral
            // ones, but keep them: without them the head loses the exposure of a strongly lit body.
            w *= lerp(1.f, .3f, smoothstep(.40f, .80f, untrusted));
            w *= 1.f - smoothstep(.84f, .995f, y);
            // Give the shoulders more weight than the dark center seam.
            w *= lerp(.55f, 1.f, smoothstep(0.f, 3.f, abs(float(col))));
            greenSum += w * green;
            colorSum += w * rgb;
            float2 side = col == 0 ? float2(.5f,.5f) : (col < 0 ? float2(1,0) : float2(0,1));
            weights += w * side;
            sums += w * side * min(y, lerp(.65f,.85f,ir));
        }
    }
    float4 last = gNormal.Load(int3(0,0,0));
    float total = weights.x + weights.y;
    float confidence = smoothstep(1.f, 8.f, total);
    float response = last.a > .5f ? lighting.x * lerp(.12f,1.f,confidence) : 1.f;
    if (target2d.x > 1.f) {
        const float3 luma = float3(.2126f,.7152f,.0722f);
        float level = dot(colorSum, luma) / max(total, .001f);
        float3 tint = clamp(colorSum / max(dot(colorSum, luma), .0001f), .25f, 2.4f);
        // The shirt has its own colour, and nearly black 8-bit pixels carry no usable hue.
        tint = lerp(float3(1,1,1), tint, .6f * smoothstep(.015f, .07f, level));
        tint /= max(dot(tint, luma), .1f);
        float4 lastTint = gNormal.Load(int3(1,0,0));
        float3 priorTint = lastTint.a > .5f ? lastTint.rgb : float3(1,1,1);
        float3 wanted = lerp(lerp(float3(1,1,1), priorTint, .9f), tint, confidence);
        return float4(lerp(priorTint, wanted, lastTint.a > .5f ? response : 1.f), 1.f);
    }
    float mean = (sums.x + sums.y) / max(total, .001f);
    float2 sides = sums / max(weights, .001f);
    // Compare both sides only when they have valid depth support.
    float balanced = smoothstep(1.f, 6.f, min(weights.x,weights.y));
    mean = lerp(mean, .5f * (sides.x + sides.y), balanced);
    float gradient = clamp((sides.y - sides.x) / (.06f + mean), -.7f, .7f);
    gradient *= balanced;
    float greenBias = clamp(greenSum / max(total,.001f), .04f, .39f);
    float3 sampleLight = float3(mean, gradient, greenBias);
    float3 fallback = float3(lerp(.105f,.16f,ir), 0.f, .18f);
    float3 prior = last.a > .5f ? last.xyz : fallback;
    // Keep exposure on a brief loss of neck samples during headbob or zoom.
    float3 target = lerp(lerp(fallback,prior,.82f + .06f*ir), sampleLight, confidence);
    // A one-sided crop cannot tell us which side is lit.
    target.y = lerp(prior.y * .94f, target.y, balanced);
    return float4(lerp(prior,target,response), 1.f);
}

// Nod around the neck joint. The part of the collar skinned to the neck stays with the body.
float3 nod(float3 v, float weight) {
    float s, c;
    sincos(lighting.z, s, c);
    return lerp(float3(v.x*c - v.z*s, v.y, v.x*s + v.z*c), v, weight);
}
float3 skinCollar(float3 v, float weight) {
    return lerp(v, v.x*neck[0].xyz + v.y*neck[1].xyz + v.z*neck[2].xyz, weight);
}
PS_IN VSMain(VS_IN i) {
    PS_IN o;
    float3 ax = forwardAxis();
    float3 az = upAxis();
    float3 ay = cross(az, ax);
    // BLK7 includes the fitted V6 scale. Apply only a delta if overridden.
    float skull = max(smoothstep(-10.f, -3.f, i.pos.z), smoothstep(4.f, 8.f, i.pos.x));
    float sc = params.x * lerp(1.f, params.w / 1.06f, skull);
    float weight = saturate(i.tan.w);
    float3 p = nod(skinCollar(i.pos, weight), weight);
    float3 n = nod(skinCollar(i.nrm.xyz, weight), weight);
    float3 t = nod(skinCollar(i.tan.xyz, weight), weight);
    float3 wp = obj[3].xyz + sc * (p.x * ax + p.y * ay + p.z * az);
    float3 wn = normalize(n.x * ax + n.y * ay + n.z * az);
    float3 wt = t.x * ax + t.y * ay + t.z * az;
    o.pigment = i.pigment;
    o.signB = i.nrm.w;

    o.pos = projectWorld(wp);
    o.worldPos = wp;
    o.worldNrm = wn;
    o.worldTan = wt;
    o.uv = i.uv;
    return o;
}

float4 PSMain(PS_IN i, bool isFrontFace : SV_IsFrontFace) : SV_Target {
    // Match the source viewport, including resolution scaling, offset and UE3 padding.
    int2 maxPx = min(int2(screen.zw), int2(ceil(rect.xy + rect.zw))) - 1;
    int2 px = clamp(int2(rect.xy + i.pos.xy * screen.xy * rect.zw), int2(rect.xy), maxPx);
    float sceneZ = gSceneDepth.Load(int3(px, 0));
    // Keep both the private depth test and SceneDepth in UE3 reversed Z.
    // Avoid the previous multi-pixel collar dilation which cut holes in the neck.
    if (sceneZ > i.pos.z + 0.00000012f) discard;
    [branch] if (lighting.y > .5f && i.pos.y * screen.y > .56f) {
        if (subtitleEdge(int2(i.pos.xy))) discard;
    }

    // 0 skin, 1 iris/sclera, 2 brows, 3 stubble, 4 frames, 5 hinges,
    // 6 lenses, 7..11 individual hair shades.
    int material = int(i.pigment.a * 255.0f + 0.5f);
    float3 albedo = i.pigment.rgb;
    float3 N = normalize(i.worldNrm);
    if (!isFrontFace) N = -N;
    float3 Nw = N;
    if (material == 0) {
        albedo *= gDiffuse.Sample(gSamp, i.uv).rgb;
        float3 nm = gNormal.Sample(gSamp, i.uv).xyz * 2.0f - 1.0f;
        float3 T = i.worldTan - N * dot(i.worldTan, N);
        T *= rsqrt(max(dot(T,T), 1e-8f));
        float3 B = i.signB * cross(N, T);
        Nw = normalize(T * nm.x + B * nm.y + N * nm.z);
    }

    float3 toCam = -i.worldPos;
    float  distCm = max(1.0f, length(toCam));
    float3 V = toCam / distCm;

    if (material == 3) {
        // Stubble hairs are thinner than a pixel at any normal distance. Drawn fully dark they turn into
        // noise that flickers with every step, so fade them to the skin by the part of the pixel they cover.
        float pixelCm = 2.f * screen.y * projectWorld(i.worldPos).w / max(.01f, length(float3(vp[0].y, vp[1].y, vp[2].y)));
        float cover = clamp(.034f * params.x / max(pixelCm, .001f), .34f, 1.f);
        albedo = lerp(float3(.56f,.42f,.35f), albedo, cover);
        // The same goes for shading: use the round shape of the jaw instead of each hair's own side.
        float3 jaw = normalize(i.worldPos - obj[3].xyz - params.x * (3.f * upAxis() + 2.f * forwardAxis()));
        N = Nw = normalize(lerp(jaw, N, saturate(cover * 1.5f - .5f)));
    }

    float4 probe = gProbe.Load(int3(0,0,0));
    float4 tintProbe = gProbe.Load(int3(1,0,0));
    float3 lightTint = tintProbe.a > .5f ? tintProbe.rgb : float3(1,1,1);
    float ir = saturate(params.y);
    float bodyLum = probe.a > .5f ? probe.x : lerp(.105f, .16f, ir);
    float greenBias = probe.a > .5f ? probe.z : .18f;
    float3 nvTint = float3(1.f - .95f * greenBias, 1.f, 1.f - 1.05f * greenBias);
    nvTint /= dot(nvTint, float3(.2126f,.7152f,.0722f));
    if (material == 6) {
        float fresnel = pow(1.0f - saturate(abs(dot(Nw,V))), 5.0f);
        float highlight = pow(saturate(dot(Nw,normalize(V + float3(0,0,0.27f)))), 96.0f);
        float3 glass = albedo * (.06f + bodyLum + .48f * highlight) * lightTint;
        float3 irGlass = nvTint * bodyLum * (.76f + .46f * highlight);
        return float4(saturate(lerp(glass,irGlass,ir)), saturate(.023f + .09f*highlight + .16f*fresnel));
    }

    float3 camR = normalize(float3(vp[0].x, vp[1].x, vp[2].x));
    // Shading follows the same left/right direction as the jacket. Estimate
    // broad shadows separately from fine normal-map detail on the face.
    float sideLight = clamp(probe.y, -.7f, .7f);
    float3 keyDir = normalize(float3(0,0,.68f) + camR * (1.45f * sideLight) + V * .48f);
    float3 normal = normalize(lerp(N, Nw, .75f));
    float diffuse = saturate(.24f + .76f * dot(normal,keyDir));
    float hemi = saturate(.5f + .5f * normal.z);
    float3 offset = (i.worldPos - obj[3].xyz) / max(.1f, params.x);
    float across = clamp(dot(offset,camR) / (9.f * params.w), -1.f, 1.f);
    // Strong side light on the body also means a dark far side of the face, not a flat ambient fill.
    float oneSided = smoothstep(.1f, .7f, abs(sideLight));
    float broad = 1.f + lerp(.40f, .72f, oneSided) * sideLight * across;
    float contact = lerp(.64f,1.f,smoothstep(-10.f,-2.f,dot(offset,upAxis())));
    float exposure = clamp(.012f + 3.08f * bodyLum, .012f, 1.36f);
    float ambient = lerp(.26f, .13f, oneSided);
    float shade = (ambient + .63f * diffuse + lerp(.24f, .14f, oneSided) * hemi) * broad * contact;
    shade *= 1.f + .22f * oneSided; // keep the average level while the contrast grows
    float3 base = albedo;
    if (material == 0) {
        float gray = dot(base, float3(.2126f,.7152f,.0722f));
        base = lerp(base,gray.xxx,.18f);
    }
    float3 lit = base * exposure * shade;
    float3 H = normalize(keyDir + V);
    float exponent = material == 1 ? 88.f : (material >= 7 ? 23.f : 48.f);
    float shine = material == 1 ? .20f : (material == 4 || material == 5 ? .115f : .042f);
    lit += shine * exposure * broad * contact * pow(saturate(dot(Nw,H)), exponent);
    lit *= lightTint;
    if (ir > .001f) {
        // SceneColor already contains IR falloff, auto-exposure and vignette.
        // Match nearby cloth once, preserving facial relief without a second lamp.
        float3 irN = normalize(lerp(N, Nw, .65f));
        float facing = saturate(dot(irN, V));
        float side = clamp(dot(irN, camR) * probe.y, -.6f, .6f);
        float relief = .70f + .37f * facing + .09f * hemi + .19f * side;
        float reflectance = dot(albedo, float3(.30f,.58f,.12f));
        float sheen = material == 1 ? .17f : (material >= 7 ? .025f : .048f);
        float gray = bodyLum * ((.12f + 1.86f * reflectance) * relief + sheen * pow(facing, 22.f));
        // Soft highlight rolloff retains detail in the face at close range.
        float excess = max(0.f, gray - .55f);
        gray = min(gray,.55f) + excess / (1.f + 3.2f * excess);
        lit = lerp(lit, nvTint * gray, ir);
    }
    return float4(saturate(lit), 1.0f);
}
)";

bool IsDepthTextureFormat(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_D24_UNORM_S8_UINT:
        case DXGI_FORMAT_R24G8_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT:
        case DXGI_FORMAT_R32_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        case DXGI_FORMAT_R32G8X24_TYPELESS:
            return true;
        default:
            return false;
    }
}

DXGI_FORMAT ToTypelessDepthFormat(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_D24_UNORM_S8_UINT:
        case DXGI_FORMAT_R24G8_TYPELESS:
            return DXGI_FORMAT_R24G8_TYPELESS;
        case DXGI_FORMAT_D32_FLOAT:
        case DXGI_FORMAT_R32_TYPELESS:
            return DXGI_FORMAT_R32_TYPELESS;
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        case DXGI_FORMAT_R32G8X24_TYPELESS:
            return DXGI_FORMAT_R32G8X24_TYPELESS;
        default:
            return DXGI_FORMAT_UNKNOWN;
    }
}

DXGI_FORMAT ToDepthSrvFormat(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_D24_UNORM_S8_UINT:
        case DXGI_FORMAT_R24G8_TYPELESS:
            return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        case DXGI_FORMAT_D32_FLOAT:
        case DXGI_FORMAT_R32_TYPELESS:
            return DXGI_FORMAT_R32_FLOAT;
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        case DXGI_FORMAT_R32G8X24_TYPELESS:
            return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        default:
            return DXGI_FORMAT_UNKNOWN;
    }
}

std::wstring Utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), w.data(), n);
    return w;
}

inline void BlendPixel(std::vector<uint8_t>& dst, uint32_t w, uint32_t h, int x, int y,
                       uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (x < 0 || y < 0 || x >= static_cast<int>(w) || y >= static_cast<int>(h) || a == 0) return;
    size_t idx = (static_cast<size_t>(y) * w + static_cast<size_t>(x)) * 4;
    if (a == 255) {
        dst[idx + 0] = r; dst[idx + 1] = g; dst[idx + 2] = b; dst[idx + 3] = 255;
        return;
    }
    float fa = static_cast<float>(a) / 255.0f;
    float da = static_cast<float>(dst[idx + 3]) / 255.0f;
    float outA = fa + da * (1.0f - fa);
    if (outA < 0.001f) return;
    auto mix = [&](uint8_t sc, uint8_t dc) -> uint8_t {
        float v = (static_cast<float>(sc) * fa + static_cast<float>(dc) * da * (1.0f - fa)) / outA;
        return static_cast<uint8_t>(std::clamp(v, 0.0f, 255.0f));
    };
    dst[idx + 0] = mix(r, dst[idx + 0]);
    dst[idx + 1] = mix(g, dst[idx + 1]);
    dst[idx + 2] = mix(b, dst[idx + 2]);
    dst[idx + 3] = static_cast<uint8_t>(std::clamp(outA * 255.0f, 0.0f, 255.0f));
}

void FillRoundedRectGrad(std::vector<uint8_t>& dst, uint32_t w, uint32_t h,
                         int rx, int ry, int rw, int rh, int radius,
                         uint8_t r0, uint8_t g0, uint8_t b0, uint8_t a0,
                         uint8_t r1, uint8_t g1, uint8_t b1, uint8_t a1,
                         uint8_t br, uint8_t bg, uint8_t bb, uint8_t ba,
                         float borderThickness = 1.4f, bool horizontalGrad = false) {
    if (rw <= 0 || rh <= 0) return;
    int x0 = std::max(0, rx), y0 = std::max(0, ry);
    int x1 = std::min<int>(w, rx + rw), y1 = std::min<int>(h, ry + rh);
    float rad = static_cast<float>(std::clamp(radius, 1, std::min(rw, rh) / 2));
    for (int y = y0; y < y1; ++y) {
        float ty = (rh > 1) ? static_cast<float>(y - ry) / static_cast<float>(rh - 1) : 0.0f;
        for (int x = x0; x < x1; ++x) {
            float lx = static_cast<float>(x - rx);
            float ly = static_cast<float>(y - ry);
            float dx = 0.0f, dy = 0.0f;
            if (lx < rad) dx = rad - lx;
            else if (lx > rw - 1 - rad) dx = lx - (rw - 1 - rad);
            if (ly < rad) dy = rad - ly;
            else if (ly > rh - 1 - rad) dy = ly - (rh - 1 - rad);
            float dist = std::sqrt(dx * dx + dy * dy);
            if (dist > rad + 0.5f) continue;

            float edgeCov = std::clamp(rad + 0.5f - dist, 0.0f, 1.0f);
            bool onBorder = (ba > 0) && (
                (dist > rad - borderThickness) ||
                (lx < borderThickness) || (lx > rw - 1.0f - borderThickness) ||
                (ly < borderThickness) || (ly > rh - 1.0f - borderThickness));
            if (onBorder) {
                BlendPixel(dst, w, h, x, y, br, bg, bb, static_cast<uint8_t>(ba * edgeCov));
            } else {
                float t = horizontalGrad
                    ? ((rw > 1) ? lx / static_cast<float>(rw - 1) : 0.0f)
                    : ty;
                uint8_t r = static_cast<uint8_t>(r0 + (r1 - r0) * t);
                uint8_t g = static_cast<uint8_t>(g0 + (g1 - g0) * t);
                uint8_t b = static_cast<uint8_t>(b0 + (b1 - b0) * t);
                uint8_t a = static_cast<uint8_t>((a0 + (a1 - a0) * t) * edgeCov);
                BlendPixel(dst, w, h, x, y, r, g, b, a);
            }
        }
    }
}

void FillRoundedRect(std::vector<uint8_t>& dst, uint32_t w, uint32_t h,
                     int rx, int ry, int rw, int rh, int radius,
                     uint8_t r, uint8_t g, uint8_t b, uint8_t a,
                     uint8_t br, uint8_t bg, uint8_t bb, uint8_t ba,
                     float borderThickness = 1.4f) {
    FillRoundedRectGrad(dst, w, h, rx, ry, rw, rh, radius,
                        r, g, b, a, r, g, b, a, br, bg, bb, ba, borderThickness, false);
}

void FillCircleAA(std::vector<uint8_t>& dst, uint32_t w, uint32_t h,
                  float cx, float cy, float radius,
                  uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    int x0 = std::max(0, static_cast<int>(std::floor(cx - radius - 1.0f)));
    int y0 = std::max(0, static_cast<int>(std::floor(cy - radius - 1.0f)));
    int x1 = std::min<int>(w, static_cast<int>(std::ceil(cx + radius + 1.0f)));
    int y1 = std::min<int>(h, static_cast<int>(std::ceil(cy + radius + 1.0f)));
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            float d = std::sqrt((x - cx) * (x - cx) + (y - cy) * (y - cy));
            float cov = std::clamp(radius + 0.5f - d, 0.0f, 1.0f);
            if (cov > 0.01f) {
                BlendPixel(dst, w, h, x, y, r, g, b, static_cast<uint8_t>(a * cov));
            }
        }
    }
}

void FillHLineGrad(std::vector<uint8_t>& dst, uint32_t w, uint32_t h,
                   int x0, int y, int len,
                   uint8_t r, uint8_t g, uint8_t b, uint8_t aLeft, uint8_t aRight) {
    if (y < 0 || y >= static_cast<int>(h) || len <= 0) return;
    for (int i = 0; i < len; ++i) {
        float t = (len > 1) ? static_cast<float>(i) / static_cast<float>(len - 1) : 0.0f;
        uint8_t a = static_cast<uint8_t>(aLeft + (aRight - aLeft) * t);
        BlendPixel(dst, w, h, x0 + i, y, r, g, b, a);
    }
}

void BlitAvatarRounded(std::vector<uint8_t>& dst, uint32_t dw, uint32_t dh,
                       int dx0, int dy0, int size, int radius,
                       const std::vector<uint8_t>& src, uint32_t sw, uint32_t sh) {
    if (src.size() < static_cast<size_t>(sw) * sh * 4 || sw == 0 || sh == 0) return;
    float rad = static_cast<float>(std::max(1, radius));
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            float lx = static_cast<float>(x), ly = static_cast<float>(y);
            float rx = 0.0f, ry = 0.0f;
            if (lx < rad) rx = rad - lx;
            else if (lx > size - 1 - rad) rx = lx - (size - 1 - rad);
            if (ly < rad) ry = rad - ly;
            else if (ly > size - 1 - rad) ry = ly - (size - 1 - rad);
            float dist = std::sqrt(rx * rx + ry * ry);
            if (dist > rad + 0.5f) continue;
            float cov = std::clamp(rad + 0.5f - dist, 0.0f, 1.0f);

            float fu = ((static_cast<float>(x) + 0.5f) / static_cast<float>(size)) * static_cast<float>(sw) - 0.5f;
            float fv = ((static_cast<float>(y) + 0.5f) / static_cast<float>(size)) * static_cast<float>(sh) - 0.5f;
            int sx0 = std::clamp(static_cast<int>(std::floor(fu)), 0, static_cast<int>(sw) - 1);
            int sy0 = std::clamp(static_cast<int>(std::floor(fv)), 0, static_cast<int>(sh) - 1);
            int sx1 = std::min(sx0 + 1, static_cast<int>(sw) - 1);
            int sy1 = std::min(sy0 + 1, static_cast<int>(sh) - 1);
            float tx = std::clamp(fu - sx0, 0.0f, 1.0f);
            float ty = std::clamp(fv - sy0, 0.0f, 1.0f);

            auto sample = [&](int ch) -> uint8_t {
                auto at = [&](int px, int py) -> float {
                    return static_cast<float>(src[(static_cast<size_t>(py) * sw + static_cast<size_t>(px)) * 4 + ch]);
                };
                float top = at(sx0, sy0) * (1.0f - tx) + at(sx1, sy0) * tx;
                float bot = at(sx0, sy1) * (1.0f - tx) + at(sx1, sy1) * tx;
                return static_cast<uint8_t>(std::clamp(top * (1.0f - ty) + bot * ty, 0.0f, 255.0f));
            };
            BlendPixel(dst, dw, dh, dx0 + x, dy0 + y,
                       sample(0), sample(1), sample(2),
                       static_cast<uint8_t>(255.0f * cov));
        }
    }
}

int MeasureTrueTypeWidth(const std::string& utf8, const wchar_t* fontFace, int fontPx, int fontWeight, bool italic = false) {
    std::wstring wtxt = Utf8ToWide(utf8);
    if (wtxt.empty()) return 0;
    HDC hdc = CreateCompatibleDC(nullptr);
    if (!hdc) return 0;
    HFONT font = CreateFontW(-fontPx, 0, 0, 0, fontWeight, italic ? TRUE : FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                             ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, fontFace);
    HGDIOBJ oldFont = font ? SelectObject(hdc, font) : nullptr;
    RECT rc{ 0, 0, 4096, 256 };
    DrawTextW(hdc, wtxt.c_str(), static_cast<int>(wtxt.size()), &rc, DT_SINGLELINE | DT_NOPREFIX | DT_CALCRECT);
    if (oldFont) SelectObject(hdc, oldFont);
    if (font)    DeleteObject(font);
    DeleteDC(hdc);
    return std::max<int>(0, rc.right);
}

int DrawStyledTrueTypeText(std::vector<uint8_t>& dst, uint32_t dw, uint32_t dh,
                           int x, int y, int maxW, int maxH,
                           const std::string& utf8, const wchar_t* fontFace, int fontPx, int fontWeight,
                           bool italic, uint8_t r, uint8_t g, uint8_t b, uint8_t a, bool withShadow) {
    std::wstring wtxt = Utf8ToWide(utf8);
    if (wtxt.empty() || maxW <= 4 || maxH <= 4) return 0;

    HDC hdc = CreateCompatibleDC(nullptr);
    if (!hdc) return 0;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = maxW;
    bmi.bmiHeader.biHeight      = -maxH;
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        DeleteDC(hdc);
        return 0;
    }
    HGDIOBJ oldBmp = SelectObject(hdc, bmp);
    std::memset(bits, 0, static_cast<size_t>(maxW) * static_cast<size_t>(maxH) * 4);

    HFONT font = CreateFontW(-fontPx, 0, 0, 0, fontWeight, italic ? TRUE : FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                             ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, fontFace);
    HGDIOBJ oldFont = font ? SelectObject(hdc, font) : nullptr;

    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(255, 255, 255));

    RECT calcRc{ 0, 0, maxW, maxH };
    DrawTextW(hdc, wtxt.c_str(), static_cast<int>(wtxt.size()), &calcRc,
              DT_SINGLELINE | DT_NOPREFIX | DT_CALCRECT);
    int textWidth = std::min<int>(maxW, calcRc.right);

    RECT drawRc{ 0, 0, maxW, maxH };
    DrawTextW(hdc, wtxt.c_str(), static_cast<int>(wtxt.size()), &drawRc,
              DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    GdiFlush();

    const uint8_t* src = static_cast<const uint8_t*>(bits);
    int shOff = (fontPx >= 22) ? 2 : 1;
    if (withShadow) {
        for (int py = 0; py < maxH; ++py) {
            for (int px = 0; px < textWidth; ++px) {
                uint8_t cov = src[(static_cast<size_t>(py) * maxW + static_cast<size_t>(px)) * 4 + 1];
                if (cov > 8) {
                    uint8_t sa = static_cast<uint8_t>((static_cast<uint32_t>(cov) * a * 180) / (255 * 255));
                    BlendPixel(dst, dw, dh, x + px + shOff, y + py + shOff, 0, 0, 0, sa);
                }
            }
        }
    }
    for (int py = 0; py < maxH; ++py) {
        for (int px = 0; px < textWidth; ++px) {
            uint8_t cov = src[(static_cast<size_t>(py) * maxW + static_cast<size_t>(px)) * 4 + 1];
            if (cov > 4) {
                uint8_t ta = static_cast<uint8_t>((static_cast<uint32_t>(cov) * a) / 255);
                BlendPixel(dst, dw, dh, x + px, y + py, r, g, b, ta);
            }
        }
    }

    if (oldFont) SelectObject(hdc, oldFont);
    if (font)    DeleteObject(font);
    SelectObject(hdc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(hdc);
    return textWidth;
}

int MeasureKeycapHintWidth(const std::string& key, const std::string& caption, int scale2x) {
    int fKey = 11 * scale2x;
    int fCap = 11 * scale2x;
    int padH = 6 * scale2x;
    int keyW = MeasureTrueTypeWidth(key, L"Segoe UI", fKey, FW_BOLD);
    int boxW = std::max(20 * scale2x, keyW + padH * 2);
    if (!caption.empty()) {
        int capW = MeasureTrueTypeWidth(caption, L"Segoe UI", fCap, FW_SEMIBOLD);
        return boxW + 5 * scale2x + capW;
    }
    return boxW;
}

// Rysuje elegancki przycisk klawisza (np. [F1] Menu) i zwraca calkowita szerokosc
int DrawKeycapHint(std::vector<uint8_t>& dst, uint32_t dw, uint32_t dh,
                   int x, int y, const std::string& key, const std::string& caption, int scale2x) {
    int fKey = 11 * scale2x;
    int fCap = 11 * scale2x;
    int padH = 6 * scale2x;
    int boxH = 19 * scale2x;
    int keyW = MeasureTrueTypeWidth(key, L"Segoe UI", fKey, FW_BOLD);
    int boxW = std::max(20 * scale2x, keyW + padH * 2);

    FillRoundedRectGrad(dst, dw, dh, x, y, boxW, boxH, 4 * scale2x,
                        36, 48, 44, 230, 22, 30, 28, 235,
                        95, 145, 122, 165, 1.2f * scale2x);
    int kx = x + (boxW - keyW) / 2;
    DrawStyledTrueTypeText(dst, dw, dh, kx, y + 2 * scale2x, keyW + 8, boxH,
                           key, L"Segoe UI", fKey, FW_BOLD, false, 235, 250, 242, 255, false);

    int capW = 0;
    if (!caption.empty()) {
        capW = DrawStyledTrueTypeText(dst, dw, dh, x + boxW + 5 * scale2x, y + 2 * scale2x, 220 * scale2x, boxH,
                                      caption, L"Segoe UI", fCap, FW_SEMIBOLD, false, 172, 200, 186, 230, true);
        return boxW + 5 * scale2x + capW;
    }
    return boxW;
}

template <typename T>
void SafeRelease(void*& ptr) {
    if (ptr) {
        static_cast<T*>(ptr)->Release();
        ptr = nullptr;
    }
}

bool CreateDynamicRGBA2D(ID3D11Device* dev, uint32_t w, uint32_t h, void*& outTex, void*& outSrv) {
    D3D11_TEXTURE2D_DESC td{};
    td.Width            = w;
    td.Height           = h;
    td.MipLevels        = 1;
    td.ArraySize        = 1;
    td.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage            = D3D11_USAGE_DYNAMIC;
    td.BindFlags        = D3D11_BIND_SHADER_RESOURCE;
    td.CPUAccessFlags   = D3D11_CPU_ACCESS_WRITE;
    ID3D11Texture2D* tex = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex)) || !tex) return false;
    ID3D11ShaderResourceView* srv = nullptr;
    if (FAILED(dev->CreateShaderResourceView(tex, nullptr, &srv)) || !srv) {
        tex->Release();
        return false;
    }
    outTex = tex;
    outSrv = srv;
    return true;
}

bool CreateMipmappedRGBA2D(ID3D11Device* dev, ID3D11DeviceContext* ctx,
                           const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h,
                           void*& outTex, void*& outSrv) {
    if (rgba.size() < static_cast<size_t>(w) * h * 4 || w == 0 || h == 0) return false;
    D3D11_TEXTURE2D_DESC td{};
    td.Width            = w;
    td.Height           = h;
    td.MipLevels        = 0;
    td.ArraySize        = 1;
    td.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage            = D3D11_USAGE_DEFAULT;
    td.BindFlags        = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags        = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    ID3D11Texture2D* tex = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex)) || !tex) return false;
    ctx->UpdateSubresource(tex, 0, nullptr, rgba.data(), w * 4, 0);

    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format                    = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MostDetailedMip = 0;
    sd.Texture2D.MipLevels       = static_cast<UINT>(-1);
    ID3D11ShaderResourceView* srv = nullptr;
    if (FAILED(dev->CreateShaderResourceView(tex, &sd, &srv)) || !srv) {
        tex->Release();
        return false;
    }
    ctx->GenerateMips(srv);
    outTex = tex;
    outSrv = srv;
    return true;
}

} // namespace

D3D11Overlay::~D3D11Overlay() {
    Shutdown();
}

bool D3D11Overlay::Initialize() {
    if (m_hooked.load(std::memory_order_acquire)) return true;

    // Opcjonalne sciezki zrzutu testowej klatki BackBuffer (tylko gdy ustawiono zmienne srodowiskowe!)
    char dumpBuf[512]{};
    DWORD dn = GetEnvironmentVariableA("O2COOP_DUMP_BMP", dumpBuf, sizeof(dumpBuf));
    if (dn > 0 && dn < sizeof(dumpBuf)) {
        m_dumpBmpPath = dumpBuf;
        m_dumpDone = false;
        m_dumpFrameCounter = 0;
        m_dumpHeadFrames = 0;
    }
    DWORD dmn = GetEnvironmentVariableA("O2COOP_DUMP_MENU_BMP", dumpBuf, sizeof(dumpBuf));
    if (dmn > 0 && dmn < sizeof(dumpBuf)) {
        m_dumpMenuBmpPath = dumpBuf;
        m_dumpMenuDone = false;
        m_dumpMenuFrames = 0;
    }
    DWORD dfn = GetEnvironmentVariableA("O2COOP_DUMP_FRAME", dumpBuf, sizeof(dumpBuf));
    if (dfn > 0 && dfn < sizeof(dumpBuf)) {
        int df = std::atoi(dumpBuf);
        if (df >= 5 && df <= 300) m_dumpTargetFrame = static_cast<uint32_t>(df);
    }
    m_probeCbEnabled = GetEnvironmentVariableA("O2COOP_PROBE_CB", dumpBuf, sizeof(dumpBuf)) > 0 && dumpBuf[0] == '1';

    WNDCLASSEXA wc{};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = DefWindowProcA;
    wc.hInstance     = GetModuleHandleA(nullptr);
    wc.lpszClassName = "O2CoopDummyD3D11Class";
    RegisterClassExA(&wc);

    HWND dummyHwnd = CreateWindowExA(0, wc.lpszClassName, "", WS_OVERLAPPEDWINDOW,
                                     0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
    if (!dummyHwnd) {
        UnregisterClassA(wc.lpszClassName, wc.hInstance);
        return false;
    }

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount                        = 1;
    sd.BufferDesc.Width                   = 64;
    sd.BufferDesc.Height                  = 64;
    sd.BufferDesc.Format                  = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator   = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.BufferUsage                        = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow                       = dummyHwnd;
    sd.SampleDesc.Count                   = 1;
    sd.Windowed                           = TRUE;
    sd.SwapEffect                         = DXGI_SWAP_EFFECT_DISCARD;

    IDXGISwapChain*      tmpSc  = nullptr;
    ID3D11Device*        tmpDev = nullptr;
    ID3D11DeviceContext* tmpCtx = nullptr;
    D3D_FEATURE_LEVEL    fl     = D3D_FEATURE_LEVEL_11_0;

    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                               nullptr, 0, D3D11_SDK_VERSION,
                                               &sd, &tmpSc, &tmpDev, &fl, &tmpCtx);
    if (FAILED(hr)) {
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                                           nullptr, 0, D3D11_SDK_VERSION,
                                           &sd, &tmpSc, &tmpDev, &fl, &tmpCtx);
    }

    void** vtbl       = nullptr;
    void* presentAddr = nullptr;
    void* resizeAddr  = nullptr;
    if (SUCCEEDED(hr) && tmpSc) {
        vtbl        = *reinterpret_cast<void***>(tmpSc);
        presentAddr = vtbl[8];
        resizeAddr  = vtbl[13];
    }

    if (tmpCtx) tmpCtx->Release();
    if (tmpDev) tmpDev->Release();
    if (tmpSc)  tmpSc->Release();
    DestroyWindow(dummyHwnd);
    UnregisterClassA(wc.lpszClassName, wc.hInstance);

    if (!vtbl || !presentAddr || !resizeAddr) {
        O2_LOG_WARN("D3D11Overlay: nie udalo sie pobrac vtable IDXGISwapChain (hr=0x%08lX)", hr);
        return false;
    }

    g_overlayInstance = this;
    m_shuttingDown.store(false, std::memory_order_release);
    m_vtable            = vtbl;
    m_origPresent       = reinterpret_cast<PresentFn>(presentAddr);
    m_origResizeBuffers = reinterpret_cast<ResizeBuffersFn>(resizeAddr);

    DWORD oldProt = 0;
    if (!VirtualProtect(&vtbl[8], sizeof(void*) * 6, PAGE_READWRITE, &oldProt)) {
        O2_LOG_WARN("D3D11Overlay: VirtualProtect na vtable IDXGISwapChain nie powiodl sie (%lu)", GetLastError());
        m_vtable = nullptr;
        return false;
    }
    InterlockedExchangePointer(&vtbl[8], reinterpret_cast<void*>(&D3D11Overlay::HookedPresent));
    InterlockedExchangePointer(&vtbl[13], reinterpret_cast<void*>(&D3D11Overlay::HookedResizeBuffers));
    DWORD dummyProt = 0;
    VirtualProtect(&vtbl[8], sizeof(void*) * 6, oldProt, &dummyProt);

    m_hooked.store(true, std::memory_order_release);
    O2_LOG_INFO("D3D11Overlay: aktywny VTable hook DX11 vtbl=%p Present=%p ResizeBuffers=%p (3D Head + Release HUD)",
                vtbl, presentAddr, resizeAddr);
    return true;
}

void D3D11Overlay::InstallContextDepthHooks(void* pCtx) {
    if (!pCtx || m_ctxHooked.load()) return;
    auto** vt = *static_cast<void***>(pCtx);
    if (!vt || !vt[12] || !vt[20] || !vt[53]) return;
    m_ctxHooked.store(true);
    RefreshDrawHooks();
}

void D3D11Overlay::RefreshDrawHooks() {
    if (!m_context || !m_ctxHooked.load()) return;
    auto** vt = *static_cast<void***>(m_context);
    if (!vt) return;
    auto install = [](Detour64& detour, void* target, auto hook, auto& original) {
        return detour.Install(target, reinterpret_cast<void*>(hook), [&](void* tr) {
            original = reinterpret_cast<std::remove_reference_t<decltype(original)>>(tr);
        });
    };
    void* clear = vt[53];
    if (clear && !m_clearTarget && install(m_clearHook, clear, &HookedClearDepthStencilView, m_origClearDSV)) {
        m_clearTarget = clear;
    } else if (clear && m_clearTarget && clear != m_clearTarget && !m_clearHookAlt.IsInstalled() &&
               install(m_clearHookAlt, clear, &HookedClearAlt, m_origClearAlt)) {
        O2_LOG_INFO("D3D11Overlay: alternate ClearDepthStencilView active");
    }
    // Scaleform can submit non-indexed quads as well as indexed glyph batches.
    void* draw = vt[13];
    if (draw && !m_drawTarget && install(m_drawHook, draw, &HookedDraw, m_origDraw)) {
        m_drawTarget = draw;
    } else if (draw && m_drawTarget && draw != m_drawTarget && !m_drawHookAlt.IsInstalled()) {
        install(m_drawHookAlt, draw, &HookedDrawAlt, m_origDrawAlt);
    }
    void* di = vt[12];
    void* inst = vt[20];
    if (di && !m_drawIdxTarget1 && install(m_detourDrawIndexed, di, &HookedDrawIndexed, m_origDrawIndexed)) {
        m_drawIdxTarget1 = di;
    } else if (di && m_drawIdxTarget1 && di != m_drawIdxTarget1 && !m_drawIdxTarget2 &&
               install(m_detourDrawIndexedAlt, di, &HookedDrawIndexedAlt, m_origDrawIndexedAlt)) {
        m_drawIdxTarget2 = di;
        O2_LOG_INFO("D3D11Overlay: alternate DrawIndexed active");
    }
    if (inst && !m_instTarget && install(m_detourDrawIdxInst, inst, &HookedDrawIndexedInstanced, m_origDrawIdxInst)) {
        m_instTarget = inst;
    } else if (inst && m_instTarget && inst != m_instTarget && !m_detourDrawIdxInstAlt.IsInstalled() &&
               install(m_detourDrawIdxInstAlt, inst, &HookedDrawIndexedInstancedAlt, m_origDrawIdxInstAlt)) {
        O2_LOG_INFO("D3D11Overlay: alternate DrawIndexedInstanced active");
    }
}

void D3D11Overlay::RemoveContextDepthHooks() {
    if (!m_ctxHooked.exchange(false)) return;
    m_drawHook.Uninstall();
    m_drawHookAlt.Uninstall();
    m_drawTarget = nullptr;
    m_detourDrawIndexed.Uninstall();
    m_detourDrawIndexedAlt.Uninstall();
    m_detourDrawIdxInst.Uninstall();
    m_detourDrawIdxInstAlt.Uninstall();
    m_drawIdxTarget1 = m_drawIdxTarget2 = m_instTarget = nullptr;
    m_clearHook.Uninstall();
    m_clearHookAlt.Uninstall();
    m_clearTarget = nullptr;
}

void D3D11Overlay::Shutdown() {
    if (m_shuttingDown.exchange(true)) return;
    std::lock_guard<std::recursive_mutex> render(m_renderMutex);
    RemoveContextDepthHooks();
    if (m_hooked.exchange(false) && m_vtable) {
        DWORD oldProt = 0;
        if (VirtualProtect(&m_vtable[8], sizeof(void*) * 6, PAGE_READWRITE, &oldProt)) {
            if (m_origPresent)       InterlockedExchangePointer(&m_vtable[8], reinterpret_cast<void*>(m_origPresent));
            if (m_origResizeBuffers) InterlockedExchangePointer(&m_vtable[13], reinterpret_cast<void*>(m_origResizeBuffers));
            DWORD dummyProt = 0;
            VirtualProtect(&m_vtable[8], sizeof(void*) * 6, oldProt, &dummyProt);
        }
        m_vtable = nullptr;
    }
    ReleaseAllD3D();
    if (g_overlayInstance == this) g_overlayInstance = nullptr;
}

void D3D11Overlay::SetPartnerAvatarRGBA(uint64_t steamId, const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    m_avatarSteamId = steamId;
    m_avatarRgba    = rgba;
    m_avatarW       = w;
    m_avatarH       = h;
    m_avatarGen++;
}

void D3D11Overlay::ClearPartnerAvatar() {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    m_avatarSteamId = 0;
    m_avatarRgba.clear();
    m_avatarW = 0;
    m_avatarH = 0;
    m_avatarGen++;
}

void D3D11Overlay::UpdateNameplate(const NameplateOverlayData& data) {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    m_data = data;
}

void D3D11Overlay::SetGameHudLayers(bool menu, bool subtitles) {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    m_gameMenu = menu;
    m_subtitles = subtitles;
}

void D3D11Overlay::UpdateHead(const Head3DOverlayData& data) {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    if (m_headData.visible != data.visible || m_headData.generation != data.generation) ++m_headEpoch;
    m_headData = data;
}

void D3D11Overlay::UpdateHudUi(const HudUiOverlayData& data) {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    m_hudUi = data;
}

void D3D11Overlay::ResetHeadFrame() {
    m_waitingForHud.store(false, std::memory_order_relaxed);
    m_worldSubmitted = false;
    m_capturedCollar = {};
    m_menuInFrame = false;
    m_gpuHeadCapturedThisFrame = false;
    m_hasDepthSnapshot = false;
    m_passScore = 0;
    SafeRelease<ID3D11Texture2D>(m_gameDepthTex);
}

void D3D11Overlay::ReleaseDepthTracking() {
    ResetHeadFrame();
    SafeRelease<ID3D11ShaderResourceView>(m_sceneDepthCopySrv);
    SafeRelease<ID3D11Texture2D>(m_sceneDepthCopyTex);
    m_sceneDepthCopyW = m_sceneDepthCopyH = m_sceneDepthCopyFmt = 0;
}

void D3D11Overlay::ReleaseRenderTarget() {
    m_rtWidth = m_rtHeight = 0;
    SafeRelease<ID3D11RenderTargetView>(m_rtv);
    SafeRelease<ID3D11DepthStencilView>(m_headDsv);
    SafeRelease<ID3D11Texture2D>(m_headDepthTex);
    SafeRelease<ID3D11ShaderResourceView>(m_sceneColorCopySrv);
    SafeRelease<ID3D11Texture2D>(m_sceneColorCopyTex);
    for (int i = 0; i < 2; ++i) {
        SafeRelease<ID3D11RenderTargetView>(m_lightProbeRtv[i]);
        SafeRelease<ID3D11ShaderResourceView>(m_lightProbeSrv[i]);
    }
    m_lightProbeWriteIdx = 0;
    m_lastLightTickMs = 0;
    m_sceneColorCopyW = m_sceneColorCopyH = 0;
    m_sceneColorCopyFmt = 0;
    ReleaseDepthTracking();
}

void D3D11Overlay::ReleaseAllD3D() {
    RemoveContextDepthHooks();
    ReleaseRenderTarget();
    m_headReady.store(false, std::memory_order_release);
    SafeRelease<ID3D11Buffer>(m_poseCB);
    SafeRelease<ID3D11Buffer>(m_viewCB);
    SafeRelease<ID3D11VertexShader>(m_cardVs);

    for (auto& marker : m_markers) {
        SafeRelease<ID3D11ShaderResourceView>(marker.srv);
        SafeRelease<ID3D11Texture2D>(marker.tex);
    }
    SafeRelease<ID3D11ShaderResourceView>(m_menuSrv);
    SafeRelease<ID3D11Texture2D>(m_menuTex);
    SafeRelease<ID3D11ShaderResourceView>(m_cursorSrv);
    SafeRelease<ID3D11Texture2D>(m_cursorTex);
    SafeRelease<ID3D11ShaderResourceView>(m_dimSrv);
    SafeRelease<ID3D11Texture2D>(m_dimTex);
    m_menuDrawn.reset();
    m_menuW = m_menuH = 0;
    SafeRelease<ID3D11ShaderResourceView>(m_chatSrv);
    SafeRelease<ID3D11Texture2D>(m_chatTex);
    SafeRelease<ID3D11ShaderResourceView>(m_topSrv);
    SafeRelease<ID3D11Texture2D>(m_topTex);
    SafeRelease<ID3D11ShaderResourceView>(m_cardSrv);
    SafeRelease<ID3D11Texture2D>(m_cardTexture);

    SafeRelease<ID3D11BlendState>(m_lensBlend);
    SafeRelease<ID3D11DepthStencilState>(m_lensDepth);
    SafeRelease<ID3D11BlendState>(m_headBlendOpaque);
    SafeRelease<ID3D11DepthStencilState>(m_headDepthState);
    SafeRelease<ID3D11RasterizerState>(m_headRasterNoCull);
    SafeRelease<ID3D11RasterizerState>(m_headRaster);
    SafeRelease<ID3D11SamplerState>(m_headSampler);
    SafeRelease<ID3D11ShaderResourceView>(m_headNormSrv);
    SafeRelease<ID3D11Texture2D>(m_headNormTex);
    SafeRelease<ID3D11ShaderResourceView>(m_headDiffSrv);
    SafeRelease<ID3D11Texture2D>(m_headDiffTex);
    SafeRelease<ID3D11Buffer>(m_headCb);
    SafeRelease<ID3D11Buffer>(m_headIb);
    SafeRelease<ID3D11Buffer>(m_headVb);
    SafeRelease<ID3D11InputLayout>(m_headIL);
    SafeRelease<ID3D11PixelShader>(m_headPs);
    SafeRelease<ID3D11VertexShader>(m_headVs);

    SafeRelease<ID3D11PixelShader>(m_lightProbePs);
    SafeRelease<ID3D11Buffer>(m_vertexBuffer);
    SafeRelease<ID3D11DepthStencilState>(m_depthState);
    SafeRelease<ID3D11RasterizerState>(m_rasterState);
    SafeRelease<ID3D11BlendState>(m_blendState);
    SafeRelease<ID3D11SamplerState>(m_sampler);
    SafeRelease<ID3D11InputLayout>(m_inputLayout);
    SafeRelease<ID3D11PixelShader>(m_ps);
    SafeRelease<ID3D11VertexShader>(m_vs);
    SafeRelease<ID3D11DeviceContext>(m_context);
    SafeRelease<ID3D11Device>(m_device);
    m_swapChain = nullptr;
}

bool D3D11Overlay::EnsureSceneDepthCopy(void* pTex2D, uint32_t w, uint32_t h, int fmt) {
    if (!m_device || !pTex2D || w == 0 || h == 0 ||
        w > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || h > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION) return false;
    DXGI_FORMAT srcFmt = static_cast<DXGI_FORMAT>(fmt);
    DXGI_FORMAT copyFmt = ToTypelessDepthFormat(srcFmt);
    DXGI_FORMAT srvFmt  = ToDepthSrvFormat(srcFmt);
    if (copyFmt == DXGI_FORMAT_UNKNOWN || srvFmt == DXGI_FORMAT_UNKNOWN) return false;

    if (m_sceneDepthCopyTex && m_sceneDepthCopySrv &&
        m_sceneDepthCopyW == w && m_sceneDepthCopyH == h && m_sceneDepthCopyFmt == static_cast<int>(copyFmt)) {
        return true;
    }

    auto* dev = static_cast<ID3D11Device*>(m_device);
    D3D11_TEXTURE2D_DESC td{};
    td.Width            = w;
    td.Height           = h;
    td.MipLevels        = 1;
    td.ArraySize        = 1;
    td.Format           = copyFmt;
    td.SampleDesc.Count = 1;
    td.Usage            = D3D11_USAGE_DEFAULT;
    td.BindFlags        = D3D11_BIND_SHADER_RESOURCE;
    ID3D11Texture2D* tex = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex)) || !tex) return false;

    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format                    = srvFmt;
    sd.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MostDetailedMip = 0;
    sd.Texture2D.MipLevels       = 1;
    ID3D11ShaderResourceView* srv = nullptr;
    if (FAILED(dev->CreateShaderResourceView(tex, &sd, &srv)) || !srv) {
        tex->Release();
        return false;
    }

    // A failed allocation for a higher scoring pass must preserve the previous capture.
    SafeRelease<ID3D11ShaderResourceView>(m_sceneDepthCopySrv);
    SafeRelease<ID3D11Texture2D>(m_sceneDepthCopyTex);
    m_sceneDepthCopyTex = tex;
    m_sceneDepthCopySrv = srv;
    m_sceneDepthCopyW   = w;
    m_sceneDepthCopyH   = h;
    m_sceneDepthCopyFmt = static_cast<int>(copyFmt);
    return true;
}

void D3D11Overlay::CaptureSceneDepthSnapshot(void* pCtx, void* pTex2D) {
    if (!pCtx || !pTex2D || !m_sceneDepthCopyTex) return;
    static_cast<ID3D11DeviceContext*>(pCtx)->CopyResource(
        static_cast<ID3D11Texture2D*>(m_sceneDepthCopyTex),
        static_cast<ID3D11Texture2D*>(pTex2D));
    m_hasDepthSnapshot = true;
}

bool D3D11Overlay::EnsureSceneColorCopy(void* srcBackBuf, uint32_t w, uint32_t h, int fmt) {
    if (!m_device || !srcBackBuf || w == 0 || h == 0) return false;
    DXGI_FORMAT dxFmt = static_cast<DXGI_FORMAT>(fmt);
    if (m_sceneColorCopyTex && m_sceneColorCopySrv &&
        m_sceneColorCopyW == w && m_sceneColorCopyH == h && m_sceneColorCopyFmt == fmt) {
        return true;
    }

    SafeRelease<ID3D11ShaderResourceView>(m_sceneColorCopySrv);
    SafeRelease<ID3D11Texture2D>(m_sceneColorCopyTex);

    auto* dev = static_cast<ID3D11Device*>(m_device);
    D3D11_TEXTURE2D_DESC td{};
    td.Width            = w;
    td.Height           = h;
    td.MipLevels        = 1;
    td.ArraySize        = 1;
    td.Format           = dxFmt;
    td.SampleDesc.Count = 1;
    td.Usage            = D3D11_USAGE_DEFAULT;
    td.BindFlags        = D3D11_BIND_SHADER_RESOURCE;
    ID3D11Texture2D* tex = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex)) || !tex) return false;

    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format                    = dxFmt;
    sd.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MostDetailedMip = 0;
    sd.Texture2D.MipLevels       = 1;
    ID3D11ShaderResourceView* srv = nullptr;
    if (FAILED(dev->CreateShaderResourceView(tex, &sd, &srv)) || !srv) {
        tex->Release();
        return false;
    }

    m_sceneColorCopyTex = tex;
    m_sceneColorCopySrv = srv;
    m_sceneColorCopyW   = w;
    m_sceneColorCopyH   = h;
    m_sceneColorCopyFmt = fmt;
    return true;
}

bool D3D11Overlay::EnsureLightProbeResources() {
    if (!m_device || !m_lightProbePs) return false;
    auto* dev = static_cast<ID3D11Device*>(m_device);
    for (int i = 0; i < 2; ++i) {
        if (m_lightProbeSrv[i]) continue;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = 2; // jasnosc i kierunek, kolor swiatla
        td.Height = td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
        td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ID3D11Texture2D* tex = nullptr;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex))) return false;
        ID3D11RenderTargetView* target = nullptr;
        ID3D11ShaderResourceView* view = nullptr;
        HRESULT hr = dev->CreateRenderTargetView(tex, nullptr, &target);
        if (SUCCEEDED(hr)) hr = dev->CreateShaderResourceView(tex, nullptr, &view);
        tex->Release();
        if (FAILED(hr)) {
            if (target) target->Release();
            return false;
        }
        m_lightProbeRtv[i] = target;
        m_lightProbeSrv[i] = view;
    }
    return true;
}

void* D3D11Overlay::UpdateLightProbe(void* sceneColorSrv, bool useHistory) {
    if (!sceneColorSrv || !m_context || !m_vs || !m_vertexBuffer || !EnsureLightProbeResources()) return nullptr;
    auto* ctx = static_cast<ID3D11DeviceContext*>(m_context);
    const auto write = m_lightProbeWriteIdx;
    const auto read = 1u - write;
    auto* rtv = static_cast<ID3D11RenderTargetView*>(m_lightProbeRtv[write]);
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vp{0.f, 0.f, 2.f, 1.f, 0.f, 1.f};
    ctx->RSSetViewports(1, &vp);
    FLOAT bf[4] = { 0, 0, 0, 0 };
    ctx->OMSetBlendState(static_cast<ID3D11BlendState*>(m_headBlendOpaque), bf, 0xFFFFFFFF);
    ctx->OMSetDepthStencilState(static_cast<ID3D11DepthStencilState*>(m_depthState), 0);
    ctx->RSSetState(static_cast<ID3D11RasterizerState*>(m_rasterState));
    ctx->IASetInputLayout(static_cast<ID3D11InputLayout*>(m_inputLayout));
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    QuadVertex fsQuad[6] = {
        { -1.0f,  1.0f, 0.0f, 0.0f }, {  1.0f,  1.0f, 1.0f, 0.0f }, { -1.0f, -1.0f, 0.0f, 1.0f },
        {  1.0f,  1.0f, 1.0f, 0.0f }, {  1.0f, -1.0f, 1.0f, 1.0f }, { -1.0f, -1.0f, 0.0f, 1.0f }
    };
    D3D11_MAPPED_SUBRESOURCE vmap{};
    if (FAILED(ctx->Map(static_cast<ID3D11Buffer*>(m_vertexBuffer), 0, D3D11_MAP_WRITE_DISCARD, 0, &vmap))) return nullptr;
    std::memcpy(vmap.pData, fsQuad, sizeof(fsQuad));
    ctx->Unmap(static_cast<ID3D11Buffer*>(m_vertexBuffer), 0);
    UINT stride = sizeof(QuadVertex), off = 0;
    ID3D11Buffer* vb = static_cast<ID3D11Buffer*>(m_vertexBuffer);
    ctx->IASetVertexBuffers(0, 1, &vb, &stride, &off);
    ctx->VSSetShader(static_cast<ID3D11VertexShader*>(m_vs), nullptr, 0);
    ctx->PSSetShader(static_cast<ID3D11PixelShader*>(m_lightProbePs), nullptr, 0);
    ctx->GSSetShader(nullptr, nullptr, 0);
    ID3D11ShaderResourceView* srvs[] = {
        static_cast<ID3D11ShaderResourceView*>(sceneColorSrv),
        useHistory ? static_cast<ID3D11ShaderResourceView*>(m_lightProbeSrv[read]) : nullptr,
        static_cast<ID3D11ShaderResourceView*>(m_sceneDepthCopySrv)
    };
    auto* samp = static_cast<ID3D11SamplerState*>(m_sampler);
    ctx->PSSetShaderResources(0, 3, srvs);
    ctx->PSSetSamplers(0, 1, &samp);
    ctx->Draw(6, 0);
    ID3D11ShaderResourceView* empty[3]{};
    ctx->PSSetShaderResources(0, 3, empty);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    m_lightProbeWriteIdx = read;
    return m_lightProbeSrv[write];
}

bool D3D11Overlay::Ensure3DHeadResources() {
    if (m_headReady.load(std::memory_order_acquire)) return true;
    if (!m_device || !m_context) return false;
    auto assets = GetHeadAssets();
    if (assets.mesh.size() < 20 || assets.diffuse.empty() || assets.normal.empty() ||
        std::memcmp(assets.mesh.data(), "BLK7", 4) != 0) {
        O2_LOG_WARN("D3D11Overlay: missing BLK7 resources");
        return false;
    }
    auto* dev = static_cast<ID3D11Device*>(m_device);
    auto* ctx = static_cast<ID3D11DeviceContext*>(m_context);
    uint32_t counts[4]{};
    std::memcpy(counts, assets.mesh.data()+4, sizeof(counts));
    const auto [vtxCount, opaqueIdxCount, detailIdxCount, lensIdxCount] = counts;
    size_t vtxBytes = size_t(vtxCount) * sizeof(HeadVertex);
    size_t idxBytes = (size_t(opaqueIdxCount) + detailIdxCount + lensIdxCount) * sizeof(uint32_t);
    if (!vtxCount || !opaqueIdxCount || opaqueIdxCount%3 || detailIdxCount%3 || lensIdxCount%3 ||
        20 + vtxBytes + idxBytes != assets.mesh.size()) return false;
    const auto* indices = reinterpret_cast<const uint32_t*>(assets.mesh.data()+20+vtxBytes);
    for (size_t i = 0; i < idxBytes / 4; ++i) if (indices[i] >= vtxCount) return false;

    HMODULE hComp = GetModuleHandleA("d3dcompiler_47.dll");
    if (!hComp) hComp = LoadLibraryA("d3dcompiler_47.dll");
    if (!hComp) hComp = LoadLibraryA("d3dcompiler_43.dll");
    auto fnCompile = hComp ? reinterpret_cast<FnD3DCompile>(GetProcAddress(hComp, "D3DCompile")) : nullptr;
    if (!fnCompile) return false;

    ID3DBlob* vsBlob = nullptr;
    ID3DBlob* psBlob = nullptr;
    ID3DBlob* errBlob = nullptr;
    if (FAILED(fnCompile(kHeadShaderSrc, std::strlen(kHeadShaderSrc), nullptr, nullptr, nullptr,
                         "VSMain", "vs_4_0", 0, 0, &vsBlob, &errBlob))) {
        if (errBlob) {
            O2_LOG_WARN("D3D11Overlay: Head VS compile error: %s", static_cast<const char*>(errBlob->GetBufferPointer()));
            errBlob->Release();
        }
        return false;
    }
    if (FAILED(fnCompile(kHeadShaderSrc, std::strlen(kHeadShaderSrc), nullptr, nullptr, nullptr,
                         "PSMain", "ps_4_0", 0, 0, &psBlob, &errBlob))) {
        if (errBlob) {
            O2_LOG_WARN("D3D11Overlay: Head PS compile error: %s", static_cast<const char*>(errBlob->GetBufferPointer()));
            errBlob->Release();
        }
        vsBlob->Release();
        return false;
    }

    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader*  ps = nullptr;
    dev->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs);
    dev->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps);

    D3D11_INPUT_ELEMENT_DESC ied[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "NORMAL", 0, DXGI_FORMAT_R16G16B16A16_SNORM, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TANGENT", 0, DXGI_FORMAT_R8G8B8A8_SNORM, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R16G16_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0 }
    };
    ID3D11InputLayout* il = nullptr;
    dev->CreateInputLayout(ied, 5, vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &il);
    vsBlob->Release();
    psBlob->Release();

    ID3DBlob* probeBlob = nullptr;
    if (SUCCEEDED(fnCompile(kHeadShaderSrc, std::strlen(kHeadShaderSrc), nullptr, nullptr, nullptr,
                            "PSProbe", "ps_4_0", 0, 0, &probeBlob, nullptr))) {
        ID3D11PixelShader* probe = nullptr;
        dev->CreatePixelShader(probeBlob->GetBufferPointer(), probeBlob->GetBufferSize(), nullptr, &probe);
        m_lightProbePs = probe;
        probeBlob->Release();
    }
    if (!m_lightProbePs) O2_LOG_WARN("DX11: body light probe unavailable, using neutral exposure");
    ID3DBlob* cardBlob = nullptr;
    if (SUCCEEDED(fnCompile(kHeadShaderSrc, std::strlen(kHeadShaderSrc), nullptr, nullptr, nullptr,
                            "VSCard", "vs_4_0", 0, 0, &cardBlob, nullptr))) {
        ID3D11VertexShader* card = nullptr;
        dev->CreateVertexShader(cardBlob->GetBufferPointer(), cardBlob->GetBufferSize(), nullptr, &card);
        m_cardVs = card;
        cardBlob->Release();
    }
    auto makeCopy = [&](UINT bytes) -> ID3D11Buffer* {
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = bytes;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        ID3D11Buffer* buffer = nullptr;
        dev->CreateBuffer(&desc, nullptr, &buffer);
        return buffer;
    };
    m_poseCB = makeCopy(256);
    m_viewCB = makeCopy(160);
    m_headVs = vs;
    m_headPs = ps;
    m_headIL = il;
    if (!m_headVs || !m_headPs || !m_headIL) return false;

    D3D11_BUFFER_DESC vbd{};
    vbd.ByteWidth = static_cast<UINT>(vtxBytes);
    vbd.Usage     = D3D11_USAGE_IMMUTABLE;
    vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA vsd{};
    vsd.pSysMem = assets.mesh.data()+20;
    ID3D11Buffer* vb = nullptr;
    dev->CreateBuffer(&vbd, &vsd, &vb);
    m_headVb = vb;

    D3D11_BUFFER_DESC ibd{};
    ibd.ByteWidth = static_cast<UINT>(idxBytes);
    ibd.Usage     = D3D11_USAGE_IMMUTABLE;
    ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    D3D11_SUBRESOURCE_DATA isd{};
    isd.pSysMem = indices;
    ID3D11Buffer* ib = nullptr;
    dev->CreateBuffer(&ibd, &isd, &ib);
    m_headIb = ib;
    m_headOpaqueIndexCount = opaqueIdxCount;
    m_headDetailIndexCount = detailIdxCount;
    m_lensIndexCount = lensIdxCount;

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth      = sizeof(HeadCB);
    cbd.Usage          = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ID3D11Buffer* cb = nullptr;
    dev->CreateBuffer(&cbd, nullptr, &cb);
    m_headCb = cb;

    std::vector<uint8_t> diffRgba, normRgba;
    uint32_t dw = 0, dh = 0, nw = 0, nh = 0;
    if (!DecodeImageMemoryToRGBA(assets.diffuse.data(), assets.diffuse.size(), diffRgba, dw, dh) ||
        !DecodeImageMemoryToRGBA(assets.normal.data(), assets.normal.size(), normRgba, nw, nh)) {
        O2_LOG_WARN("D3D11Overlay: nie udalo sie zdekodowac tekstur glowy 3D (GDI+)");
        return false;
    }
    if (!CreateMipmappedRGBA2D(dev, ctx, diffRgba, dw, dh, m_headDiffTex, m_headDiffSrv) ||
        !CreateMipmappedRGBA2D(dev, ctx, normRgba, nw, nh, m_headNormTex, m_headNormSrv)) {
        return false;
    }

    D3D11_SAMPLER_DESC sd{};
    sd.Filter         = D3D11_FILTER_ANISOTROPIC;
    sd.MaxAnisotropy  = 4;
    sd.AddressU       = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.AddressV       = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.AddressW       = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MaxLOD         = D3D11_FLOAT32_MAX;
    ID3D11SamplerState* hs = nullptr;
    dev->CreateSamplerState(&sd, &hs);
    m_headSampler = hs;

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode              = D3D11_FILL_SOLID;
    rd.CullMode              = D3D11_CULL_BACK;
    rd.FrontCounterClockwise = FALSE; // Zweryfikowany CW winding modelu w DX11 LH!
    rd.DepthClipEnable       = TRUE;
    ID3D11RasterizerState* hr = nullptr;
    dev->CreateRasterizerState(&rd, &hr);
    m_headRaster = hr;

    rd.CullMode = D3D11_CULL_NONE; // Dwustronne karty wlosow, brwi i rzes
    ID3D11RasterizerState* hrNc = nullptr;
    dev->CreateRasterizerState(&rd, &hrNc);
    m_headRasterNoCull = hrNc;

    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable    = TRUE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dsd.DepthFunc      = D3D11_COMPARISON_GREATER_EQUAL;
    ID3D11DepthStencilState* hds = nullptr;
    dev->CreateDepthStencilState(&dsd, &hds);
    m_headDepthState = hds;

    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable           = FALSE;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ID3D11BlendState* hbs = nullptr;
    dev->CreateBlendState(&bd, &hbs);
    m_headBlendOpaque = hbs;

    auto& rt = bd.RenderTarget[0];
    rt.BlendEnable = TRUE;
    rt.SrcBlend = D3D11_BLEND_SRC_ALPHA;
    rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    rt.SrcBlendAlpha = D3D11_BLEND_ZERO;
    rt.DestBlendAlpha = D3D11_BLEND_ONE;
    ID3D11BlendState* lensBlend = nullptr;
    dev->CreateBlendState(&bd, &lensBlend);
    m_lensBlend = lensBlend;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    ID3D11DepthStencilState* lensDepth = nullptr;
    dev->CreateDepthStencilState(&dsd, &lensDepth);
    m_lensDepth = lensDepth;

    if (m_poseCB && m_viewCB && m_drawIdxTarget1 && m_clearTarget && m_headVb && m_headIb && m_headCb && m_headDiffSrv && m_headNormSrv &&
        m_headSampler && m_headRaster && m_headRasterNoCull && m_headDepthState && m_headBlendOpaque && m_lensBlend && m_lensDepth) {
        m_headReady.store(true, std::memory_order_release);
        O2_LOG_INFO("D3D11Overlay: BlakeCleanV6 BLK7, %u vertices, %u solid + %u detail + %u glass triangles, skin=%ux%u normal=%ux%u",
                    vtxCount, opaqueIdxCount/3, detailIdxCount/3, lensIdxCount/3, dw, dh, nw, nh);
        return true;
    }
    return false;
}

bool D3D11Overlay::EnsureResources(void* pSwapChain) {
    auto* sc = static_cast<IDXGISwapChain*>(pSwapChain);
    if (!sc) return false;

    if (m_swapChain != pSwapChain) {
        ReleaseAllD3D();
        m_swapChain = pSwapChain;
    }

    if (!m_device) {
        ID3D11Device* dev = nullptr;
        if (FAILED(sc->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&dev))) || !dev) {
            return false;
        }
        ID3D11DeviceContext* ctx = nullptr;
        dev->GetImmediateContext(&ctx);
        if (!ctx) { dev->Release(); return false; }
        m_device  = dev;
        m_context = ctx;

        InstallContextDepthHooks(ctx);

        HMODULE hComp = GetModuleHandleA("d3dcompiler_47.dll");
        if (!hComp) hComp = LoadLibraryA("d3dcompiler_47.dll");
        if (!hComp) hComp = LoadLibraryA("d3dcompiler_43.dll");
        auto fnCompile = hComp ? reinterpret_cast<FnD3DCompile>(GetProcAddress(hComp, "D3DCompile")) : nullptr;
        if (!fnCompile) {
            O2_LOG_WARN("D3D11Overlay: brak d3dcompiler_47.dll/43.dll");
            ReleaseAllD3D();
            return false;
        }

        ID3DBlob* vsBlob = nullptr;
        ID3DBlob* psBlob = nullptr;
        if (FAILED(fnCompile(kOverlayShaderSrc, std::strlen(kOverlayShaderSrc), nullptr, nullptr, nullptr,
                             "VSMain", "vs_4_0", 0, 0, &vsBlob, nullptr)) ||
            FAILED(fnCompile(kOverlayShaderSrc, std::strlen(kOverlayShaderSrc), nullptr, nullptr, nullptr,
                             "PSMain", "ps_4_0", 0, 0, &psBlob, nullptr))) {
            if (vsBlob) vsBlob->Release();
            if (psBlob) psBlob->Release();
            ReleaseAllD3D();
            return false;
        }

        ID3D11VertexShader* vs = nullptr;
        ID3D11PixelShader*  ps = nullptr;
        dev->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs);
        dev->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps);

        D3D11_INPUT_ELEMENT_DESC ied[2]{};
        ied[0] = { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 };
        ied[1] = { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 };
        ID3D11InputLayout* il = nullptr;
        dev->CreateInputLayout(ied, 2, vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &il);
        vsBlob->Release();
        psBlob->Release();
        m_vs = vs; m_ps = ps; m_inputLayout = il;

        D3D11_SAMPLER_DESC sampDesc{};
        sampDesc.Filter         = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sampDesc.AddressU       = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampDesc.AddressV       = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampDesc.AddressW       = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sampDesc.MaxLOD         = D3D11_FLOAT32_MAX;
        ID3D11SamplerState* samp = nullptr;
        dev->CreateSamplerState(&sampDesc, &samp);
        m_sampler = samp;

        D3D11_BLEND_DESC bd{};
        bd.RenderTarget[0].BlendEnable           = TRUE;
        bd.RenderTarget[0].SrcBlend              = D3D11_BLEND_SRC_ALPHA;
        bd.RenderTarget[0].DestBlend             = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].BlendOp               = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].SrcBlendAlpha         = D3D11_BLEND_ONE;
        bd.RenderTarget[0].DestBlendAlpha        = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].BlendOpAlpha          = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        ID3D11BlendState* bs = nullptr;
        dev->CreateBlendState(&bd, &bs);
        m_blendState = bs;

        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode        = D3D11_FILL_SOLID;
        rd.CullMode        = D3D11_CULL_NONE;
        rd.DepthClipEnable = FALSE;
        ID3D11RasterizerState* rs = nullptr;
        dev->CreateRasterizerState(&rd, &rs);
        m_rasterState = rs;

        D3D11_DEPTH_STENCIL_DESC dsd{};
        dsd.DepthEnable    = FALSE;
        dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        ID3D11DepthStencilState* ds = nullptr;
        dev->CreateDepthStencilState(&dsd, &ds);
        m_depthState = ds;

        D3D11_BUFFER_DESC vbd{};
        vbd.ByteWidth      = sizeof(QuadVertex) * 6;
        vbd.Usage          = D3D11_USAGE_DYNAMIC;
        vbd.BindFlags      = D3D11_BIND_VERTEX_BUFFER;
        vbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        ID3D11Buffer* vb = nullptr;
        dev->CreateBuffer(&vbd, nullptr, &vb);
        m_vertexBuffer = vb;

        CreateDynamicRGBA2D(dev, kCardW, kCardH, m_cardTexture, m_cardSrv);
        CreateDynamicRGBA2D(dev, kTopW,  kTopH,  m_topTex,      m_topSrv);
        CreateDynamicRGBA2D(dev, kChatW, kChatH, m_chatTex,     m_chatSrv);
        for (auto& marker : m_markers) {
            CreateDynamicRGBA2D(dev, kMarkerW, kMarkerH, marker.tex, marker.srv);
            marker.rgba.assign(static_cast<size_t>(kMarkerW) * kMarkerH * 4, 0);
            marker.lastSig.clear();
        }

        m_cardRgba.assign(static_cast<size_t>(kCardW) * kCardH * 4, 0);
        m_topRgba.assign(static_cast<size_t>(kTopW) * kTopH * 4, 0);
        m_chatRgba.assign(static_cast<size_t>(kChatW) * kChatH * 4, 0);
        m_lastCardSig.clear();
        m_lastTopSig.clear();
        m_lastChatSig.clear();

        Ensure3DHeadResources();
    }

    if (!m_rtv) {
        ID3D11Texture2D* backBuf = nullptr;
        if (SUCCEEDED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&backBuf))) && backBuf) {
            D3D11_TEXTURE2D_DESC bbd{};
            backBuf->GetDesc(&bbd);
            m_rtWidth  = bbd.Width;
            m_rtHeight = bbd.Height;
            ID3D11RenderTargetView* rtv = nullptr;
            static_cast<ID3D11Device*>(m_device)->CreateRenderTargetView(backBuf, nullptr, &rtv);
            m_rtv = rtv;
            backBuf->Release();
        }
    }

    if (m_rtv && !m_headDsv && m_rtWidth > 0 && m_rtHeight > 0) {
        auto* dev = static_cast<ID3D11Device*>(m_device);
        D3D11_TEXTURE2D_DESC dd{};
        dd.Width            = m_rtWidth;
        dd.Height           = m_rtHeight;
        dd.MipLevels        = 1;
        dd.ArraySize        = 1;
        dd.Format           = DXGI_FORMAT_D24_UNORM_S8_UINT;
        dd.SampleDesc.Count = 1;
        dd.Usage            = D3D11_USAGE_DEFAULT;
        dd.BindFlags        = D3D11_BIND_DEPTH_STENCIL;
        ID3D11Texture2D* dtex = nullptr;
        if (SUCCEEDED(dev->CreateTexture2D(&dd, nullptr, &dtex)) && dtex) {
            ID3D11DepthStencilView* dsv = nullptr;
            if (SUCCEEDED(dev->CreateDepthStencilView(dtex, nullptr, &dsv)) && dsv) {
                m_headDepthTex = dtex;
                m_headDsv      = dsv;
            } else {
                dtex->Release();
            }
        }
    }

    return (m_device && m_context && m_rtv && m_vs && m_ps && m_inputLayout &&
            m_sampler && m_blendState && m_rasterState && m_depthState &&
            m_vertexBuffer && m_cardTexture && m_cardSrv && m_topTex && m_topSrv &&
            m_chatTex && m_chatSrv);
}

void D3D11Overlay::UploadDynamicTexture(void* texPtr, const std::vector<uint8_t>& rgba,
                                        uint32_t w, uint32_t h, bool& dirtyFlag) {
    if (!dirtyFlag || !m_context || !texPtr) return;
    auto* ctx = static_cast<ID3D11DeviceContext*>(m_context);
    auto* tex = static_cast<ID3D11Texture2D*>(texPtr);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(ctx->Map(tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        const uint8_t* src = rgba.data();
        uint8_t* dst = static_cast<uint8_t*>(mapped.pData);
        const size_t rowBytes = static_cast<size_t>(w) * 4;
        for (uint32_t y = 0; y < h; ++y) {
            std::memcpy(dst + y * mapped.RowPitch, src + y * rowBytes, rowBytes);
        }
        ctx->Unmap(tex, 0);
        dirtyFlag = false;
    }
}

void D3D11Overlay::DrawTexturedQuad(void* srvPtr, float x0, float y0, float x1, float y1, float uMax, float vMax) {
    if (!srvPtr || !m_context || !m_vertexBuffer || m_rtWidth == 0 || m_rtHeight == 0) return;
    auto* ctx = static_cast<ID3D11DeviceContext*>(m_context);
    auto toNdcX = [&](float x) { return (x / static_cast<float>(m_rtWidth)) * 2.0f - 1.0f; };
    auto toNdcY = [&](float y) { return 1.0f - (y / static_cast<float>(m_rtHeight)) * 2.0f; };

    QuadVertex verts[6] = {
        { toNdcX(x0), toNdcY(y0), 0.0f, 0.0f },
        { toNdcX(x1), toNdcY(y0), uMax, 0.0f },
        { toNdcX(x0), toNdcY(y1), 0.0f, vMax },
        { toNdcX(x1), toNdcY(y0), uMax, 0.0f },
        { toNdcX(x1), toNdcY(y1), uMax, vMax },
        { toNdcX(x0), toNdcY(y1), 0.0f, vMax }
    };

    D3D11_MAPPED_SUBRESOURCE vmap{};
    if (FAILED(ctx->Map(static_cast<ID3D11Buffer*>(m_vertexBuffer), 0, D3D11_MAP_WRITE_DISCARD, 0, &vmap))) return;
    std::memcpy(vmap.pData, verts, sizeof(verts));
    ctx->Unmap(static_cast<ID3D11Buffer*>(m_vertexBuffer), 0);

    ID3D11ShaderResourceView* srv = static_cast<ID3D11ShaderResourceView*>(srvPtr);
    ctx->PSSetShaderResources(0, 1, &srv);
    ctx->Draw(6, 0);
}

bool D3D11Overlay::Render3DHead(const Head3DOverlayData& h, void* pSwapChain, bool protectText) {
    if (!m_gpuHeadCapturedThisFrame || !m_headDsv || !m_rtv || !m_gameDepthTex || !m_sceneDepthCopySrv) return false;
    auto* ctx = static_cast<ID3D11DeviceContext*>(m_context);
    if (!m_hasDepthSnapshot) CaptureSceneDepthSnapshot(ctx, m_gameDepthTex);
    if (!m_hasDepthSnapshot) return false;
    auto* sceneDepthSrv = static_cast<ID3D11ShaderResourceView*>(m_sceneDepthCopySrv);

    // Scene color and depth belong to the same frame as the captured head pose.
    ID3D11ShaderResourceView* sceneColorSrv = nullptr;
    if (pSwapChain) {
        ID3D11Texture2D* backBuf = nullptr;
        if (SUCCEEDED(static_cast<IDXGISwapChain*>(pSwapChain)->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                                                          reinterpret_cast<void**>(&backBuf))) && backBuf) {
            D3D11_TEXTURE2D_DESC bd{};
            backBuf->GetDesc(&bd);
            if (bd.SampleDesc.Count == 1 && EnsureSceneColorCopy(backBuf, bd.Width, bd.Height, static_cast<int>(bd.Format))) {
                ctx->CopyResource(static_cast<ID3D11Texture2D*>(m_sceneColorCopyTex), backBuf);
                sceneColorSrv = static_cast<ID3D11ShaderResourceView*>(m_sceneColorCopySrv);
            }
            backBuf->Release();
        }
    }

    const uint64_t now = GetTickCount64();
    const auto ageMs = now - m_lastLightTickMs;
    const bool useHistory = m_lastLightTickMs && ageMs < 250 && m_lightEpoch == m_captureEpoch;
    const float dtMs = std::clamp(float(ageMs), 1.f, 100.f);
    const float targetNv = h.localNightVision ? 1.f : 0.f;
    // A mode change is a short exposure ramp. A new puppet or swap chain
    // starts directly at the current mode, never at the previous level's mix.
    m_nightVisionMix = useHistory ? std::lerp(m_nightVisionMix, targetNv, 1.f - std::exp(-.027f * dtMs)) : targetNv;
    if (std::fabs(m_nightVisionMix - targetNv) < .002f) m_nightVisionMix = targetNv;
    HeadCB cb{};
    cb.collar = m_capturedCollar;
    cb.params[0] = h.headScale;
    cb.params[1] = m_nightVisionMix;
    cb.params[2] = h.localCamRaised ? 1.f : 0.f;
    cb.params[3] = h.modelSize;
    cb.screen[0] = 1.f / m_rtWidth;
    cb.screen[1] = 1.f / m_rtHeight;
    cb.screen[2] = float(m_sceneDepthCopyW);
    cb.screen[3] = float(m_sceneDepthCopyH);
    std::memcpy(cb.rect, m_viewRect, sizeof(cb.rect));
    cb.lighting[1] = protectText && sceneColorSrv ? 1.f : 0.f;
    cb.lighting[0] = 1.f - std::exp(-.021f * dtMs);
    cb.lighting[2] = std::isfinite(h.pitch) ? std::clamp(h.pitch, -.7f, .7f) : 0.f;
    D3D11_MAPPED_SUBRESOURCE cmap{};
    if (FAILED(ctx->Map(static_cast<ID3D11Buffer*>(m_headCb), 0, D3D11_MAP_WRITE_DISCARD, 0, &cmap))) return false;
    std::memcpy(cmap.pData, &cb, sizeof(cb));
    ctx->Unmap(static_cast<ID3D11Buffer*>(m_headCb), 0);
    ID3D11Buffer* cbs[] = { static_cast<ID3D11Buffer*>(m_headCb), static_cast<ID3D11Buffer*>(m_poseCB),
                            static_cast<ID3D11Buffer*>(m_viewCB) };
    ctx->PSSetConstantBuffers(0, 3, cbs);
    auto* probe = static_cast<ID3D11ShaderResourceView*>(UpdateLightProbe(sceneColorSrv, useHistory));
    m_lastLightTickMs = probe ? now : 0;
    m_lightEpoch = m_captureEpoch;

    auto* rtv = static_cast<ID3D11RenderTargetView*>(m_rtv);
    auto* dsv = static_cast<ID3D11DepthStencilView*>(m_headDsv);
    ctx->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH, 0.0f, 0);
    ctx->OMSetRenderTargets(1, &rtv, dsv);

    D3D11_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(m_rtWidth), static_cast<float>(m_rtHeight), 0.0f, 1.0f };
    ctx->RSSetViewports(1, &vp);
    FLOAT bf[4] = { 0, 0, 0, 0 };
    ctx->OMSetBlendState(static_cast<ID3D11BlendState*>(m_headBlendOpaque), bf, 0xFFFFFFFF);
    ctx->OMSetDepthStencilState(static_cast<ID3D11DepthStencilState*>(m_headDepthState), 0);
    ctx->RSSetState(static_cast<ID3D11RasterizerState*>(m_headRaster));
    ctx->IASetInputLayout(static_cast<ID3D11InputLayout*>(m_headIL));
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    UINT stride = sizeof(HeadVertex), off = 0;
    ID3D11Buffer* vb = static_cast<ID3D11Buffer*>(m_headVb);
    ctx->IASetVertexBuffers(0, 1, &vb, &stride, &off);
    ctx->IASetIndexBuffer(static_cast<ID3D11Buffer*>(m_headIb), DXGI_FORMAT_R32_UINT, 0);

    ctx->VSSetShader(static_cast<ID3D11VertexShader*>(m_headVs), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 3, cbs);
    ctx->PSSetShader(static_cast<ID3D11PixelShader*>(m_headPs), nullptr, 0);
    ctx->PSSetConstantBuffers(0, 3, cbs);
    ctx->GSSetShader(nullptr, nullptr, 0);

    ID3D11ShaderResourceView* srvs[5] = {
        static_cast<ID3D11ShaderResourceView*>(m_headDiffSrv),
        static_cast<ID3D11ShaderResourceView*>(m_headNormSrv),
        sceneDepthSrv,
        probe,
        protectText ? sceneColorSrv : nullptr
    };
    ID3D11SamplerState* hsamp = static_cast<ID3D11SamplerState*>(m_headSampler);
    ctx->PSSetShaderResources(0, 5, srvs);
    ctx->PSSetSamplers(0, 1, &hsamp);

    if (++m_drawnHeads == 1) {
        O2_LOG_INFO("D3D11Overlay: GPU head, viewport %.0fx%.0f depth %ux%u output %ux%u body %.2f head %.2f",
                    m_viewRect[2], m_viewRect[3], m_sceneDepthCopyW, m_sceneDepthCopyH, m_rtWidth, m_rtHeight, h.headScale, h.modelSize);
    }

    if (m_headOpaqueIndexCount > 0) {
        ctx->RSSetState(static_cast<ID3D11RasterizerState*>(m_headRaster));
        ctx->DrawIndexed(m_headOpaqueIndexCount, 0, 0);
    }
    if (m_headDetailIndexCount > 0) {
        ctx->RSSetState(static_cast<ID3D11RasterizerState*>(m_headRasterNoCull));
        ctx->DrawIndexed(m_headDetailIndexCount, m_headOpaqueIndexCount, 0);
    }
    if (m_lensIndexCount) {
        ctx->RSSetState(static_cast<ID3D11RasterizerState*>(m_headRasterNoCull));
        ctx->OMSetBlendState(static_cast<ID3D11BlendState*>(m_lensBlend), bf, 0xFFFFFFFF);
        ctx->OMSetDepthStencilState(static_cast<ID3D11DepthStencilState*>(m_lensDepth), 0);
        ctx->DrawIndexed(m_lensIndexCount, m_headOpaqueIndexCount + m_headDetailIndexCount, 0);
    }

    ID3D11ShaderResourceView* nullSrvs[5]{};
    ctx->PSSetShaderResources(0, 5, nullSrvs);
    return true;
}

// =================================================================================================
// 1. WIZYTOWKA 2x RETINA NAD GRACZEM (560x84 -> zyletowa ostrosc + naprawione uMax bez ucinania!)
// =================================================================================================
void D3D11Overlay::RebuildCardBitmapIfNeeded(const NameplateOverlayData& d) {
    uint32_t avGen = 0, avW = 0, avH = 0;
    std::vector<uint8_t> avCopy;
    int hpPct = static_cast<int>(std::clamp(d.hpRatio * 100.0f, 0.0f, 100.0f));
    int spkLvl = d.isSpeaking ? (1 + static_cast<int>(std::clamp(d.speakLevel * 3.0f, 0.0f, 2.9f))) : 0;
    {
        std::lock_guard<std::mutex> lock(m_dataMutex);
        avGen = m_avatarGen;
        char sigBuf[512]{};
        std::snprintf(sigBuf, sizeof(sigBuf), "%s|%s|%d|%d|%u|%d",
                      d.playerName.c_str(), d.subLine.c_str(), hpPct, spkLvl, avGen, d.onScreen ? 1 : 0);
        if (m_lastCardSig == sigBuf) return;
        m_lastCardSig = sigBuf;
        if (!m_avatarRgba.empty()) {
            avW = m_avatarW; avH = m_avatarH;
            avCopy = m_avatarRgba;
        }
    }

    std::fill(m_cardRgba.begin(), m_cardRgba.end(), 0);

    // 2x Retina layout (wszystkie wartosci w 2x pikselach -> wyswietlane w 0.5x skali logicznej!)
    const int padL    = 14;
    const int avSize  = 56;
    const int textX   = padL + avSize + 14;
    const int eqSpace = d.isSpeaking ? 36 : 0;
    const int maxTxtW = static_cast<int>(kCardW) - textX - 20;

    std::string dispName = d.onScreen ? d.playerName : (">> " + d.playerName);
    int nameW = std::min(maxTxtW - eqSpace, MeasureTrueTypeWidth(dispName, L"Georgia", 28, FW_BOLD));
    int subW  = std::min(maxTxtW, MeasureTrueTypeWidth(d.subLine, L"Segoe UI", 19, FW_SEMIBOLD));

    int neededW = textX + std::max({ nameW + eqSpace, subW, 172 }) + 22;
    m_drawnCardW = static_cast<uint32_t>(std::clamp(neededW, 250, static_cast<int>(kCardW)));

    // 1. Ciemna szklana karta (obsydian + szmaragdowy blask gdy mowi, zloty gdy poza ekranem)
    uint8_t br = d.isSpeaking ? 88 : (d.onScreen ? 92 : 210);
    uint8_t bg = d.isSpeaking ? 255 : (d.onScreen ? 175 : 178);
    uint8_t bb = d.isSpeaking ? 158 : (d.onScreen ? 136 : 92);
    uint8_t ba = d.isSpeaking ? 240 : 145;
    FillRoundedRectGrad(m_cardRgba, kCardW, kCardH, 2, 2, static_cast<int>(m_drawnCardW) - 4, kCardH - 4, 14,
                        12, 18, 16, 212, 6, 10, 9, 224, br, bg, bb, ba, 2.2f);

    // Lewy pasek akcentu (subtelny glow statusu)
    FillRoundedRect(m_cardRgba, kCardW, kCardH, 4, 12, 5, kCardH - 24, 3,
                    br, bg, bb, d.isSpeaking ? 255 : 210, 0, 0, 0, 0);

    // 2. Zdjecie profilowe ze Steama (56x56 @ 2x Retina) po LEWEJ stronie nicku
    int avX = padL, avY = (static_cast<int>(kCardH) - avSize) / 2;
    FillRoundedRect(m_cardRgba, kCardW, kCardH, avX - 2, avY - 2, avSize + 4, avSize + 4, 10,
                    18, 28, 24, 240, br, bg, bb, d.isSpeaking ? 255 : 195, 2.0f);
    if (!avCopy.empty() && avW > 0 && avH > 0) {
        BlitAvatarRounded(m_cardRgba, kCardW, kCardH, avX, avY, avSize, 8, avCopy, avW, avH);
    } else {
        FillRoundedRectGrad(m_cardRgba, kCardW, kCardH, avX, avY, avSize, avSize, 8,
                            26, 62, 46, 240, 14, 34, 26, 245, 92, 178, 134, 180, 1.5f);
        std::string init = d.playerName.empty() ? "?" : d.playerName.substr(0, text::Utf8First(d.playerName));
        int iw = MeasureTrueTypeWidth(init, L"Georgia", 30, FW_BOLD);
        DrawStyledTrueTypeText(m_cardRgba, kCardW, kCardH, avX + (avSize - iw) / 2, avY + 11, 38, 42,
                               init, L"Georgia", 30, FW_BOLD, false, 226, 255, 238, 255, true);
    }

    // 3. Stylowy nick gracza (Georgia Bold 28px) + czytelna podlinia (Segoe UI 19px)
    int actualNameW = DrawStyledTrueTypeText(
        m_cardRgba, kCardW, kCardH, textX, 8, maxTxtW - eqSpace, 36,
        dispName, L"Georgia", 28, FW_BOLD, false,
        d.onScreen ? 246 : 255, d.onScreen ? 252 : 228, d.onScreen ? 248 : 138, 255, true);
    DrawStyledTrueTypeText(
        m_cardRgba, kCardW, kCardH, textX, 40, maxTxtW, 26,
        d.subLine, L"Segoe UI", 19, FW_SEMIBOLD, false,
        166, 218, 190, 235, true);

    // 4. Animowany 3-slupkowy equalizer Proximity Voice Chat po prawej stronie nicku
    if (d.isSpeaking) {
        int vx = textX + actualNameW + 12;
        int vy = 14;
        int bars = std::clamp(spkLvl, 1, 3);
        for (int i = 0; i < 3; ++i) {
            int bh = 8 + i * 6;
            int by = vy + (20 - bh) / 2;
            uint8_t aBar = (i < bars) ? 255 : 70;
            FillRoundedRect(m_cardRgba, kCardW, kCardH, vx + i * 8, by, 5, bh, 2,
                            92, 255, 158, aBar, 0, 0, 0, 0);
        }
    }

    // 5. Gładki pasek zdrowia (6px @ 2x -> 3px logiczne)
    int barX = textX;
    int barY = static_cast<int>(kCardH) - 14;
    int barW = static_cast<int>(m_drawnCardW) - textX - 18;
    FillRoundedRect(m_cardRgba, kCardW, kCardH, barX, barY, barW, 6, 3, 46, 20, 22, 205, 0, 0, 0, 0);
    int fillW = std::max(0, static_cast<int>(std::round(static_cast<float>(barW) * std::clamp(d.hpRatio, 0.0f, 1.0f))));
    if (fillW >= 4) {
        uint8_t hr0 = (d.hpRatio > 0.55f) ? 62  : ((d.hpRatio > 0.25f) ? 245 : 235);
        uint8_t hg0 = (d.hpRatio > 0.55f) ? 215 : ((d.hpRatio > 0.25f) ? 170 : 62);
        uint8_t hb0 = (d.hpRatio > 0.55f) ? 128 : 58;
        uint8_t hr1 = (d.hpRatio > 0.55f) ? 115 : ((d.hpRatio > 0.25f) ? 255 : 255);
        uint8_t hg1 = (d.hpRatio > 0.55f) ? 252 : ((d.hpRatio > 0.25f) ? 210 : 95);
        uint8_t hb1 = (d.hpRatio > 0.55f) ? 168 : 85;
        FillRoundedRectGrad(m_cardRgba, kCardW, kCardH, barX, barY, fillW, 6, 3,
                            hr0, hg0, hb0, 245, hr1, hg1, hb1, 250, 0, 0, 0, 0, 0.0f, true);
    }

    m_cardDirty = true;
}

// =================================================================================================
// 2. GORNY LEWY PASEK STATUSU + LIVE MIC 3D + TOAST (2x Retina AAA Mod HUD!)
// =================================================================================================
void D3D11Overlay::RebuildTopBarIfNeeded(const HudUiOverlayData& ui) {
    uint32_t avGen = 0, avW = 0, avH = 0;
    std::vector<uint8_t> avCopy;
    int micBars = ui.localSpeaking ? std::clamp(static_cast<int>(std::round(ui.localMicLevel * 5.0f)), 1, 5) : 0;
    {
        std::lock_guard<std::mutex> lock(m_dataMutex);
        avGen = m_avatarGen;
        char sig[512]{};
        std::snprintf(sig, sizeof(sig), "%d|%u|%s|%s|%d|%d|%d|%d|%u|%s", IsPolish() ? 1 : 0,
                      ui.statusKind, ui.roleBadge.c_str(), ui.statusPrimary.c_str(),
                      ui.isConnected ? 1 : 0, ui.voiceMode, micBars,
                      ui.hasToast ? 1 : 0, avGen, ui.hasToast ? ui.toastMsg.c_str() : "");
        if (m_lastTopSig == sig) return;
        m_lastTopSig = sig;
        if (ui.isConnected && !m_avatarRgba.empty()) {
            avW = m_avatarW; avH = m_avatarH;
            avCopy = m_avatarRgba;
        }
    }

    std::fill(m_topRgba.begin(), m_topRgba.end(), 0);

    // Kolor akcentu wg stanu polaczenia (szmaragd = polaczono, blekit = lobby, bursztyn = laczenie, stal = gotowy)
    uint8_t acR = 128, acG = 192, acB = 158;
    if (ui.statusKind == 1)      { acR = 72;  acG = 238; acB = 148; }
    else if (ui.statusKind == 2) { acR = 88;  acG = 205; acB = 255; }
    else if (ui.statusKind == 3) { acR = 250; acG = 198; acB = 82;  }

    const int barH = 68; // 34px logiczne!

    // Dokladny pomiar szerokosci wszystkich elementow paska (ZERO ucinania na prawej krawedzi!)
    int roleW       = MeasureTrueTypeWidth(ui.roleBadge, L"Segoe UI", 19, FW_BOLD);
    int roleChipW   = roleW + 24;
    int primW       = std::min(340, MeasureTrueTypeWidth(ui.statusPrimary, ui.isConnected ? L"Georgia" : L"Segoe UI",
                                                         ui.isConnected ? 24 : 21, FW_BOLD));
    int miniAvSpace = (ui.isConnected && !avCopy.empty()) ? 46 : 0;

    std::string micLbl = (ui.voiceMode == 0) ? "Mic" : ((ui.voiceMode == 1) ? "Auto" : "Mute");
    int hintsW = 18 + 2 + 16 + MeasureKeycapHintWidth("F1", "Menu", 2);
    if (ui.isConnected) {
        hintsW += 16 + MeasureKeycapHintWidth("V", micLbl, 2)
                + 16 + MeasureKeycapHintWidth("F6", "TP", 2);
    } else {
        hintsW += 16 + MeasureKeycapHintWidth("T", Tr("Czat", "Chat"), 2);
    }

    int curX = 40;
    int pillW = std::clamp(curX + roleChipW + 14 + miniAvSpace + primW + hintsW + 24, 420, 888);

    // 1. Tlo glownej pigulki statusu (ciemne szklo + subtelna ramka + swiecacy pasek po lewej)
    FillRoundedRectGrad(m_topRgba, kTopW, kTopH, 2, 2, pillW, barH, 14,
                        11, 17, 15, 212, 6, 10, 9, 224,
                        acR, acG, acB, 115, 2.0f);
    FillRoundedRect(m_topRgba, kTopW, kTopH, 4, 14, 6, barH - 28, 3,
                    acR, acG, acB, 235, 0, 0, 0, 0);

    // Swiecaca kropka statusu
    FillCircleAA(m_topRgba, kTopW, kTopH, 24.0f, 36.0f, 8.0f, acR, acG, acB, 65);
    FillCircleAA(m_topRgba, kTopW, kTopH, 24.0f, 36.0f, 4.5f, acR, acG, acB, 250);
    curX = 40;

    // Chip roli (np. STEAM HOST / KLIENT / CO-OP)
    FillRoundedRect(m_topRgba, kTopW, kTopH, curX, 16, roleChipW, 38, 8,
                    acR / 5, acG / 5, acB / 5, 225, acR, acG, acB, 175, 1.6f);
    DrawStyledTrueTypeText(m_topRgba, kTopW, kTopH, curX + 12, 24, roleW + 8, 28,
                           ui.roleBadge, L"Segoe UI", 19, FW_BOLD, false,
                           static_cast<uint8_t>(std::min(255, acR + 55)),
                           static_cast<uint8_t>(std::min(255, acG + 35)),
                           static_cast<uint8_t>(std::min(255, acB + 45)), 255, false);
    curX += roleChipW + 14;

    // Mini awatar Steam partnera (gdy polaczono!)
    if (ui.isConnected && !avCopy.empty() && avW > 0 && avH > 0) {
        FillRoundedRect(m_topRgba, kTopW, kTopH, curX - 2, 15, 40, 40, 8, 16, 24, 20, 235, acR, acG, acB, 180, 1.5f);
        BlitAvatarRounded(m_topRgba, kTopW, kTopH, curX, 17, 36, 6, avCopy, avW, avH);
        curX += 46;
    }

    // Nick partnera lub komunikat statusu
    int drawnPrimW = DrawStyledTrueTypeText(
        m_topRgba, kTopW, kTopH, curX, ui.isConnected ? 20 : 22, 340, 34,
        ui.statusPrimary, ui.isConnected ? L"Georgia" : L"Segoe UI",
        ui.isConnected ? 24 : 21, FW_BOLD, false, 244, 252, 248, 255, true);
    curX += drawnPrimW + 18;

    // Pionowy separator
    FillRoundedRect(m_topRgba, kTopW, kTopH, curX, 18, 2, 36, 1, 130, 175, 152, 75, 0, 0, 0, 0);
    curX += 16;

    // Eleganckie keycapy skrotow klawiszowych
    curX += DrawKeycapHint(m_topRgba, kTopW, kTopH, curX, 16, "F1", "Menu", 2) + 16;
    if (ui.isConnected) {
        curX += DrawKeycapHint(m_topRgba, kTopW, kTopH, curX, 16, "V", micLbl, 2) + 16;
        curX += DrawKeycapHint(m_topRgba, kTopW, kTopH, curX, 16, "F6", "TP", 2);
    } else {
        curX += DrawKeycapHint(m_topRgba, kTopW, kTopH, curX, 16, "T", Tr("Czat", "Chat"), 2);
    }

    int totalW = std::max(pillW + 4, curX + 20);
    int totalH = barH + 8;

    // 2. Swiecaca pigulka LIVE MIC 3D obok paska statusu gdy gracz mowi!
    if (ui.isConnected && ui.localSpeaking) {
        int mx = pillW + 16;
        int mw = 216;
        if (mx + mw <= static_cast<int>(kTopW)) {
            FillRoundedRectGrad(m_topRgba, kTopW, kTopH, mx, 2, mw, barH, 14,
                                14, 58, 34, 232, 8, 36, 22, 238,
                                88, 255, 158, 235, 2.2f);
            FillCircleAA(m_topRgba, kTopW, kTopH, static_cast<float>(mx + 22), 36.0f, 8.5f, 92, 255, 158, 95);
            FillCircleAA(m_topRgba, kTopW, kTopH, static_cast<float>(mx + 22), 36.0f, 5.0f, 120, 255, 175, 255);
            DrawStyledTrueTypeText(m_topRgba, kTopW, kTopH, mx + 36, 22, 100, 30,
                                   "MIC 3D", L"Segoe UI", 22, FW_BOLD, false, 228, 255, 238, 255, true);
            int bx0 = mx + 134;
            for (int i = 0; i < 5; ++i) {
                int bh = 10 + i * 5;
                int by = 36 - bh / 2;
                uint8_t ba = (i < micBars) ? 255 : 65;
                FillRoundedRect(m_topRgba, kTopW, kTopH, bx0 + i * 12, by, 7, bh, 3,
                                110, 255, 168, ba, 0, 0, 0, 0);
            }
            totalW = std::max(totalW, mx + mw + 4);
        }
    }

    // 3. Elegancki baner Toast pod paskiem statusu
    if (ui.hasToast && !ui.toastMsg.empty()) {
        int tw = std::clamp(MeasureTrueTypeWidth(ui.toastMsg, L"Segoe UI", 21, FW_SEMIBOLD) + 52, 240, static_cast<int>(kTopW) - 8);
        int ty = barH + 16;
        int th = 54;
        FillRoundedRectGrad(m_topRgba, kTopW, kTopH, 2, ty, tw, th, 11,
                            14, 38, 26, 222, 9, 24, 17, 232,
                            86, 235, 148, 170, 1.8f);
        FillRoundedRect(m_topRgba, kTopW, kTopH, 4, ty + 10, 6, th - 20, 3, 90, 250, 155, 240, 0, 0, 0, 0);
        DrawStyledTrueTypeText(m_topRgba, kTopW, kTopH, 24, ty + 15, tw - 36, 32,
                               ui.toastMsg, L"Segoe UI", 21, FW_SEMIBOLD, false, 220, 255, 232, 255, true);
        totalW = std::max(totalW, tw + 6);
        totalH = ty + th + 6;
    }

    m_drawnTopW = static_cast<uint32_t>(std::clamp(totalW, 200, static_cast<int>(kTopW)));
    m_drawnTopH = static_cast<uint32_t>(std::clamp(totalH, 74,  static_cast<int>(kTopH)));
    m_topDirty  = true;
}

// =================================================================================================
// 3. CZAT (LEWY DOLNY ROG - ELEGANCKIE DYMKI + POLE WPISYWANIA)
// =================================================================================================
void D3D11Overlay::RebuildChatIfNeeded(const HudUiOverlayData& ui) {
    std::string sig;
    sig += ui.chatTyping ? "1|" : "0|";
    sig += IsPolish() ? "pl|" : "en|";
    sig += ui.chatBuf + "|";
    for (const auto& l : ui.chatLines) sig += l + "\n";
    if (m_lastChatSig == sig) return;
    m_lastChatSig = sig;

    std::fill(m_chatRgba.begin(), m_chatRgba.end(), 0);
    if (ui.chatLines.empty() && !ui.chatTyping) {
        m_drawnChatH = 0;
        m_chatDirty  = true;
        return;
    }

    int y = 4;
    size_t maxLines = std::min<size_t>(ui.chatLines.size(), 7);
    for (size_t i = 0; i < maxLines; ++i) {
        const std::string& line = ui.chatLines[ui.chatLines.size() - maxLines + i];
        int lw = std::clamp(MeasureTrueTypeWidth(line, L"Segoe UI", 14, FW_SEMIBOLD) + 28, 120, static_cast<int>(kChatW) - 8);
        FillRoundedRectGrad(m_chatRgba, kChatW, kChatH, 2, y, lw, 26, 7,
                            10, 15, 14, 190, 7, 11, 10, 204,
                            78, 130, 104, 85, 1.2f);
        size_t colon = line.find(':');
        if (colon != std::string::npos && colon > 0 && colon < 28) {
            std::string prefix = line.substr(0, colon + 1);
            std::string rest   = line.substr(colon + 1);
            bool isSys = (prefix == "SYSTEM:");
            int pw = DrawStyledTrueTypeText(m_chatRgba, kChatW, kChatH, 12, y + 4, lw - 20, 20,
                                            prefix, L"Segoe UI", 14, FW_BOLD, false,
                                            isSys ? 255 : 108, isSys ? 210 : 245, isSys ? 112 : 162, 255, true);
            DrawStyledTrueTypeText(m_chatRgba, kChatW, kChatH, 12 + pw, y + 4, lw - 20 - pw, 20,
                                   rest, L"Segoe UI", 14, FW_NORMAL, false, 236, 244, 240, 248, true);
        } else {
            DrawStyledTrueTypeText(m_chatRgba, kChatW, kChatH, 12, y + 4, lw - 20, 20,
                                   line, L"Segoe UI", 14, FW_SEMIBOLD, false, 232, 246, 238, 250, true);
        }
        y += 30;
    }

    if (ui.chatTyping) {
        y += 4;
        FillRoundedRectGrad(m_chatRgba, kChatW, kChatH, 2, y, static_cast<int>(kChatW) - 6, 32, 8,
                            12, 34, 23, 235, 8, 22, 15, 242,
                            86, 245, 152, 210, 1.6f);
        FillRoundedRect(m_chatRgba, kChatW, kChatH, 4, y + 6, 4, 20, 2, 92, 255, 158, 250, 0, 0, 0, 0);
        int pw = DrawStyledTrueTypeText(m_chatRgba, kChatW, kChatH, 15, y + 6, 66, 22,
                                        Tr("CZAT >", "CHAT >"), L"Segoe UI", 14, FW_BOLD, false, 112, 255, 170, 255, true);
        DrawStyledTrueTypeText(m_chatRgba, kChatW, kChatH, 15 + pw + 6, y + 6, static_cast<int>(kChatW) - 34 - pw, 22,
                               ui.chatBuf + "|", L"Segoe UI", 15, FW_SEMIBOLD, false, 245, 255, 248, 255, true);
        y += 36;
    }

    m_drawnChatH = static_cast<uint32_t>(std::clamp(y + 2, 0, static_cast<int>(kChatH)));
    m_chatDirty  = true;
}

// =================================================================================================
// ZNACZNIKI MIEJSC: podpis nad czubkiem wskazujacym zaznaczony punkt (kotwica = dolny srodek tekstury)
// =================================================================================================
void D3D11Overlay::RebuildMarkerIfNeeded(int index, const WorldMarkerUi& marker) {
    auto& layer = m_markers[index];
    const std::string sig = (marker.onScreen ? "1|" : "0|") + marker.label;
    if (layer.lastSig == sig) return;
    layer.lastSig = sig;
    std::fill(layer.rgba.begin(), layer.rgba.end(), 0);

    const bool    partner = index == 0;
    const uint8_t r = partner ? 255 : 96, g = partner ? 196 : 232, b = partner ? 84 : 255;
    const int     W = static_cast<int>(kMarkerW);
    const int     textW = std::min(W - 48, MeasureTrueTypeWidth(marker.label, L"Segoe UI", 24, FW_BOLD));
    const int     boxW  = textW + 36, boxX = (W - boxW) / 2;
    FillRoundedRectGrad(layer.rgba, kMarkerW, kMarkerH, boxX, 4, boxW, 46, 12,
                        14, 18, 18, 214, 7, 10, 10, 226, r, g, b, 200, 2.0f);
    DrawStyledTrueTypeText(layer.rgba, kMarkerW, kMarkerH, boxX + 18, 12, textW + 6, 34,
                           marker.label, L"Segoe UI", 24, FW_BOLD, false, r, g, b, 255, true);
    if (marker.onScreen) {
        FillRoundedRect(layer.rgba, kMarkerW, kMarkerH, W / 2 - 2, 52, 4, 24, 2, r, g, b, 210, 0, 0, 0, 0);
        FillCircleAA(layer.rgba, kMarkerW, kMarkerH, W * 0.5f, 84.0f, 10.0f, r, g, b, 90);
        FillCircleAA(layer.rgba, kMarkerW, kMarkerH, W * 0.5f, 84.0f, 6.0f, r, g, b, 255);
    }
    layer.dirty = true;
}

// =================================================================================================
// 4. MENU CO-OP (uklada je CoopMenu na watku gry, tutaj tylko zamiana na teksture)
// =================================================================================================
bool D3D11Overlay::PrepareMenu(const HudUiOverlayData& ui) {
    if (!ui.menu || !m_device || !m_context || !m_rtHeight) return false;
    auto* dev = static_cast<ID3D11Device*>(m_device);
    if (ui.menuOpen && !m_cursorSrv) {
        bool dirty = true;
        std::vector<uint8_t> rgba;
        ui::Raster::Cursor(rgba, kCursorSize);
        if (CreateDynamicRGBA2D(dev, kCursorSize, kCursorSize, m_cursorTex, m_cursorSrv))
            UploadDynamicTexture(m_cursorTex, rgba, kCursorSize, kCursorSize, dirty);
        dirty = true;
        rgba.clear();
        for (int i = 0; i < 16; ++i) rgba.insert(rgba.end(), { 0, 0, 0, 150 });
        if (CreateDynamicRGBA2D(dev, 4, 4, m_dimTex, m_dimSrv)) UploadDynamicTexture(m_dimTex, rgba, 4, 4, dirty);
    }

    const float scale = static_cast<float>(m_rtHeight) / ui::Canvas::kScreenH;
    const auto  w = static_cast<uint32_t>(std::lround(ui.menu->area.w * scale));
    const auto  h = static_cast<uint32_t>(std::lround(ui.menu->area.h * scale));
    if (!w || !h || w > 16384 || h > 16384) return false;
    if (!m_menuSrv || w != m_menuW || h != m_menuH) {
        SafeRelease<ID3D11ShaderResourceView>(m_menuSrv);
        SafeRelease<ID3D11Texture2D>(m_menuTex);
        m_menuDrawn.reset();
        if (!CreateDynamicRGBA2D(dev, w, h, m_menuTex, m_menuSrv)) return false;
        m_menuW = w;
        m_menuH = h;
    }
    if (m_menuDrawn != ui.menu || m_menuScreenH != m_rtHeight) {
        m_menuRaster.Draw(*ui.menu, scale, m_menuRgba, w, h);
        m_menuDrawn   = ui.menu;
        m_menuScreenH = m_rtHeight;
        m_menuDirty   = true;
    }
    UploadDynamicTexture(m_menuTex, m_menuRgba, w, h, m_menuDirty);
    return true;
}

void D3D11Overlay::MaybeDumpBackBufferBmp(void* pSwapChain) {
    if ((m_dumpBmpPath.empty() || m_dumpDone) && (m_dumpMenuBmpPath.empty() || m_dumpMenuDone)) return;
    if (!m_device || !m_context) return;

    ++m_dumpFrameCounter;
    bool headVis = false, menuVis = false, headInView = false;
    {
        std::lock_guard<std::mutex> lk(m_dataMutex);
        headVis = m_headData.visible;
        menuVis = m_hudUi.menuOpen;
        headInView = headVis && m_gpuHeadCapturedThisFrame;
    }
    if (headInView && !menuVis) ++m_dumpHeadFrames;
    if (menuVis)                ++m_dumpMenuFrames;

    std::string targetPath;
    if (!m_dumpBmpPath.empty() && !m_dumpDone && m_dumpHeadFrames >= m_dumpTargetFrame) {
        targetPath = m_dumpBmpPath;
        m_dumpDone = true;
    } else if (!m_dumpMenuBmpPath.empty() && !m_dumpMenuDone && m_dumpMenuFrames >= 10) {
        targetPath = m_dumpMenuBmpPath;
        m_dumpMenuDone = true;
    } else {
        return;
    }

    auto* sc  = static_cast<IDXGISwapChain*>(pSwapChain);
    auto* dev = static_cast<ID3D11Device*>(m_device);
    auto* ctx = static_cast<ID3D11DeviceContext*>(m_context);

    ID3D11Texture2D* backBuf = nullptr;
    if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&backBuf))) || !backBuf) return;

    D3D11_TEXTURE2D_DESC bd{};
    backBuf->GetDesc(&bd);
    D3D11_TEXTURE2D_DESC sd = bd;
    sd.MipLevels      = 1;
    sd.ArraySize      = 1;
    sd.Usage          = D3D11_USAGE_STAGING;
    sd.BindFlags      = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    sd.MiscFlags      = 0;

    ID3D11Texture2D* staging = nullptr;
    if (SUCCEEDED(dev->CreateTexture2D(&sd, nullptr, &staging)) && staging) {
        ctx->CopyResource(staging, backBuf);
        D3D11_MAPPED_SUBRESOURCE map{};
        if (SUCCEEDED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map))) {
            uint32_t w = bd.Width, h = bd.Height;
            uint32_t rowStride = ((w * 3 + 3) & ~3U);
            uint32_t imgSize = rowStride * h;
            BITMAPFILEHEADER bfh{};
            bfh.bfType    = 0x4D42; // 'BM'
            bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
            bfh.bfSize    = bfh.bfOffBits + imgSize;

            BITMAPINFOHEADER bih{};
            bih.biSize        = sizeof(BITMAPINFOHEADER);
            bih.biWidth       = static_cast<LONG>(w);
            bih.biHeight      = -static_cast<LONG>(h); // top-down
            bih.biPlanes      = 1;
            bih.biBitCount    = 24;
            bih.biCompression = BI_RGB;
            bih.biSizeImage   = imgSize;

            FILE* f = std::fopen(targetPath.c_str(), "wb");
            if (f) {
                std::fwrite(&bfh, 1, sizeof(bfh), f);
                std::fwrite(&bih, 1, sizeof(bih), f);
                std::vector<uint8_t> rowBuf(rowStride, 0);
                bool isBgra = (bd.Format == DXGI_FORMAT_B8G8R8A8_UNORM || bd.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
                for (uint32_t y = 0; y < h; ++y) {
                    const uint8_t* src = static_cast<const uint8_t*>(map.pData) + static_cast<size_t>(y) * map.RowPitch;
                    for (uint32_t x = 0; x < w; ++x) {
                        if (isBgra) {
                            rowBuf[x * 3 + 0] = src[x * 4 + 0];
                            rowBuf[x * 3 + 1] = src[x * 4 + 1];
                            rowBuf[x * 3 + 2] = src[x * 4 + 2];
                        } else {
                            rowBuf[x * 3 + 0] = src[x * 4 + 2];
                            rowBuf[x * 3 + 1] = src[x * 4 + 1];
                            rowBuf[x * 3 + 2] = src[x * 4 + 0];
                        }
                    }
                    std::fwrite(rowBuf.data(), 1, rowStride, f);
                }
                std::fclose(f);
                O2_LOG_INFO("D3D11Overlay: dump %s (%ux%u head=%d menu=%d)", targetPath.c_str(), w, h, int(headVis), int(menuVis));
            }
            ctx->Unmap(staging, 0);
        }
        staging->Release();
    }
    backBuf->Release();
}

void D3D11Overlay::RenderAllOnSwapChain(void* pSwapChain, bool beforeHud) {
    if (m_shuttingDown.load()) return;
    struct EndFrame {
        D3D11Overlay& owner;
        bool final;
        ~EndFrame() { if (final) owner.ResetHeadFrame(); }
    } reset{*this, !beforeHud};
    if (!beforeHud) {
        if (!EnsureResources(pSwapChain)) return;
        RefreshDrawHooks();
    }
    bool menu, subtitles;
    NameplateOverlayData cardSnap;
    Head3DOverlayData headSnap;
    HudUiOverlayData uiSnap;
    {
        std::lock_guard<std::mutex> lock(m_dataMutex);
        m_menuInFrame |= m_gameMenu;
        menu = m_menuInFrame;
        subtitles = m_subtitles;
        if (!beforeHud) uiSnap = m_hudUi;
        headSnap = m_headData;
        cardSnap = m_data;
        if (m_headEpoch != m_captureEpoch) m_gpuHeadCapturedThisFrame = false;
    }
    if (!beforeHud) {
        ++m_presentSeq;
        if (headSnap.visible && !m_gpuHeadCapturedThisFrame) ++m_missingHeads;
        if (m_probeCbEnabled && (m_presentSeq % 120) == 0) {
            O2_LOG_INFO("GPU head: present=%llu drawn=%llu no_draw_or_culled=%llu rejected=%llu preHUD=%llu",
                        m_presentSeq, m_drawnHeads, m_missingHeads, m_rejectedPasses, m_preHudFrames);
        }
        if (!m_renderedOnce.exchange(true, std::memory_order_acq_rel)) {
            O2_LOG_INFO("D3D11Overlay: pierwsza klatka DX11 aktywna! BackBuffer=%ux%u head3D=%d SwapChain=%p",
                        m_rtWidth, m_rtHeight, m_headReady.load() ? 1 : 0, pSwapChain);
        }
    }
    // A native menu covers the scene. Keep suppressing the UE3 proxy even
    // while paused. Never submit the character again over already drawn text.
    const bool world = !menu && !m_worldSubmitted;
    const bool lateText = !beforeHud && subtitles;
    const bool drawHead = world && m_gpuHeadCapturedThisFrame && headSnap.visible && m_headReady.load() && m_headDsv;
    const bool drawCard = world && !lateText && cardSnap.visible && !cardSnap.playerName.empty();
    const bool drawUi = !beforeHud && uiSnap.visible;
    if (!drawHead && !drawCard && !drawUi) return;

    bool drawMenu = false;
    // Aktualizujemy tylko te tekstury 2D, ktorych stan ulegl zmianie
    if (drawCard) {
        RebuildCardBitmapIfNeeded(cardSnap);
        UploadDynamicTexture(m_cardTexture, m_cardRgba, kCardW, kCardH, m_cardDirty);
    }
    if (drawUi) {
        RebuildTopBarIfNeeded(uiSnap);
        UploadDynamicTexture(m_topTex, m_topRgba, kTopW, kTopH, m_topDirty);

        RebuildChatIfNeeded(uiSnap);
        if (m_drawnChatH > 0) {
            UploadDynamicTexture(m_chatTex, m_chatRgba, kChatW, kChatH, m_chatDirty);
        }

        for (int i = 0; i < 2; ++i) {
            if (!uiSnap.markers[i].visible) continue;
            RebuildMarkerIfNeeded(i, uiSnap.markers[i]);
            UploadDynamicTexture(m_markers[i].tex, m_markers[i].rgba, kMarkerW, kMarkerH, m_markers[i].dirty);
        }

        drawMenu = PrepareMenu(uiSnap);
    }

    auto* ctx = static_cast<ID3D11DeviceContext*>(m_context);
    m_inOwnRender.store(true, std::memory_order_release);

    // Pelny zapis i odtworzenie stanu pipeline D3D11 gry (100% bezkonfliktowe z Outlast 2 i Steam Overlay!)
    ID3D11RenderTargetView* oldRtvs[8]{};
    ID3D11DepthStencilView*  oldDsv = nullptr;
    ctx->OMGetRenderTargets(8, oldRtvs, &oldDsv);
    ID3D11BlendState*        oldBs = nullptr; FLOAT oldBf[4]{}; UINT oldSm = 0;
    ctx->OMGetBlendState(&oldBs, oldBf, &oldSm);
    ID3D11DepthStencilState* oldDs = nullptr; UINT oldStRef = 0;
    ctx->OMGetDepthStencilState(&oldDs, &oldStRef);
    ID3D11RasterizerState*   oldRs = nullptr;
    ctx->RSGetState(&oldRs);
    D3D11_VIEWPORT oldVps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    UINT oldNumVp = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    ctx->RSGetViewports(&oldNumVp, oldVps);
    ID3D11VertexShader*      oldVs = nullptr;
    ID3D11PixelShader*       oldPs = nullptr;
    ID3D11GeometryShader*    oldGs = nullptr;
    ID3D11InputLayout*       oldIl = nullptr;
    D3D11_PRIMITIVE_TOPOLOGY oldTopo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    ID3D11Buffer*            oldVb = nullptr; UINT oldStride = 0, oldOff = 0;
    ID3D11Buffer*            oldIb = nullptr; DXGI_FORMAT oldIbFmt = DXGI_FORMAT_UNKNOWN; UINT oldIbOff = 0;
    ID3D11Buffer*            oldVsCb[3]{};
    ID3D11Buffer*            oldPsCb[3]{};
    ID3D11ShaderResourceView* oldSrvs[5]{};
    ID3D11SamplerState*      oldSamp = nullptr;
    ctx->VSGetShader(&oldVs, nullptr, nullptr);
    ctx->PSGetShader(&oldPs, nullptr, nullptr);
    ctx->GSGetShader(&oldGs, nullptr, nullptr);
    ctx->VSGetConstantBuffers(0, 3, oldVsCb);
    ctx->PSGetConstantBuffers(0, 3, oldPsCb);
    ctx->IAGetInputLayout(&oldIl);
    ctx->IAGetPrimitiveTopology(&oldTopo);
    ctx->IAGetVertexBuffers(0, 1, &oldVb, &oldStride, &oldOff);
    ctx->IAGetIndexBuffer(&oldIb, &oldIbFmt, &oldIbOff);
    ctx->PSGetShaderResources(0, 5, oldSrvs);
    ctx->PSGetSamplers(0, 1, &oldSamp);

    // KROK A: Render 3D teksturowanej glowy Blake'a Z PRAWDZIWYM TESTEM GLEBI SCENEDEPTH + 0-MIGOTANIOWA SONDA SWIATLA!
    const bool headRendered = drawHead && Render3DHead(headSnap, pSwapChain, lateText);

    // KROK B: Render wszystkich warstw 2D UI (wizytowka 2x Retina + wydaniowy HUD + Czat + menu Co-op)
    if (drawCard || drawUi) {
        ID3D11RenderTargetView* rtv = static_cast<ID3D11RenderTargetView*>(m_rtv);
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        D3D11_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(m_rtWidth), static_cast<float>(m_rtHeight), 0.0f, 1.0f };
        ctx->RSSetViewports(1, &vp);
        FLOAT bf[4] = { 0, 0, 0, 0 };
        ctx->OMSetBlendState(static_cast<ID3D11BlendState*>(m_blendState), bf, 0xFFFFFFFF);
        ctx->OMSetDepthStencilState(static_cast<ID3D11DepthStencilState*>(m_depthState), 0);
        ctx->RSSetState(static_cast<ID3D11RasterizerState*>(m_rasterState));
        ctx->IASetInputLayout(static_cast<ID3D11InputLayout*>(m_inputLayout));
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        UINT stride = sizeof(QuadVertex), off = 0;
        ID3D11Buffer* vb = static_cast<ID3D11Buffer*>(m_vertexBuffer);
        ctx->IASetVertexBuffers(0, 1, &vb, &stride, &off);
        ctx->VSSetShader(static_cast<ID3D11VertexShader*>(m_vs), nullptr, 0);
        ctx->PSSetShader(static_cast<ID3D11PixelShader*>(m_ps), nullptr, 0);
        ctx->GSSetShader(nullptr, nullptr, 0);
        ID3D11SamplerState* samp = static_cast<ID3D11SamplerState*>(m_sampler);
        ctx->PSSetSamplers(0, 1, &samp);

        float uiScale = std::clamp(static_cast<float>(m_rtHeight) / 1080.0f, 0.72f, 1.15f);

        // B1. Wizytowka 2x Retina nad partnerem (uMax = m_drawnCardW / kCardW -> ZERO ucinania!)
        if (drawCard) {
            float scaleX = (cardSnap.clipX > 10.0f) ? (static_cast<float>(m_rtWidth) / cardSnap.clipX) : 1.0f;
            float scaleY = (cardSnap.clipY > 10.0f) ? (static_cast<float>(m_rtHeight) / cardSnap.clipY) : 1.0f;
            float px = cardSnap.screenX * scaleX;
            float py = cardSnap.screenY * scaleY;

            float distScale  = cardSnap.onScreen ? std::clamp(1.0f - cardSnap.distMeters * 0.010f, 0.78f, 1.0f) : 0.88f;
            float finalScale = uiScale * distScale;

            float cw = (static_cast<float>(m_drawnCardW) * 0.5f) * finalScale;
            float ch = (static_cast<float>(kCardH) * 0.5f) * finalScale;
            const float maxX = std::max(8.f, float(m_rtWidth) - cw - 8.f);
            const float maxY = std::max(8.f, float(m_rtHeight) - ch - 8.f);
            float x0 = std::clamp(px - cw * .5f, 8.f, maxX);
            float y0 = std::clamp(py - (cardSnap.onScreen ? ch + 10.f : ch * .5f), 8.f, maxY);

            float uMax = static_cast<float>(m_drawnCardW) / static_cast<float>(kCardW);
            // VSCard needs all three constant buffers set by a successful head draw.
            if (headRendered && cardSnap.onScreen && m_cardVs) {
                // Quad coordinates relative to the projected anchor in VSCard.
                x0 = (m_rtWidth - cw) * 0.5f;
                y0 = m_rtHeight * 0.5f - ch - 10.f;
                ctx->VSSetShader(static_cast<ID3D11VertexShader*>(m_cardVs), nullptr, 0);
            }
            DrawTexturedQuad(m_cardSrv, x0, y0, x0 + cw, y0 + ch, uMax, 1.0f);
            ctx->VSSetShader(static_cast<ID3D11VertexShader*>(m_vs), nullptr, 0);
        }

        // B2. Gorny lewy pasek statusu + live MIC 3D + Toast (2x Retina)
        if (drawUi) {
            for (int i = 0; i < 2 && !menu; ++i) {
                const auto& marker = uiSnap.markers[i];
                if (!marker.visible || !m_markers[i].srv) continue;
                const float w  = kMarkerW * 0.5f * uiScale, h = kMarkerH * 0.5f * uiScale;
                const float px = marker.screenX * static_cast<float>(m_rtWidth) / std::max(10.0f, marker.clipX);
                const float py = marker.screenY * static_cast<float>(m_rtHeight) / std::max(10.0f, marker.clipY);
                const float x0 = px - w * 0.5f;
                const float y0 = py - h * (marker.onScreen ? 84.0f / kMarkerH : 0.28f);
                DrawTexturedQuad(m_markers[i].srv, x0, y0, x0 + w, y0 + h, 1.0f, 1.0f);
            }
            float tw = (static_cast<float>(m_drawnTopW) * 0.5f) * uiScale;
            float th = (static_cast<float>(m_drawnTopH) * 0.5f) * uiScale;
            float pad = 16.0f * uiScale;
            float uMax = static_cast<float>(m_drawnTopW) / static_cast<float>(kTopW);
            float vMax = static_cast<float>(m_drawnTopH) / static_cast<float>(kTopH);

            // B3. Czat (lewy dolny rog). Pod otwartym menu bylby nieczytelny.
            const bool menuOpen = drawMenu && uiSnap.menuOpen;
            if (m_drawnChatH > 0 && !menuOpen) {
                float cw = static_cast<float>(kChatW) * uiScale;
                float ch = static_cast<float>(m_drawnChatH) * uiScale;
                float cy0 = static_cast<float>(m_rtHeight) - ch - 18.0f * uiScale;
                float vChat = static_cast<float>(m_drawnChatH) / static_cast<float>(kChatH);
                DrawTexturedQuad(m_chatSrv, pad, cy0, pad + cw, cy0 + ch, 1.0f, vChat);
            }

            // B4. Menu Co-op albo przycisk Co-op. Pasek statusu z komunikatami zostaje nad przyciemnieniem.
            const float screenW = static_cast<float>(m_rtWidth), screenH = static_cast<float>(m_rtHeight);
            if (menuOpen) DrawTexturedQuad(m_dimSrv, 0.0f, 0.0f, screenW, screenH, 1.0f, 1.0f);
            DrawTexturedQuad(m_topSrv, pad, pad, pad + tw, pad + th, uMax, vMax);
            if (drawMenu) {
                const float scale = screenH / ui::Canvas::kScreenH;
                const float x = std::round(uiSnap.menu->area.x * scale), y = std::round(uiSnap.menu->area.y * scale);
                DrawTexturedQuad(m_menuSrv, x, y, x + static_cast<float>(m_menuW), y + static_cast<float>(m_menuH), 1.0f, 1.0f);
            }
            if (menuOpen) {
                const float x = std::round(uiSnap.cursorX * screenW), y = std::round(uiSnap.cursorY * screenH);
                const float size = 34.0f * std::max(0.7f, screenH / ui::Canvas::kScreenH);
                DrawTexturedQuad(m_cursorSrv, x, y, x + size, y + size, 1.0f, 1.0f);
            }
        }
    }

    // Przywracamy dokladny stan D3D11 gry
    ctx->PSSetSamplers(0, 1, &oldSamp);
    ctx->PSSetShaderResources(0, 5, oldSrvs);
    ctx->IASetIndexBuffer(oldIb, oldIbFmt, oldIbOff);
    ctx->IASetVertexBuffers(0, 1, &oldVb, &oldStride, &oldOff);
    ctx->IASetPrimitiveTopology(oldTopo);
    ctx->IASetInputLayout(oldIl);
    ctx->GSSetShader(oldGs, nullptr, 0);
    ctx->PSSetConstantBuffers(0, 3, oldPsCb);
    ctx->VSSetConstantBuffers(0, 3, oldVsCb);
    ctx->PSSetShader(oldPs, nullptr, 0);
    ctx->VSSetShader(oldVs, nullptr, 0);
    ctx->RSSetViewports(oldNumVp, oldVps);
    ctx->RSSetState(oldRs);
    ctx->OMSetDepthStencilState(oldDs, oldStRef);
    ctx->OMSetBlendState(oldBs, oldBf, oldSm);
    ctx->OMSetRenderTargets(8, oldRtvs, oldDsv);

    m_inOwnRender.store(false, std::memory_order_release);

    if (oldSamp) oldSamp->Release();
    for (auto* srv : oldSrvs) if (srv) srv->Release();
    for (auto* buffer : oldPsCb) if (buffer) buffer->Release();
    for (auto* buffer : oldVsCb) if (buffer) buffer->Release();
    if (oldIb)   oldIb->Release();
    if (oldVb)   oldVb->Release();
    if (oldIl)   oldIl->Release();
    if (oldGs)   oldGs->Release();
    if (oldPs)   oldPs->Release();
    if (oldVs)   oldVs->Release();
    if (oldRs)   oldRs->Release();
    if (oldDs)   oldDs->Release();
    if (oldBs)   oldBs->Release();
    if (oldDsv)  oldDsv->Release();
    for (auto* view : oldRtvs) if (view) view->Release();

    if (beforeHud) {
        m_worldSubmitted = headRendered || drawCard;
        if (m_worldSubmitted) ++m_preHudFrames;
    } else {
        MaybeDumpBackBufferBmp(pSwapChain);
    }

}

// Only consider normal alpha composition on the actual swap-chain image.
// A second RTV of the same size can be an unrelated post-process target.
// Run before the original draw, which then blends the native glyphs normally.
void D3D11Overlay::BeforeGameDraw(void* context) {
    if (!m_waitingForHud.load(std::memory_order_relaxed) || m_inOwnRender.load(std::memory_order_relaxed)) return;
    std::lock_guard<std::recursive_mutex> render(m_renderMutex);
    if (m_shuttingDown.load() || context != m_context || !m_rtv || !m_swapChain ||
        !m_gpuHeadCapturedThisFrame || m_worldSubmitted || m_inOwnRender.load()) return;
    auto* ctx = static_cast<ID3D11DeviceContext*>(context);
    ID3D11BlendState* bs = nullptr;
    ctx->OMGetBlendState(&bs, nullptr, nullptr);
    if (!bs) return;
    D3D11_BLEND_DESC blend{};
    bs->GetDesc(&blend);
    bs->Release();
    const auto& rt = blend.RenderTarget[0];
    if (!rt.BlendEnable || rt.BlendOp != D3D11_BLEND_OP_ADD ||
        (rt.SrcBlend != D3D11_BLEND_ONE && rt.SrcBlend != D3D11_BLEND_SRC_ALPHA) ||
        rt.DestBlend != D3D11_BLEND_INV_SRC_ALPHA || !(rt.RenderTargetWriteMask & 7)) return;

    ID3D11RenderTargetView* target = nullptr;
    ID3D11DepthStencilView* depth = nullptr;
    ctx->OMGetRenderTargets(1, &target, &depth);
    bool screen = false;
    if (target) {
        ID3D11Resource *bound = nullptr, *back = nullptr;
        target->GetResource(&bound);
        static_cast<ID3D11RenderTargetView*>(m_rtv)->GetResource(&back);
        screen = back && bound == back;
        if (bound) bound->Release();
        if (back) back->Release();
        target->Release();
    }
    if (depth) {
        depth->Release();
        if (!screen) return;
        ID3D11DepthStencilState* ds = nullptr;
        ctx->OMGetDepthStencilState(&ds, nullptr);
        if (!ds) return;
        D3D11_DEPTH_STENCIL_DESC state{};
        ds->GetDesc(&state);
        ds->Release();
        if (state.DepthEnable && (state.DepthFunc != D3D11_COMPARISON_ALWAYS ||
                                  state.DepthWriteMask != D3D11_DEPTH_WRITE_MASK_ZERO)) return;
    }
    if (!screen) return;
    m_waitingForHud.store(false, std::memory_order_relaxed);
    RenderAllOnSwapChain(m_swapChain, true);
}

void __stdcall D3D11Overlay::HookedDraw(void* ctx, unsigned count, unsigned start) {
    if (auto* self = g_overlayInstance; self && self->m_origDraw) {
        if (count) self->BeforeGameDraw(ctx);
        self->m_origDraw(ctx, count, start);
    }
}

void __stdcall D3D11Overlay::HookedDrawAlt(void* ctx, unsigned count, unsigned start) {
    if (auto* self = g_overlayInstance; self && self->m_origDrawAlt) {
        if (count) self->BeforeGameDraw(ctx);
        self->m_origDrawAlt(ctx, count, start);
    }
}

// All GPU copies stay ordered on UE3's immediate context. No CPU readback,
// map hooks, pointer-keyed cache or guess about which game tick was presented.
bool D3D11Overlay::InspectDrawCallForHead(void* context, unsigned count, unsigned first, int base) {
    if (base || !((count == 16311 && first == 0) || (count == 1152 && first == 16311) ||
                  (count == 17463 && first == 0))) return false;
    std::lock_guard<std::recursive_mutex> render(m_renderMutex);
    if (m_shuttingDown.load() || context != m_context || m_inOwnRender.load() || !m_headReady.load()) return false;
    auto* ctx = static_cast<ID3D11DeviceContext*>(context);
    ID3D11Buffer* ib = nullptr;
    DXGI_FORMAT fmt{};
    UINT offset = 0;
    ctx->IAGetIndexBuffer(&ib, &fmt, &offset);
    if (!ib) return false;
    D3D11_BUFFER_DESC id{};
    ib->GetDesc(&id);
    ib->Release();
    constexpr UINT bytes = 17463 * 2;
    if (m_probeCbEnabled && !m_drawnHeads) {
        static unsigned samples = 0;
        if (++samples <= 8) O2_LOG_INFO("GPU candidate: count=%u fmt=%d offset=%u ib=%u", count, int(fmt), offset, id.ByteWidth);
    }
    if (fmt != DXGI_FORMAT_R16_UINT || offset || id.ByteWidth != bytes)
        return false;

    uint64_t epoch;
    CollarPose collar;
    {
        std::lock_guard<std::mutex> lock(m_dataMutex);
        if (!m_headData.visible) return false;
        // Once covered, this pose cannot reappear if the next game tick
        // closes the menu before this frame reaches Present.
        m_menuInFrame |= m_gameMenu;
        epoch = m_headEpoch;
        collar = m_headData.collar;
    }
    RefreshDrawHooks();
    // Suppress both sections in scene passes, including passes that cannot
    // supply a camera. Only promote a complete set of resources together.
    ID3D11Buffer* cb[2]{};
    ctx->VSGetConstantBuffers(0, 2, cb);
    ID3D11DepthStencilView* dsv = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    ctx->OMGetRenderTargets(1, &rtv, &dsv);
    ID3D11Resource* res = nullptr;
    ID3D11Texture2D* tex = nullptr;
    if (dsv) dsv->GetResource(&res);
    if (res) res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&tex));
    D3D11_VIEWPORT v{};
    UINT n = 1;
    ctx->RSGetViewports(&n, &v);
    D3D11_BUFFER_DESC a{}, b{};
    if (cb[0]) cb[0]->GetDesc(&a);
    if (cb[1]) cb[1]->GetDesc(&b);
    D3D11_TEXTURE2D_DESC td{};
    if (tex) tex->GetDesc(&td);
    // UE3 draws the owner's head in the R16 shadow atlas even when
    // bOwnerNoSee is enabled. Leave these draws entirely to UE3.
    const bool shadow = td.Format == DXGI_FORMAT_R16_TYPELESS || td.Format == DXGI_FORMAT_D16_UNORM;
    bool valid = tex && td.ArraySize == 1 && td.MipLevels == 1 && td.SampleDesc.Count == 1 &&
                 IsDepthTextureFormat(td.Format) && a.ByteWidth == 256 && b.ByteWidth == 160 &&
                 n == 1 && v.Width > 0 && v.Height > 0 && v.TopLeftX >= 0 && v.TopLeftY >= 0 &&
                 v.TopLeftX + v.Width <= td.Width + 0.5f && v.TopLeftY + v.Height <= td.Height + 0.5f &&
                 v.MinDepth == 0 && v.MaxDepth == 1 && m_rtWidth && m_rtHeight;
    if (valid) {
        const float aspect = v.Width * m_rtHeight / (v.Height * m_rtWidth);
        valid = std::fabs(aspect - 1.f) < 0.08f;
    }
    float score = v.Width * v.Height * (rtv ? 2.0f : 1.0f) * (first ? 0.99f : 1.f);
    if (valid && (m_captureEpoch != epoch || score > m_passScore) &&
        EnsureSceneDepthCopy(tex, td.Width, td.Height, int(td.Format))) {
        ctx->CopyResource(static_cast<ID3D11Buffer*>(m_poseCB), cb[0]);
        ctx->CopyResource(static_cast<ID3D11Buffer*>(m_viewCB), cb[1]);
        SafeRelease<ID3D11Texture2D>(m_gameDepthTex);
        m_gameDepthTex = tex;
        tex = nullptr;
        m_hasDepthSnapshot = false;
        m_viewRect[0] = v.TopLeftX; m_viewRect[1] = v.TopLeftY;
        m_viewRect[2] = v.Width; m_viewRect[3] = v.Height;
        m_passScore = score;
        m_captureEpoch = epoch;
        m_capturedCollar = collar;
        m_gpuHeadCapturedThisFrame = true;
        if (!m_worldSubmitted && !m_menuInFrame) m_waitingForHud.store(true, std::memory_order_relaxed);
    } else if (!valid && !shadow) {
        if (++m_rejectedPasses <= 4 || (m_probeCbEnabled && m_rejectedPasses % 300 == 0)) {
            O2_LOG_INFO("GPU head: rejected pass cb=%u/%u depth=%ux%u fmt=%d vp=%.1fx%.1f",
                        a.ByteWidth, b.ByteWidth, td.Width, td.Height, int(td.Format), v.Width, v.Height);
        }
    }
    if (tex) tex->Release();
    if (res) res->Release();
    if (rtv) rtv->Release();
    if (dsv) dsv->Release();
    for (auto* buf : cb) if (buf) buf->Release();
    return !shadow;
}

void __stdcall D3D11Overlay::HookedDrawIndexed(void* pCtx, unsigned int IndexCount, unsigned int StartIndexLocation, int BaseVertexLocation) {
    auto* self = g_overlayInstance;
    if (self && IndexCount) self->BeforeGameDraw(pCtx);
    if (self && self->InspectDrawCallForHead(pCtx, IndexCount, StartIndexLocation, BaseVertexLocation)) {
        return; // Pomijamy domyslny proxy 02_Blake.Blake_head (nie trafia ani do SceneDepth, ani do BackBuffera!)
    }
    if (self && self->m_origDrawIndexed) {
        self->m_origDrawIndexed(pCtx, IndexCount, StartIndexLocation, BaseVertexLocation);
    }
}

void __stdcall D3D11Overlay::HookedDrawIndexedAlt(void* pCtx, unsigned int IndexCount, unsigned int StartIndexLocation, int BaseVertexLocation) {
    auto* self = g_overlayInstance;
    if (self && IndexCount) self->BeforeGameDraw(pCtx);
    if (self && self->InspectDrawCallForHead(pCtx, IndexCount, StartIndexLocation, BaseVertexLocation)) {
        return;
    }
    if (self && self->m_origDrawIndexedAlt) {
        self->m_origDrawIndexedAlt(pCtx, IndexCount, StartIndexLocation, BaseVertexLocation);
    }
}

void __stdcall D3D11Overlay::HookedDrawIndexedInstanced(void* pCtx, unsigned int IndexCountPerInstance, unsigned int InstanceCount,
                                                        unsigned int StartIndexLocation, int BaseVertexLocation, unsigned int StartInstanceLocation) {
    auto* self = g_overlayInstance;
    if (self && IndexCountPerInstance && InstanceCount) self->BeforeGameDraw(pCtx);
    if (self && InstanceCount == 1 && self->InspectDrawCallForHead(pCtx, IndexCountPerInstance, StartIndexLocation, BaseVertexLocation)) {
        return;
    }
    if (self && self->m_origDrawIdxInst) {
        self->m_origDrawIdxInst(pCtx, IndexCountPerInstance, InstanceCount, StartIndexLocation, BaseVertexLocation, StartInstanceLocation);
    }
}

void __stdcall D3D11Overlay::HookedDrawIndexedInstancedAlt(void* ctx, unsigned count, unsigned instances,
                                                          unsigned first, int base, unsigned start) {
    auto* self = g_overlayInstance;
    if (self && count && instances) self->BeforeGameDraw(ctx);
    if (self && instances == 1 && self->InspectDrawCallForHead(ctx, count, first, base)) return;
    if (self && self->m_origDrawIdxInstAlt) self->m_origDrawIdxInstAlt(ctx, count, instances, first, base, start);
}

void __stdcall D3D11Overlay::HookedClearDepthStencilView(void* ctx, void* view, unsigned flags,
                                                         float depth, uint8_t stencil) {
    auto* self = g_overlayInstance;
    if (!self) return;
    self->BeforeDepthClear(ctx, view, flags);
    self->m_origClearDSV(ctx, view, flags, depth, stencil);
}

void __stdcall D3D11Overlay::HookedClearAlt(void* ctx, void* view, unsigned flags, float depth, uint8_t stencil) {
    auto* self = g_overlayInstance;
    if (!self) return;
    self->BeforeDepthClear(ctx, view, flags);
    self->m_origClearAlt(ctx, view, flags, depth, stencil);
}

void D3D11Overlay::BeforeDepthClear(void* ctx, void* view, unsigned flags) {
    std::lock_guard<std::recursive_mutex> render(m_renderMutex);
    if (m_shuttingDown.load() || ctx != m_context || !view || !(flags & D3D11_CLEAR_DEPTH) || m_inOwnRender.load()) return;
    if (m_gameDepthTex && !m_hasDepthSnapshot) {
        ID3D11Resource* res = nullptr;
        static_cast<ID3D11DepthStencilView*>(view)->GetResource(&res);
        if (res && res == m_gameDepthTex) CaptureSceneDepthSnapshot(ctx, res);
        if (res) res->Release();
    }
}

long __stdcall D3D11Overlay::HookedPresent(void* pSwapChain, unsigned int SyncInterval, unsigned int Flags) {
    auto* self = g_overlayInstance;
    if (self && !(Flags & DXGI_PRESENT_TEST) && !self->m_shuttingDown.load()) {
        std::lock_guard<std::recursive_mutex> render(self->m_renderMutex);
        self->RenderAllOnSwapChain(pSwapChain);
    }
    return (self && self->m_origPresent) ? self->m_origPresent(pSwapChain, SyncInterval, Flags) : S_OK;
}

long __stdcall D3D11Overlay::HookedResizeBuffers(void* pSwapChain, unsigned int BufferCount, unsigned int Width,
                                                 unsigned int Height, int NewFormat, unsigned int SwapChainFlags) {
    auto* self = g_overlayInstance;
    if (self) {
        std::lock_guard<std::recursive_mutex> render(self->m_renderMutex);
        if (pSwapChain == self->m_swapChain) self->ReleaseRenderTarget();
    }
    if (!self || !self->m_origResizeBuffers) return S_OK;
    long hr = self->m_origResizeBuffers(pSwapChain, BufferCount, Width, Height, NewFormat, SwapChainFlags);
    std::lock_guard<std::recursive_mutex> render(self->m_renderMutex);
    if (!self->m_shuttingDown.load() && pSwapChain == self->m_swapChain) {
        // The first world draw arrives before the next Present. GetDesc also
        // resolves Width/Height=0 and returns the old size if resize failed.
        DXGI_SWAP_CHAIN_DESC desc{};
        if (SUCCEEDED(static_cast<IDXGISwapChain*>(pSwapChain)->GetDesc(&desc))) {
            self->m_rtWidth = desc.BufferDesc.Width;
            self->m_rtHeight = desc.BufferDesc.Height;
        }
    }
    return hr;
}

} // namespace o2coop
