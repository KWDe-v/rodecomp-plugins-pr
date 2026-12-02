// The post-processing passes on a Direct3D 9 device (PostDX9.h); the game hooks that run them are in PostHooksDX9.cpp.
#include <d3d9.h>
#include <d3dcompiler.h>

#include "PostDX9.h"

#include "ColorLut.h"
#include "FrameState.h"
#include "PassConstants.h"
#include "Settings.h"
#include "Shaders.h"
#include "ShadowsDX9.h"

#include "RoPlugin.h"

#include <cstring>

namespace enhanced {
  namespace {
    template <class T>
    void Release(T*& p) {
      if (p) {
        p->Release();
        p = nullptr;
      }
    }

    struct Target {
      IDirect3DTexture9* texture = nullptr;
      IDirect3DSurface9* surface = nullptr;

      bool Create(IDirect3DDevice9* device, UINT width, UINT height) {
        return SUCCEEDED(device->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &texture, nullptr)) &&
               SUCCEEDED(texture->GetSurfaceLevel(0, &surface));
      }
      void Drop() {
        Release(surface);
        Release(texture);
      }
    };

    struct State {
      IDirect3DDevice9* device = nullptr;
      UINT width = 0;
      UINT height = 0;
      bool failed = false;
      unsigned revision = 0;  // g_settingsRevision the colour transforms were built for
      Target copy;
      Target bloom[2];
      IDirect3DVolumeTexture9* luts[2] = {};
      IDirect3DVertexShader9* vertex = nullptr;
      IDirect3DPixelShader9* bright = nullptr;
      IDirect3DPixelShader9* blur = nullptr;
      IDirect3DPixelShader9* final = nullptr;
      IDirect3DStateBlock9* saved = nullptr;
    } g_state;

    void DropSized() {
      g_state.copy.Drop();
      g_state.bloom[0].Drop();
      g_state.bloom[1].Drop();
      g_state.width = g_state.height = 0;
    }

    ID3DBlob* Compile(const char* entry, const char* profile) {
      ID3DBlob* code = nullptr;
      ID3DBlob* errors = nullptr;
      if (FAILED(D3DCompile(kShaderSource, kShaderSourceLength, kName, nullptr, nullptr, entry, profile, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors)) &&
          errors) {
        g_host->Log("%s: Direct3D 9 shader %s: %s", kName, entry, static_cast<const char*>(errors->GetBufferPointer()));
      }
      Release(errors);
      return code;
    }

    IDirect3DPixelShader9* CompilePixelShader(IDirect3DDevice9* device, const char* entry) {
      IDirect3DPixelShader9* shader = nullptr;
      if (ID3DBlob* code = Compile(entry, "ps_3_0")) {
        device->CreatePixelShader(static_cast<const DWORD*>(code->GetBufferPointer()), &shader);
        code->Release();
      }
      return shader;
    }

    IDirect3DVertexShader9* CompileVertexShader(IDirect3DDevice9* device) {
      IDirect3DVertexShader9* shader = nullptr;
      if (ID3DBlob* code = Compile("VSMain", "vs_3_0")) {
        device->CreateVertexShader(static_cast<const DWORD*>(code->GetBufferPointer()), &shader);
        code->Release();
      }
      return shader;
    }

    // Built in system memory, then copied to the default pool (a 9Ex device has no managed pool).
    IDirect3DVolumeTexture9* CreateLut(IDirect3DDevice9* device, Lut which) {
      IDirect3DVolumeTexture9* staging = nullptr;
      IDirect3DVolumeTexture9* lut = nullptr;
      if (FAILED(device->CreateVolumeTexture(LutSize, LutSize, LutSize, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &staging, nullptr))) {
        return nullptr;
      }
      D3DLOCKED_BOX box;
      if (SUCCEEDED(staging->LockBox(0, &box, nullptr, 0))) {
        static std::uint32_t texels[LutSize * LutSize * LutSize];
        BuildLut(which, texels);
        for (unsigned z = 0; z < LutSize; ++z) {
          for (unsigned y = 0; y < LutSize; ++y) {
            std::memcpy(static_cast<std::uint8_t*>(box.pBits) + z * box.SlicePitch + y * box.RowPitch, &texels[(z * LutSize + y) * LutSize],
                        LutSize * 4);
          }
        }
        staging->UnlockBox(0);
        if (SUCCEEDED(device->CreateVolumeTexture(LutSize, LutSize, LutSize, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &lut, nullptr)) &&
            FAILED(device->UpdateTexture(staging, lut))) {
          Release(lut);
        }
      }
      Release(staging);
      return lut;
    }

    bool Prepare(IDirect3DDevice9* device, UINT width, UINT height) {
      if (g_state.device != device) {
        ReleasePostDX9();
        g_state.device = device;
      }
      if (g_state.failed) {
        return false;
      }
      if (!g_state.final) {
        g_state.vertex = CompileVertexShader(device);
        g_state.bright = CompilePixelShader(device, "PSBright");
        g_state.blur = CompilePixelShader(device, "PSBlur");
        g_state.final = CompilePixelShader(device, "PSFinal");
        g_state.luts[0] = CreateLut(device, Lut::Weather);
        g_state.luts[1] = CreateLut(device, Lut::Grade);
        if (!g_state.vertex || !g_state.bright || !g_state.blur || !g_state.final || !g_state.luts[0] || !g_state.luts[1] ||
            FAILED(device->CreateStateBlock(D3DSBT_ALL, &g_state.saved))) {
          g_host->Log("%s: Direct3D 9 post-processing unavailable (shader model 3 shaders or textures could not be created)", kName);
          ReleasePostDX9();
          g_state.device = device;
          g_state.failed = true;
          return false;
        }
        g_state.revision = g_settingsRevision;
        g_host->Log("%s: Direct3D 9 post-processing ready", kName);
      }
      if (g_state.revision != g_settingsRevision) {
        // The settings changed in the panel: the colour transforms are functions of them.
        g_state.revision = g_settingsRevision;
        Release(g_state.luts[0]);
        Release(g_state.luts[1]);
        g_state.luts[0] = CreateLut(device, Lut::Weather);
        g_state.luts[1] = CreateLut(device, Lut::Grade);
        if (!g_state.luts[0] || !g_state.luts[1]) {
          g_host->Log("%s: Direct3D 9 colour transforms could not be rebuilt; post-processing is off", kName);
          ReleasePostDX9();
          g_state.device = device;
          g_state.failed = true;
          return false;
        }
      }
      if (g_state.width != width || g_state.height != height || (g_settings.Bloom() && !g_state.bloom[0].texture)) {
        DropSized();
        const UINT bw = (width + BloomDivisor - 1) / BloomDivisor;
        const UINT bh = (height + BloomDivisor - 1) / BloomDivisor;
        if (!g_state.copy.Create(device, width, height) || (g_settings.Bloom() &&
            (!g_state.bloom[0].Create(device, bw, bh) || !g_state.bloom[1].Create(device, bw, bh)))) {
          DropSized();
          return false;
        }
        g_state.width = width;
        g_state.height = height;
      }
      return true;
    }

    struct Vertex {
      float x, y, z, w, u, v;
    };

    // One full-target quad; the render target's own viewport is set by SetRenderTarget.
    bool Pass(IDirect3DDevice9* device, IDirect3DSurface9* target, IDirect3DTexture9* source, IDirect3DPixelShader9* shader, const Constants& constants) {
      static constexpr Vertex quad[4] = {{-1, 1, 0, 1, 0, 0}, {1, 1, 0, 1, 1, 0}, {-1, -1, 0, 1, 0, 1}, {1, -1, 0, 1, 1, 1}};
      return SUCCEEDED(device->SetTexture(0, nullptr)) && SUCCEEDED(device->SetRenderTarget(0, target)) &&
             SUCCEEDED(device->SetTexture(0, source)) && SUCCEEDED(device->SetPixelShader(shader)) &&
             SUCCEEDED(device->SetVertexShaderConstantF(0, &constants.k[0][0], ConstantCount)) &&
             SUCCEEDED(device->SetPixelShaderConstantF(0, &constants.k[0][0], ConstantCount)) &&
             SUCCEEDED(device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(Vertex)));
    }
  }

  void ReleasePostDX9() {
    DropSized();
    Release(g_state.luts[0]);
    Release(g_state.luts[1]);
    Release(g_state.vertex);
    Release(g_state.bright);
    Release(g_state.blur);
    Release(g_state.final);
    Release(g_state.saved);
    g_state.device = nullptr;
    g_state.failed = false;
  }

  void RunPostDX9(IDirect3DDevice9* device) {
    IDirect3DSurface9* backBuffer = nullptr;
    if (FAILED(device->GetRenderTarget(0, &backBuffer))) {
      return;
    }
    D3DSURFACE_DESC desc;
    if (FAILED(backBuffer->GetDesc(&desc)) || !Prepare(device, desc.Width, desc.Height) || FAILED(g_state.saved->Capture()) || FAILED(device->EndScene())) {
      backBuffer->Release();
      return;
    }
    // StretchRect is not allowed inside a scene: the passes run between two scenes of the same frame.
    const HRESULT copied = device->StretchRect(backBuffer, nullptr, g_state.copy.surface, nullptr, D3DTEXF_NONE);
    if (FAILED(device->BeginScene()) || FAILED(copied)) {
      backBuffer->Release();
      return;
    }

    // Everything the passes change is put back for the game's DeviceStateDX9, whose cache must stay true. A state block
    // holds every render, sampler and texture stage state, the textures, shaders, FVF and viewport; the render target
    // and depth buffer are put back by hand.
    IDirect3DSurface9* depth = nullptr;
    const HRESULT depthResult = device->GetDepthStencilSurface(&depth);
    if ((FAILED(depthResult) && depthResult != D3DERR_NOTFOUND) || FAILED(device->SetDepthStencilSurface(nullptr))) {
      Release(depth);
      backBuffer->Release();
      return;
    }

    device->SetVertexShader(g_state.vertex);
    device->SetFVF(D3DFVF_XYZW | D3DFVF_TEX1);
    const DWORD states[][2] = {{D3DRS_ZENABLE, D3DZB_FALSE}, {D3DRS_ZWRITEENABLE, FALSE},     {D3DRS_ALPHABLENDENABLE, FALSE},
                               {D3DRS_ALPHATESTENABLE, FALSE}, {D3DRS_FOGENABLE, FALSE},      {D3DRS_CULLMODE, D3DCULL_NONE},
                               {D3DRS_STENCILENABLE, FALSE}, {D3DRS_SCISSORTESTENABLE, FALSE}, {D3DRS_SRGBWRITEENABLE, FALSE},
                               {D3DRS_CLIPPLANEENABLE, 0}, {D3DRS_FILLMODE, D3DFILL_SOLID}, {D3DRS_COLORWRITEENABLE, 0xF}};
    for (const auto& state : states) {
      device->SetRenderState(static_cast<D3DRENDERSTATETYPE>(state[0]), state[1]);
    }
    for (DWORD stage = 0; stage < 5; ++stage) {
      const DWORD filter = stage == 4 ? D3DTEXF_POINT : D3DTEXF_LINEAR;  // 4: the depth buffer
      device->SetSamplerState(stage, D3DSAMP_MINFILTER, filter);
      device->SetSamplerState(stage, D3DSAMP_MAGFILTER, filter);
      device->SetSamplerState(stage, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
      device->SetSamplerState(stage, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
      device->SetSamplerState(stage, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
      device->SetSamplerState(stage, D3DSAMP_ADDRESSW, D3DTADDRESS_CLAMP);
      device->SetSamplerState(stage, D3DSAMP_SRGBTEXTURE, FALSE);
    }

    const UINT bw = (desc.Width + BloomDivisor - 1) / BloomDivisor;
    const UINT bh = (desc.Height + BloomDivisor - 1) / BloomDivisor;
    Constants constants;
    bool ready = true;
    if (g_settings.Bloom()) {
      FillPassConstants(constants, bw, bh, 1.0f / desc.Width, 1.0f / desc.Height);
      ready = Pass(device, g_state.bloom[0].surface, g_state.copy.texture, g_state.bright, constants);
      FillPassConstants(constants, bw, bh, 1.0f / bw, 0.0f);
      ready = ready && Pass(device, g_state.bloom[1].surface, g_state.bloom[0].texture, g_state.blur, constants);
      FillPassConstants(constants, bw, bh, 0.0f, 1.0f / bh);
      ready = ready && Pass(device, g_state.bloom[0].surface, g_state.bloom[1].texture, g_state.blur, constants);
    }

    if (ready && SUCCEEDED(device->SetRenderTarget(0, backBuffer)) && SUCCEEDED(device->SetTexture(1, g_state.bloom[0].texture)) &&
        SUCCEEDED(device->SetTexture(2, g_state.luts[0])) && SUCCEEDED(device->SetTexture(3, g_state.luts[1]))) {
      FillFinalConstants(constants, desc.Width, desc.Height);
      // The tilt-shift reads the world's depth buffer when this frame was drawn into the readable one.
      IDirect3DTexture9* sceneDepth = g_settings.tiltShift > 0.0f ? SceneDepthTextureDX9(device) : nullptr;
      if (sceneDepth && SUCCEEDED(device->SetTexture(4, sceneDepth))) {
        constants.k[8][3] = g_frame.depthDecode[0];
        constants.k[9][3] = g_frame.depthDecode[1];
      }
      Pass(device, backBuffer, g_state.copy.texture, g_state.final, constants);
      device->SetTexture(4, nullptr);
    }

    device->SetRenderTarget(0, backBuffer);
    device->SetDepthStencilSurface(depth);
    g_state.saved->Apply();
    if (depth) {
      depth->Release();
    }
    backBuffer->Release();
  }
}
