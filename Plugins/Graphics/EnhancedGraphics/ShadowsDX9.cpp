#include <d3d9.h>
#include <d3dcompiler.h>

#include "ShadowsDX9.h"

#include "Settings.h"

#include "RoPlugin.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace enhanced {
  namespace {
    constexpr UINT kMapSize = 2048;
    // The depth map holds casters this far before and behind the focus along the light: taller than any map.
    constexpr float kDepthRange = 4000.0f;
    constexpr D3DFORMAT kIntz = static_cast<D3DFORMAT>(MAKEFOURCC('I', 'N', 'T', 'Z'));
    constexpr DWORD kCasterFvf = D3DFVF_XYZ | D3DFVF_TEX1;
    constexpr DWORD kReceiverFvf = D3DFVF_XYZW | D3DFVF_TEX2 | D3DFVF_TEXCOORDSIZE2(0) | D3DFVF_TEXCOORDSIZE3(1);

    // c[] is c0.. of both shaders.
    // Casters: c0-c2 world -> (clip x, clip y, depth 0..1), c3.x one texel of the map in clip units / 2.
    // Receivers: c0 1/width, 1/height, width, height of the screen
    //            c1 view ray: x scale, x offset, y scale, y offset (view xy / view depth from the pixel)
    //            c2 depth offset, depth scale, opacity, penumbra (map uv per unit of depth)
    //            c3-c5 view -> (map u, map v, depth 0..1)
    //            c6 one map texel (uv), depth bias, blocker search radius (uv), largest depth slope per uv
    //            c7 shadow colour
    // Sprites: vertex c0-c2 as the casters', c3 the viewport (x, y, 2/width, 2/height); pixel as the receivers'.
    const char kSource[] = R"(
float4 c[8] : register(c0);
sampler2D s0 : register(s0);
sampler2D s1 : register(s1);

struct CasterOut { float4 position : POSITION; float3 data : TEXCOORD0; };
CasterOut VSCaster(float3 position : POSITION, float2 uv : TEXCOORD0) {
  float4 world = float4(position, 1.0);
  float3 light = float3(dot(c[0], world), dot(c[1], world), dot(c[2], world));
  CasterOut o;
  // A caster nearer the sun than the map's range still casts: it is kept on the near plane.
  o.position = float4(light.x - c[3].x, light.y + c[3].x, max(light.z, 0.0), 1.0);
  o.data = float3(uv, light.z);
  return o;
}
float4 PSCasterSolid(float3 data : TEXCOORD0) : COLOR0 { return float4(data.z, 0.0, 0.0, 1.0); }
float4 PSCasterCutout(float3 data : TEXCOORD0) : COLOR0 {
  clip(tex2D(s0, data.xy).a - 0.5);
  return float4(data.z, 0.0, 0.0, 1.0);
}

struct ScreenOut { float4 position : POSITION; float2 uv : TEXCOORD0; };
ScreenOut VSScreen(float4 position : POSITION, float2 uv : TEXCOORD0) {
  ScreenOut o;
  o.position = float4(position.x - c[0].x, position.y + c[0].y, 0.0, 1.0);
  o.uv = uv;
  return o;
}

float MapDepth(float2 uv) { return tex2Dlod(s1, float4(uv, 0.0, 0.0)).r; }
// A disc of evenly spread samples (Vogel). The same for every pixel: a per-pixel turn would show as grain, which
// nothing here averages away over time.
float2 Disc(float index, float count) {
  float angle = index * 2.39996323;
  return sqrt((index + 0.5) / count) * float2(cos(angle), sin(angle));
}
// How lit `uv` is, 0..1: the four texels around it are compared, each with the receiver's plane at its own centre,
// and the results are blended by where uv lies between them, so the answer changes smoothly across a texel.
float Lit(float2 uv, float2 centre, float reference, float2 slope) {
  float2 t = uv / c[6].x - 0.5;
  float2 f = frac(t);
  float2 base = (floor(t) + 0.5) * c[6].x;
  float4 lit;
  float2 o = base - centre;
  lit.x = MapDepth(base) >= reference + dot(slope, o) ? 1.0 : 0.0;
  lit.y = MapDepth(base + float2(c[6].x, 0.0)) >= reference + dot(slope, o + float2(c[6].x, 0.0)) ? 1.0 : 0.0;
  lit.z = MapDepth(base + float2(0.0, c[6].x)) >= reference + dot(slope, o + float2(0.0, c[6].x)) ? 1.0 : 0.0;
  lit.w = MapDepth(base + c[6].xx) >= reference + dot(slope, o + c[6].xx) ? 1.0 : 0.0;
  return lerp(lerp(lit.x, lit.y, f.x), lerp(lit.z, lit.w, f.x), f.y);
}

float4 PSReceive(float2 uv : TEXCOORD0) : COLOR0 {
  // The pixel back in view space, then in the light's.
  float z = tex2Dlod(s0, float4(uv, 0.0, 0.0)).r;
  float2 pixel = uv * c[0].zw - 0.5;
  float depth = c[2].x / max(1.0 - z / c[2].y, 0.000001);
  float4 view = float4((pixel.x * c[1].x + c[1].y) * depth, (pixel.y * c[1].z + c[1].w) * depth, depth, 1.0);
  float3 light = float3(dot(c[3], view), dot(c[4], view), dot(c[5], view));

  // How the receiver's depth changes across the map, from its neighbours on screen: each sample is compared with
  // the receiver's own plane, so a slope does not shadow itself (receiver-plane depth bias).
  float3 dx = ddx(light), dy = ddy(light);
  float det = dx.x * dy.y - dx.y * dy.x;
  float2 slope = abs(det) > 1e-12 ? float2(dy.y * dx.z - dx.y * dy.z, dx.x * dy.z - dy.x * dx.z) / det : float2(0.0, 0.0);
  slope = clamp(slope, -c[6].w, c[6].w);
  float reference = light.z - c[6].y;

  // Blocker search: the average depth of what stands between the pixel and the sun.
  float blockers = 0.0, blockerDepth = 0.0;
  for (int i = 0; i < 12; ++i) {
    float2 offset = Disc(i, 12.0) * c[6].z;
    float d = MapDepth(light.xy + offset);
    if (d < reference + dot(slope, offset)) {
      blockerDepth += d;
      blockers += 1.0;
    }
  }
  // The penumbra widens with the distance from the caster: sharp at the feet, soft at the far end.
  float radius = clamp((light.z - blockerDepth / max(blockers, 1.0)) * c[2].w, c[6].x, c[6].z);
  // A blocker only just inside the search is far from the pixel: the filter grows with how many were found, so the
  // shadow's outer edge fades in instead of starting where the search first meets it.
  radius = lerp(c[6].x, radius, saturate(blockers / 4.0));
  float lit = 0.0;
  for (int j = 0; j < 24; ++j) lit += Lit(light.xy + Disc(j, 24.0) * radius, light.xy, reference, slope);
  float shadow = 1.0 - lit / 24.0;

  // Nothing beyond the map's edge, on the sky, or outside the map's depth.
  float2 edge = min(light.xy, 1.0 - light.xy);
  shadow *= saturate(min(edge.x, edge.y) * 24.0) * step(z, 0.99999) * step(light.z, 1.0);
  return float4(lerp(float3(1.0, 1.0, 1.0), c[7].rgb, shadow * c[2].z), 1.0);
}

struct SpriteOut { float4 position : POSITION; float2 uv : TEXCOORD0; float3 light : TEXCOORD1; };
// A vertex the game already placed on screen, drawn again where it was, a hair nearer: the depth the device computes
// here is not bit for bit the one it wrote for the game's own vertex, and an equal-depth test would pass on some rows
// and fail on others, differently each frame. The margin is far below the step between two sprite layers.
SpriteOut VSSprite(float4 screen : POSITION, float2 uv : TEXCOORD0, float3 world : TEXCOORD1) {
  float4 place = float4(world, 1.0);
  float w = 1.0 / screen.w;
  float2 clipXY = float2((screen.x - c[3].x) * c[3].z - 1.0, 1.0 - (screen.y - c[3].y) * c[3].w);
  SpriteOut o;
  o.position = float4(clipXY * w, max(screen.z - 0.00003, 0.0) * w, w);
  o.uv = uv;
  o.light = float3(dot(c[0], place) * 0.5 + 0.5, 0.5 - dot(c[1], place) * 0.5, dot(c[2], place));
  return o;
}
float4 PSSprite(float2 uv : TEXCOORD0, float3 light : TEXCOORD1) : COLOR0 {
  clip(tex2D(s0, uv).a - 0.5);
  float reference = light.z - 3.0 * c[6].y;
  float lit = 0.0;
  for (int i = 0; i < 8; ++i) lit += Lit(light.xy + Disc(i, 8.0) * 2.5 * c[6].x, light.xy, reference, float2(0.0, 0.0));
  float shadow = 1.0 - lit / 8.0;
  float2 edge = min(light.xy, 1.0 - light.xy);
  shadow *= saturate(min(edge.x, edge.y) * 24.0) * step(light.z, 1.0);
  return float4(lerp(float3(1.0, 1.0, 1.0), c[7].rgb, shadow * c[2].z), 1.0);
}
)";

    template <class T>
    void Release(T*& p) {
      if (p) {
        p->Release();
        p = nullptr;
      }
    }

    struct State {
      IDirect3DDevice9* device = nullptr;
      bool failed = false;
      UINT width = 0, height = 0;
      IDirect3DVertexShader9* casterVertex = nullptr;
      IDirect3DVertexShader9* screenVertex = nullptr;
      IDirect3DPixelShader9* solid = nullptr;
      IDirect3DPixelShader9* cutout = nullptr;
      IDirect3DPixelShader9* receive = nullptr;
      IDirect3DVertexShader9* spriteVertex = nullptr;
      IDirect3DPixelShader9* spriteReceive = nullptr;
      IDirect3DStateBlock9* saved = nullptr;
      IDirect3DTexture9* map = nullptr;
      IDirect3DSurface9* mapSurface = nullptr;
      IDirect3DSurface9* mapDepth = nullptr;
      IDirect3DTexture9* staticMap = nullptr;       // the map with the terrain and the models only
      IDirect3DSurface9* staticSurface = nullptr;
      bool staticReady = false;                     // staticMap is this frame's
      IDirect3DTexture9* sceneDepth = nullptr;      // INTZ, the size of the screen
      IDirect3DSurface9* sceneDepthSurface = nullptr;
      IDirect3DSurface9* ownDepth = nullptr;        // the device's depth buffer while sceneDepth replaces it
      IDirect3DVertexBuffer9* fixed = nullptr;
      unsigned fixedRevision = 0;
      unsigned fixedCount = 0;
    } g_state;

    ID3DBlob* Compile(const char* entry, const char* profile) {
      ID3DBlob* code = nullptr;
      ID3DBlob* errors = nullptr;
      if (FAILED(D3DCompile(kSource, sizeof(kSource) - 1, kName, nullptr, nullptr, entry, profile, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors)) && errors) {
        g_host->Log("%s: Direct3D 9 shadow shader %s: %s", kName, entry, static_cast<const char*>(errors->GetBufferPointer()));
      }
      Release(errors);
      return code;
    }

    IDirect3DVertexShader9* VertexShader(IDirect3DDevice9* device, const char* entry) {
      IDirect3DVertexShader9* shader = nullptr;
      if (ID3DBlob* code = Compile(entry, "vs_3_0")) {
        device->CreateVertexShader(static_cast<const DWORD*>(code->GetBufferPointer()), &shader);
        code->Release();
      }
      return shader;
    }

    IDirect3DPixelShader9* PixelShader(IDirect3DDevice9* device, const char* entry) {
      IDirect3DPixelShader9* shader = nullptr;
      if (ID3DBlob* code = Compile(entry, "ps_3_0")) {
        device->CreatePixelShader(static_cast<const DWORD*>(code->GetBufferPointer()), &shader);
        code->Release();
      }
      return shader;
    }

    void DropSceneDepth() {
      Release(g_state.sceneDepthSurface);
      Release(g_state.sceneDepth);
      g_state.width = g_state.height = 0;
    }

    void Fail(IDirect3DDevice9* device, const char* why) {
      g_host->Log("%s: Direct3D 9 shadows unavailable (%s)", kName, why);
      ReleaseShadowsDX9();
      g_state.device = device;
      g_state.failed = true;
    }

    bool Prepare(IDirect3DDevice9* device, UINT width, UINT height) {
      if (g_state.device != device) {
        ReleaseShadowsDX9();
        g_state.device = device;
      }
      if (g_state.failed) return false;
      if (!g_state.receive) {
        g_state.casterVertex = VertexShader(device, "VSCaster");
        g_state.screenVertex = VertexShader(device, "VSScreen");
        g_state.solid = PixelShader(device, "PSCasterSolid");
        g_state.cutout = PixelShader(device, "PSCasterCutout");
        g_state.receive = PixelShader(device, "PSReceive");
        g_state.spriteVertex = VertexShader(device, "VSSprite");
        g_state.spriteReceive = PixelShader(device, "PSSprite");
        if (!g_state.casterVertex || !g_state.screenVertex || !g_state.solid || !g_state.cutout || !g_state.receive ||
            !g_state.spriteVertex || !g_state.spriteReceive ||
            FAILED(device->CreateStateBlock(D3DSBT_ALL, &g_state.saved))) {
          Fail(device, "shader model 3 shaders could not be created");
          return false;
        }
        if (FAILED(device->CreateTexture(kMapSize, kMapSize, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R32F, D3DPOOL_DEFAULT, &g_state.map, nullptr)) ||
            FAILED(g_state.map->GetSurfaceLevel(0, &g_state.mapSurface)) ||
            FAILED(device->CreateTexture(kMapSize, kMapSize, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R32F, D3DPOOL_DEFAULT, &g_state.staticMap, nullptr)) ||
            FAILED(g_state.staticMap->GetSurfaceLevel(0, &g_state.staticSurface)) ||
            FAILED(device->CreateDepthStencilSurface(kMapSize, kMapSize, D3DFMT_D24X8, D3DMULTISAMPLE_NONE, 0, TRUE, &g_state.mapDepth, nullptr))) {
          Fail(device, "the depth map could not be created");
          return false;
        }
        g_host->Log("%s: Direct3D 9 shadows ready (%ux%u depth map)", kName, kMapSize, kMapSize);
      }
      if (g_state.width != width || g_state.height != height) {
        DropSceneDepth();
        if (FAILED(device->CreateTexture(width, height, 1, D3DUSAGE_DEPTHSTENCIL, kIntz, D3DPOOL_DEFAULT, &g_state.sceneDepth, nullptr)) ||
            FAILED(g_state.sceneDepth->GetSurfaceLevel(0, &g_state.sceneDepthSurface))) {
          Fail(device, "the graphics card has no readable depth buffer (INTZ)");
          return false;
        }
        g_state.width = width;
        g_state.height = height;
      }
      return true;
    }

    bool UploadFixed(IDirect3DDevice9* device, const ShadowCasters& casters) {
      if (g_state.fixedRevision == casters.fixedRevision && (g_state.fixed || casters.fixed.empty())) return true;
      Release(g_state.fixed);
      g_state.fixedRevision = casters.fixedRevision;
      g_state.fixedCount = 0;
      if (casters.fixed.empty()) return true;
      const UINT bytes = static_cast<UINT>(casters.fixed.size() * sizeof(ShadowVertex));
      void* memory = nullptr;
      if (FAILED(device->CreateVertexBuffer(bytes, D3DUSAGE_WRITEONLY, kCasterFvf, D3DPOOL_DEFAULT, &g_state.fixed, nullptr)) ||
          FAILED(g_state.fixed->Lock(0, bytes, &memory, 0))) {
        Release(g_state.fixed);
        return false;
      }
      std::memcpy(memory, casters.fixed.data(), bytes);
      g_state.fixed->Unlock();
      g_state.fixedCount = static_cast<unsigned>(casters.fixed.size());
      return true;
    }

    float Dot(const float* a, const float* b) {
      return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    }

    void Cross(const float* a, const float* b, float* out) {
      out[0] = a[1] * b[2] - a[2] * b[1];
      out[1] = a[2] * b[0] - a[0] * b[2];
      out[2] = a[0] * b[1] - a[1] * b[0];
    }

    struct Rows {
      float caster[4][4];    // c0-c3 of the caster pass
      float receiver[8][4];  // c0-c7 of the receiver pass
    };

    // world -> light as n . p + k, rewritten for a view-space point (view = B p + t).
    void ToView(const float* n, float k, const double inverse[3][3], const float* t, float* row) {
      for (int j = 0; j < 3; ++j) row[j] = static_cast<float>(n[0] * inverse[0][j] + n[1] * inverse[1][j] + n[2] * inverse[2][j]);
      row[3] = k - Dot(row, t);
    }

    bool Build(const ShadowView& view, UINT width, UINT height, Rows& rows) {
      // The light's axes: forward along its rays, right and up across them.
      const float forward[3] = {-view.towardsLight[0], -view.towardsLight[1], -view.towardsLight[2]};
      const float helper[3] = {std::fabs(forward[1]) < 0.99f ? 0.0f : 1.0f, std::fabs(forward[1]) < 0.99f ? 1.0f : 0.0f, 0.0f};
      float right[3], up[3];
      Cross(helper, forward, right);
      const float length = std::sqrt(Dot(right, right));
      if (!(length > 1e-6f) || !(view.radius > 0.0f)) return false;
      for (float& value : right) value /= length;
      Cross(forward, right, up);

      // The map moves with the focus in whole texels, so a caster always lands on the same texels: no shimmer.
      const float texel = 2.0f * view.radius / kMapSize;
      const float centreRight = std::round(Dot(view.focus, right) / texel) * texel;
      const float centreUp = std::round(Dot(view.focus, up) / texel) * texel;
      const float centreForward = Dot(view.focus, forward);
      const float inverseRadius = 1.0f / view.radius, inverseDepth = 0.5f / kDepthRange;

      rows = {};
      for (int i = 0; i < 3; ++i) {
        rows.caster[0][i] = right[i] * inverseRadius;
        rows.caster[1][i] = up[i] * inverseRadius;
        rows.caster[2][i] = forward[i] * inverseDepth;
      }
      rows.caster[0][3] = -centreRight * inverseRadius;
      rows.caster[1][3] = -centreUp * inverseRadius;
      rows.caster[2][3] = (kDepthRange - centreForward) * inverseDepth;
      rows.caster[3][0] = 1.0f / kMapSize;  // Direct3D 9's half-pixel shift, in clip units

      // view = B p + t; the receiver pass starts from view space, so each light row goes through B's inverse.
      const float* m = view.view;
      const double b[3][3] = {{m[0], m[3], m[6]}, {m[1], m[4], m[7]}, {m[2], m[5], m[8]}};
      const float t[3] = {m[9], m[10], m[11]};
      double inverse[3][3];
      const double det = b[0][0] * (b[1][1] * b[2][2] - b[1][2] * b[2][1]) - b[0][1] * (b[1][0] * b[2][2] - b[1][2] * b[2][0]) +
                         b[0][2] * (b[1][0] * b[2][1] - b[1][1] * b[2][0]);
      if (std::fabs(det) < 1e-12) return false;
      for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
          const int r0 = (j + 1) % 3, r1 = (j + 2) % 3, c0 = (i + 1) % 3, c1 = (i + 2) % 3;
          inverse[i][j] = (b[r0][c0] * b[r1][c1] - b[r0][c1] * b[r1][c0]) / det;
        }
      }
      float mapU[3], mapV[3];
      for (int i = 0; i < 3; ++i) {
        mapU[i] = 0.5f * rows.caster[0][i];
        mapV[i] = -0.5f * rows.caster[1][i];
      }
      const float scale = view.numerator * view.scaleX, scaleY = view.numerator * view.scaleY;
      if (std::fabs(scale) < 1e-6f || std::fabs(scaleY) < 1e-6f) return false;
      float (*r)[4] = rows.receiver;
      r[0][0] = 1.0f / width, r[0][1] = 1.0f / height, r[0][2] = static_cast<float>(width), r[0][3] = static_cast<float>(height);
      r[1][0] = 1.0f / scale, r[1][1] = -view.centerX / scale, r[1][2] = 1.0f / scaleY, r[1][3] = -view.centerY / scaleY;
      r[2][0] = view.offset;
      r[2][1] = 1.0067114f * view.numerator;
      r[2][2] = std::clamp(view.opacity, 0.0f, 1.0f);
      // A caster `d` units of depth before the receiver spreads its edge over d * tan(sun's half-angle); the sun is
      // drawn larger than life (about 2 degrees at softness 1), as games do, so the gradient is visible.
      r[2][3] = 2.0f * kDepthRange * 0.035f * std::max(view.softness, 0.0f) / (2.0f * view.radius);
      ToView(mapU, 0.5f * rows.caster[0][3] + 0.5f, inverse, t, r[3]);
      ToView(mapV, -0.5f * rows.caster[1][3] + 0.5f, inverse, t, r[4]);
      ToView(rows.caster[2], rows.caster[2][3], inverse, t, r[5]);
      const float texelUv = 1.0f / kMapSize;
      const float bias = (1.0f + 1.5f * texel) * inverseDepth;
      r[6][0] = texelUv;
      r[6][1] = bias;
      // The widest penumbra: 5 world units, and no more texels than the filter's samples cover without gaps.
      r[6][2] = std::min(5.0f / (2.0f * view.radius), 7.0f * texelUv);
      r[6][3] = 6.0f * bias / texelUv;  // a slope steeper than this is an edge between two surfaces, not a plane
      r[7][0] = 0.26f, r[7][1] = 0.30f, r[7][2] = 0.42f;  // the sky's light is left in the shade: cool, not black
      return true;
    }

    void DrawBatches(IDirect3DDevice9* device, const std::vector<ShadowBatch>& batches, const ShadowVertex* vertices, unsigned available) {
      for (const ShadowBatch& batch : batches) {
        if (batch.count < 3 || batch.first + batch.count > available) continue;
        device->SetTexture(0, batch.texture);
        device->SetPixelShader(batch.texture ? g_state.cutout : g_state.solid);
        if (vertices) {
          device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, batch.count / 3, vertices + batch.first, sizeof(ShadowVertex));
        } else {
          device->DrawPrimitive(D3DPT_TRIANGLELIST, batch.first, batch.count / 3);
        }
      }
    }
  }

  void ReleaseShadowsDX9() {
    DropSceneDepth();
    Release(g_state.ownDepth);
    Release(g_state.fixed);
    Release(g_state.staticSurface);
    Release(g_state.staticMap);
    Release(g_state.spriteReceive);
    Release(g_state.spriteVertex);
    Release(g_state.mapDepth);
    Release(g_state.mapSurface);
    Release(g_state.map);
    Release(g_state.saved);
    Release(g_state.receive);
    Release(g_state.cutout);
    Release(g_state.solid);
    Release(g_state.screenVertex);
    Release(g_state.casterVertex);
    g_state.device = nullptr;
    g_state.failed = false;
    g_state.fixedRevision = 0;
    g_state.fixedCount = 0;
    g_state.staticReady = false;
  }

  bool BeginSceneDepthDX9(IDirect3DDevice9* device) {
    IDirect3DSurface9* target = nullptr;
    D3DSURFACE_DESC desc;
    if (FAILED(device->GetRenderTarget(0, &target))) return false;
    const bool sized = SUCCEEDED(target->GetDesc(&desc));
    target->Release();
    if (!sized || !Prepare(device, desc.Width, desc.Height) || g_state.ownDepth) return false;
    if (FAILED(device->GetDepthStencilSurface(&g_state.ownDepth))) return false;
    if (FAILED(device->SetDepthStencilSurface(g_state.sceneDepthSurface))) {
      Release(g_state.ownDepth);
      return false;
    }
    device->Clear(0, nullptr, D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL, 0, 1.0f, 0);
    return true;
  }

  void EndSceneDepthDX9(IDirect3DDevice9* device) {
    g_state.staticReady = false;
    if (!g_state.ownDepth) return;
    device->SetDepthStencilSurface(g_state.ownDepth);
    Release(g_state.ownDepth);
  }

  IDirect3DTexture9* SceneDepthTextureDX9(IDirect3DDevice9* device) {
    return g_state.ownDepth && device == g_state.device ? g_state.sceneDepth : nullptr;
  }

  void DrawShadowsDX9(IDirect3DDevice9* device, const ShadowView& view, const ShadowCasters& casters) {
    Rows rows;
    g_state.staticReady = false;
    if (!g_state.ownDepth || device != g_state.device || !Build(view, g_state.width, g_state.height, rows) || !UploadFixed(device, casters)) return;
    IDirect3DSurface9* target = nullptr;
    if (FAILED(device->GetRenderTarget(0, &target))) return;
    if (FAILED(g_state.saved->Capture())) {
      target->Release();
      return;
    }

    // 1. The casters, seen from the sun.
    const DWORD common[][2] = {{D3DRS_ALPHABLENDENABLE, FALSE}, {D3DRS_ALPHATESTENABLE, FALSE}, {D3DRS_FOGENABLE, FALSE},
                               {D3DRS_CULLMODE, D3DCULL_NONE},   {D3DRS_STENCILENABLE, FALSE},   {D3DRS_SCISSORTESTENABLE, FALSE},
                               {D3DRS_SRGBWRITEENABLE, FALSE},   {D3DRS_CLIPPLANEENABLE, 0},     {D3DRS_FILLMODE, D3DFILL_SOLID},
                               {D3DRS_COLORWRITEENABLE, 0xF},    {D3DRS_ZENABLE, D3DZB_TRUE},    {D3DRS_ZWRITEENABLE, TRUE},
                               {D3DRS_ZFUNC, D3DCMP_LESSEQUAL},  {D3DRS_DEPTHBIAS, 0},           {D3DRS_SLOPESCALEDEPTHBIAS, 0}};
    for (const auto& state : common) device->SetRenderState(static_cast<D3DRENDERSTATETYPE>(state[0]), state[1]);
    for (DWORD stage = 0; stage < 2; ++stage) {
      device->SetSamplerState(stage, D3DSAMP_MINFILTER, D3DTEXF_POINT);
      device->SetSamplerState(stage, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
      device->SetSamplerState(stage, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
      device->SetSamplerState(stage, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
      device->SetSamplerState(stage, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
      device->SetSamplerState(stage, D3DSAMP_SRGBTEXTURE, FALSE);
    }
    device->SetTexture(1, nullptr);
    bool drawn = SUCCEEDED(device->SetRenderTarget(0, g_state.mapSurface)) && SUCCEEDED(device->SetDepthStencilSurface(g_state.mapDepth));
    if (drawn) {
      device->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFFFFFFFFu, 1.0f, 0);
      device->SetVertexShader(g_state.casterVertex);
      device->SetFVF(kCasterFvf);
      device->SetVertexShaderConstantF(0, &rows.caster[0][0], 4);
      if (g_state.fixed) {
        device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
        device->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
        device->SetStreamSource(0, g_state.fixed, 0, sizeof(ShadowVertex));
        DrawBatches(device, casters.fixedBatches, nullptr, g_state.fixedCount);
        device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        device->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
      }
      // The sprites are compared with the map as it is now, without themselves.
      g_state.staticReady = !casters.receivers.empty() && SUCCEEDED(device->StretchRect(g_state.mapSurface, nullptr, g_state.staticSurface, nullptr, D3DTEXF_NONE));
      DrawBatches(device, casters.movingBatches, casters.moving.data(), static_cast<unsigned>(casters.moving.size()));
    }

    // 2. The world's pixels the sun does not reach are darkened: the target is multiplied by the pass's colour.
    struct Vertex {
      float x, y, z, w, u, v;
    };
    static constexpr Vertex quad[4] = {{-1, 1, 0, 1, 0, 0}, {1, 1, 0, 1, 1, 0}, {-1, -1, 0, 1, 0, 1}, {1, -1, 0, 1, 1, 1}};
    device->SetTexture(0, nullptr);
    if (SUCCEEDED(device->SetRenderTarget(0, target)) && SUCCEEDED(device->SetDepthStencilSurface(nullptr)) && drawn) {
      device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
      device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
      device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
      device->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
      device->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
      device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ZERO);
      device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_SRCCOLOR);
      device->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE);
      device->SetVertexShader(g_state.screenVertex);
      device->SetPixelShader(g_state.receive);
      device->SetFVF(D3DFVF_XYZW | D3DFVF_TEX1);
      device->SetVertexShaderConstantF(0, &rows.receiver[0][0], 8);
      device->SetPixelShaderConstantF(0, &rows.receiver[0][0], 8);
      device->SetTexture(0, g_state.sceneDepth);
      device->SetTexture(1, g_state.map);
      device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(Vertex));
      device->SetTexture(0, nullptr);
      device->SetTexture(1, nullptr);
    }

    // The game's DeviceStateDX9 caches the device's state: everything goes back as it was. The render target and
    // the depth buffer are not part of a state block.
    device->SetRenderTarget(0, target);
    device->SetDepthStencilSurface(g_state.sceneDepthSurface);
    g_state.saved->Apply();
    target->Release();
  }

  void DrawSpriteShadowsDX9(IDirect3DDevice9* device, const ShadowView& view, const ShadowCasters& casters) {
    Rows rows;
    D3DVIEWPORT9 viewport;
    if (!g_state.staticReady || !g_state.ownDepth || device != g_state.device || !Build(view, g_state.width, g_state.height, rows) ||
        FAILED(device->GetViewport(&viewport)) || viewport.Width == 0 || viewport.Height == 0 || FAILED(g_state.saved->Capture())) {
      return;
    }
    // Multiplied onto the target where the sprite is the nearest thing drawn, and once per pixel: the stencil counts.
    const DWORD states[][2] = {
      {D3DRS_ALPHABLENDENABLE, TRUE},   {D3DRS_SEPARATEALPHABLENDENABLE, FALSE}, {D3DRS_BLENDOP, D3DBLENDOP_ADD},
      {D3DRS_SRCBLEND, D3DBLEND_ZERO},  {D3DRS_DESTBLEND, D3DBLEND_SRCCOLOR},    {D3DRS_ALPHATESTENABLE, FALSE},
      {D3DRS_FOGENABLE, FALSE},         {D3DRS_CULLMODE, D3DCULL_NONE},          {D3DRS_SCISSORTESTENABLE, FALSE},
      {D3DRS_SRGBWRITEENABLE, FALSE},   {D3DRS_CLIPPLANEENABLE, 0},              {D3DRS_FILLMODE, D3DFILL_SOLID},
      {D3DRS_ZENABLE, D3DZB_TRUE},      {D3DRS_ZWRITEENABLE, FALSE},             {D3DRS_ZFUNC, D3DCMP_LESSEQUAL},
      {D3DRS_DEPTHBIAS, 0},             {D3DRS_SLOPESCALEDEPTHBIAS, 0},          {D3DRS_STENCILENABLE, TRUE},
      {D3DRS_TWOSIDEDSTENCILMODE, FALSE}, {D3DRS_STENCILFUNC, D3DCMP_EQUAL},     {D3DRS_STENCILREF, 0},
      {D3DRS_STENCILMASK, 0xFF},        {D3DRS_STENCILWRITEMASK, 0xFF},          {D3DRS_STENCILPASS, D3DSTENCILOP_INCRSAT},
      {D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP}, {D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP},
      {D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE}};
    for (const auto& state : states) device->SetRenderState(static_cast<D3DRENDERSTATETYPE>(state[0]), state[1]);
    for (DWORD stage = 0; stage < 2; ++stage) {
      const DWORD filter = stage == 0 ? D3DTEXF_LINEAR : D3DTEXF_POINT;
      device->SetSamplerState(stage, D3DSAMP_MINFILTER, filter);
      device->SetSamplerState(stage, D3DSAMP_MAGFILTER, filter);
      device->SetSamplerState(stage, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
      device->SetSamplerState(stage, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
      device->SetSamplerState(stage, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
      device->SetSamplerState(stage, D3DSAMP_SRGBTEXTURE, FALSE);
    }
    rows.caster[3][0] = static_cast<float>(viewport.X), rows.caster[3][1] = static_cast<float>(viewport.Y);
    rows.caster[3][2] = 2.0f / viewport.Width, rows.caster[3][3] = 2.0f / viewport.Height;
    device->SetVertexShader(g_state.spriteVertex);
    device->SetPixelShader(g_state.spriteReceive);
    device->SetFVF(kReceiverFvf);
    device->SetVertexShaderConstantF(0, &rows.caster[0][0], 4);
    device->SetPixelShaderConstantF(0, &rows.receiver[0][0], 8);
    device->SetTexture(1, g_state.staticMap);
    const unsigned available = static_cast<unsigned>(casters.receivers.size());
    for (const ShadowBatch& batch : casters.receiverBatches) {
      if (!batch.texture || batch.count < 3 || batch.first + batch.count > available) continue;
      device->SetTexture(0, batch.texture);
      device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, batch.count / 3, casters.receivers.data() + batch.first, sizeof(ShadowReceiverVertex));
    }
    device->SetTexture(0, nullptr);
    device->SetTexture(1, nullptr);
    g_state.saved->Apply();
  }
}
