#include <d3d9.h>
#include <d3dcompiler.h>

#include "WaterDX9.h"

#include "Settings.h"

#include "RoPlugin.h"

#include <algorithm>

namespace enhanced {
  namespace {
    constexpr DWORD kFvf = D3DFVF_XYZW | D3DFVF_DIFFUSE | D3DFVF_SPECULAR | D3DFVF_TEX2 | D3DFVF_TEXCOORDSIZE2(0) | D3DFVF_TEXCOORDSIZE3(1);

    // Vertex: v0 the viewport (x, y, 2/width, 2/height), v1.x the projection's depth numerator.
    // Pixel:  c0 1/width, 1/height, 1/tile, seconds     c1 eye, strength
    //         c2 towards the light, fog (0 or 1)        c3 depth decode offset, scale
    //         c4 sky    c5 sun    c6 fog colour
    // s0 the game's water texture, s2 the picture so far, s3 the world's depth buffer.
    const char kSource[] = R"(
float4 v[2] : register(c0);
struct WaterOut { float4 position : POSITION; float4 diffuse : COLOR0; float4 specular : COLOR1; float2 uv : TEXCOORD0; float4 world : TEXCOORD1; };
// A vertex the game already placed on screen, drawn exactly where it is; its view depth goes along.
WaterOut VSWater(float4 screen : POSITION, float4 diffuse : COLOR0, float4 specular : COLOR1, float2 uv : TEXCOORD0, float3 world : TEXCOORD1) {
  float w = 1.0 / screen.w;
  float2 clipXY = float2((screen.x - v[0].x) * v[0].z - 1.0, 1.0 - (screen.y - v[0].y) * v[0].w);
  WaterOut o;
  o.position = float4(clipXY * w, screen.z * w, w);
  o.diffuse = diffuse;
  o.specular = specular;
  o.uv = uv;
  o.world = float4(world, v[1].x * w);
  return o;
}

float4 c[7] : register(c0);
sampler2D s0 : register(s0);
sampler2D s2 : register(s2);
sampler2D s3 : register(s3);

// The texture repeats: the pass sets its sampler to wrap (the game maps one repeat onto 4 cells and clamps).
float3 Surface(float2 uv) { return tex2Dlod(s0, float4(uv, 0.0, 0.0)).rgb; }
float Relief(float2 uv) { return dot(Surface(uv), float3(0.299, 0.587, 0.114)); }
float SceneDepth(float2 uv) { return c[3].x / max(1.0 - tex2Dlod(s3, float4(uv, 0.0, 0.0)).r / c[3].y, 0.000001); }
// The slope of one travelling wave: direction, length and height in world units, speed in radians per second.
float2 Wave(float2 xz, float2 direction, float waveLength, float height, float speed) {
  float k = 6.2831853 / waveLength;
  return direction * (height * k * cos(dot(direction, xz) * k - c[0].w * speed));
}

float4 PSWater(float4 diffuse : COLOR0, float4 specular : COLOR1, float2 uv : TEXCOORD0, float4 world : TEXCOORD1, float2 pixel : VPOS) : COLOR0 {
  float2 screen = (pixel + 0.5) * c[0].xy;
  float depth = world.w;
  float behind = SceneDepth(screen);
  // The game's depth test: the pass draws with it off, to read the depth buffer.
  clip(behind - depth);

  float3 toEye = c[1].xyz - world.xyz;
  float3 view = normalize(toEye);
  float time = c[0].w, strength = c[1].w;

  // The surface's slope: four waves across the water, and the texture's own relief drifting two ways (whole
  // multiples of its coordinates, so it joins across the texture's repeats).
  float2 slope = Wave(world.xz, float2(0.8, 0.6), 45.0, 0.55, 1.1) + Wave(world.xz, float2(-0.5, 0.866), 28.0, 0.35, 1.5) +
                 Wave(world.xz, float2(0.3, -0.954), 15.0, 0.18, 2.2) + Wave(world.xz, float2(-0.914, -0.406), 8.0, 0.09, 3.1);
  float2 a = uv + time * float2(0.013, 0.009), b = uv * 2.0 - time * float2(0.011, 0.016);
  float texel = 1.0 / 96.0;
  float reliefA = Relief(a), reliefB = Relief(b);
  slope += (float2(Relief(a + float2(texel, 0.0)), Relief(a + float2(0.0, texel))) - reliefA +
            float2(Relief(b + float2(texel, 0.0)), Relief(b + float2(0.0, texel))) - reliefB) * 2.2;
  slope *= strength;
  // World y grows downwards: up is -y.
  float3 normal = normalize(float3(-slope.x, -1.0, -slope.y));

  // How much water is under the pixel, straight down: the bottom lies further along the view ray.
  float height = world.y - c[1].y;
  float deep = max((behind / depth - 1.0) * height, 0.0);

  // The bottom, seen where the bent ray lands; not when that lands on something in front of the water.
  float2 bent = screen + slope * 0.035 * saturate(deep * 0.2);
  float bentBehind = SceneDepth(bent);
  if (bentBehind < depth) {
    bent = screen;
    bentBehind = behind;
  }
  float bentDeep = max((bentBehind / depth - 1.0) * height, 0.0);
  float3 bottom = tex2Dlod(s2, float4(bent, 0.0, 0.0)).rgb;
  // Caustics: the sun focused by the waves onto the bottom, strongest in the shallows.
  float2 floorUv = (world.xz - toEye.xz * (bentBehind / depth - 1.0)) * c[0].z;
  float caustics = Relief(floorUv * 1.5 + time * float2(0.021, 0.013)) * Relief(floorUv * 1.5 - time * float2(0.017, 0.024) + 0.37);
  bottom *= 1.0 + smoothstep(0.22, 0.60, caustics) * 0.9 * saturate(bentDeep * 0.6) * exp(-bentDeep * 0.07) * strength;
  // Water takes red first, then green.
  bottom *= exp(-bentDeep * float3(0.085, 0.040, 0.028));

  // The game's texture is the water's own colour, drifting with the waves; it takes over as the water deepens.
  float3 surface = Surface(uv + slope * 0.06) * diffuse.rgb;
  float3 colour = lerp(bottom, surface, (1.0 - exp(-bentDeep * 0.13)) * (0.55 + 0.45 * diffuse.a));

  // The sky at grazing angles, and the sun's glints.
  float facing = saturate(dot(normal, view));
  float fresnel = 0.02 + 0.98 * pow(1.0 - facing, 5.0);
  colour = lerp(colour, c[4].rgb, saturate(fresnel * 1.6) * strength);
  float glint = pow(saturate(dot(normal, normalize(c[2].xyz + view))), 180.0);
  colour += c[5].rgb * glint * 1.4 * strength;

  // Foam lapping at the shore: bands moving in, broken up by the texture's relief.
  float shore = saturate(1.0 - deep / 3.5);
  float lap = 0.5 + 0.5 * sin(deep * 2.4 + time * 1.7 + reliefA * 5.0);
  float foam = smoothstep(0.45, 0.85, shore * (0.55 + 0.6 * lap) + (reliefB - 0.5) * 0.5 * shore);
  colour = lerp(colour, float3(0.94, 0.97, 1.0) * diffuse.rgb, foam * 0.8 * strength);

  if (c[2].w > 0.5) colour = lerp(c[6].rgb, colour, specular.a);
  // A soft edge where the water meets the land.
  return float4(colour, saturate(deep / 0.7));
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
      IDirect3DVertexShader9* vertex = nullptr;
      IDirect3DPixelShader9* pixel = nullptr;
      IDirect3DTexture9* copy = nullptr;
      IDirect3DSurface9* copySurface = nullptr;
      // What a run changed, to put back.
      bool running = false;
      IDirect3DVertexShader9* savedVertex = nullptr;
      IDirect3DPixelShader9* savedPixel = nullptr;
      DWORD savedFvf = 0, savedDepthTest = 0, savedAddressU = 0, savedAddressV = 0;
      IDirect3DSurface9* savedDepth = nullptr;
    } g_state;

    ID3DBlob* Compile(const char* entry, const char* profile) {
      ID3DBlob* code = nullptr;
      ID3DBlob* errors = nullptr;
      if (FAILED(D3DCompile(kSource, sizeof(kSource) - 1, kName, nullptr, nullptr, entry, profile, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors)) && errors) {
        g_host->Log("%s: Direct3D 9 water shader %s: %s", kName, entry, static_cast<const char*>(errors->GetBufferPointer()));
      }
      Release(errors);
      return code;
    }

    void Fail(IDirect3DDevice9* device, const char* why) {
      g_host->Log("%s: Direct3D 9 water unavailable (%s); the game's water is kept", kName, why);
      ReleaseWaterDX9();
      g_state.device = device;
      g_state.failed = true;
    }

    bool Prepare(IDirect3DDevice9* device, UINT width, UINT height) {
      if (g_state.device != device) {
        ReleaseWaterDX9();
        g_state.device = device;
      }
      if (g_state.failed) return false;
      if (!g_state.pixel) {
        if (ID3DBlob* code = Compile("VSWater", "vs_3_0")) {
          device->CreateVertexShader(static_cast<const DWORD*>(code->GetBufferPointer()), &g_state.vertex);
          code->Release();
        }
        if (ID3DBlob* code = Compile("PSWater", "ps_3_0")) {
          device->CreatePixelShader(static_cast<const DWORD*>(code->GetBufferPointer()), &g_state.pixel);
          code->Release();
        }
        if (!g_state.vertex || !g_state.pixel) {
          Fail(device, "shader model 3 shaders could not be created");
          return false;
        }
        g_host->Log("%s: Direct3D 9 water ready", kName);
      }
      if (g_state.width != width || g_state.height != height) {
        Release(g_state.copySurface);
        Release(g_state.copy);
        g_state.width = g_state.height = 0;
        if (FAILED(device->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &g_state.copy, nullptr)) ||
            FAILED(g_state.copy->GetSurfaceLevel(0, &g_state.copySurface))) {
          Fail(device, "the picture could not be copied");
          return false;
        }
        g_state.width = width;
        g_state.height = height;
      }
      return true;
    }
  }

  void ReleaseWaterDX9() {
    Release(g_state.savedVertex);
    Release(g_state.savedPixel);
    Release(g_state.copySurface);
    Release(g_state.copy);
    Release(g_state.pixel);
    Release(g_state.vertex);
    g_state = {};
  }

  bool BeginWaterDX9(IDirect3DDevice9* device, IDirect3DTexture9* sceneDepth, const WaterFrame& frame, bool copyScene) {
    if (g_state.running || !sceneDepth) return false;
    IDirect3DSurface9* target = nullptr;
    D3DSURFACE_DESC desc;
    D3DVIEWPORT9 viewport;
    if (FAILED(device->GetRenderTarget(0, &target))) return false;
    if (FAILED(target->GetDesc(&desc)) || !Prepare(device, desc.Width, desc.Height) || FAILED(device->GetViewport(&viewport)) || viewport.Width == 0 ||
        viewport.Height == 0) {
      target->Release();
      return false;
    }
    if (copyScene) {
      // StretchRect is not allowed inside a scene.
      const bool ended = SUCCEEDED(device->EndScene());
      const HRESULT copied = ended ? device->StretchRect(target, nullptr, g_state.copySurface, nullptr, D3DTEXF_NONE) : E_FAIL;
      if (!ended || FAILED(device->BeginScene()) || FAILED(copied)) {
        target->Release();
        Fail(device, "the picture could not be copied");
        return false;
      }
    }
    target->Release();

    device->GetVertexShader(&g_state.savedVertex);
    device->GetPixelShader(&g_state.savedPixel);
    device->GetFVF(&g_state.savedFvf);
    device->GetRenderState(D3DRS_ZENABLE, &g_state.savedDepthTest);
    device->GetSamplerState(0, D3DSAMP_ADDRESSU, &g_state.savedAddressU);
    device->GetSamplerState(0, D3DSAMP_ADDRESSV, &g_state.savedAddressV);
    // The depth buffer is read as a texture, so it is not the device's while the water is drawn: the shader does the
    // depth test.
    device->GetDepthStencilSurface(&g_state.savedDepth);
    device->SetDepthStencilSurface(nullptr);
    device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
    device->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
    device->SetVertexShader(g_state.vertex);
    device->SetPixelShader(g_state.pixel);
    device->SetFVF(kFvf);

    const float vertexRows[2][4] = {{static_cast<float>(viewport.X), static_cast<float>(viewport.Y), 2.0f / viewport.Width, 2.0f / viewport.Height},
                                    {frame.numerator, 0.0f, 0.0f, 0.0f}};
    const float pixelRows[7][4] = {
      {1.0f / g_state.width, 1.0f / g_state.height, 1.0f / std::max(frame.tile, 1.0f), frame.seconds},
      {frame.eye[0], frame.eye[1], frame.eye[2], std::clamp(frame.strength, 0.0f, 1.0f)},
      {frame.towardsLight[0], frame.towardsLight[1], frame.towardsLight[2], frame.fog ? 1.0f : 0.0f},
      {frame.depthDecode[0], frame.depthDecode[1], 0.0f, 0.0f},
      {frame.sky[0], frame.sky[1], frame.sky[2], 0.0f},
      {frame.sun[0], frame.sun[1], frame.sun[2], 0.0f},
      {frame.fogColor[0], frame.fogColor[1], frame.fogColor[2], 0.0f},
    };
    device->SetVertexShaderConstantF(0, &vertexRows[0][0], 2);
    device->SetPixelShaderConstantF(0, &pixelRows[0][0], 7);
    for (DWORD stage = 2; stage < 4; ++stage) {
      const DWORD filter = stage == 2 ? D3DTEXF_LINEAR : D3DTEXF_POINT;
      device->SetSamplerState(stage, D3DSAMP_MINFILTER, filter);
      device->SetSamplerState(stage, D3DSAMP_MAGFILTER, filter);
      device->SetSamplerState(stage, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
      device->SetSamplerState(stage, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
      device->SetSamplerState(stage, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
      device->SetSamplerState(stage, D3DSAMP_SRGBTEXTURE, FALSE);
    }
    device->SetTexture(2, g_state.copy);
    device->SetTexture(3, sceneDepth);
    g_state.running = true;
    return true;
  }

  void DrawWaterDX9(IDirect3DDevice9* device, const WaterVertex* quad) {
    if (g_state.running) device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(WaterVertex));
  }

  void EndWaterDX9(IDirect3DDevice9* device) {
    if (!g_state.running) return;
    g_state.running = false;
    device->SetTexture(2, nullptr);
    device->SetTexture(3, nullptr);
    device->SetDepthStencilSurface(g_state.savedDepth);
    Release(g_state.savedDepth);
    device->SetSamplerState(0, D3DSAMP_ADDRESSU, g_state.savedAddressU);
    device->SetSamplerState(0, D3DSAMP_ADDRESSV, g_state.savedAddressV);
    device->SetVertexShader(g_state.savedVertex);
    device->SetPixelShader(g_state.savedPixel);
    device->SetFVF(g_state.savedFvf);
    device->SetRenderState(D3DRS_ZENABLE, g_state.savedDepthTest);
    Release(g_state.savedVertex);
    Release(g_state.savedPixel);
  }
}
