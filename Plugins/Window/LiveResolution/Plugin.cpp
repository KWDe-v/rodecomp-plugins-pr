// Applies a new resolution or full screen on/off from Settings > Graphics while the game runs, instead of the game's
// quit-and-restart. CUIGraphicsPage::ApplySettings (hooked) stores the new mode and, when the graphics page changed,
// sets g_restartClient, closes the connection and quits; its only caller, CUIGameSettingsUI::OnApply (inlined into the
// Apply button's lambda, not hookable), first asks MSI_GRAPHIC_SETTING_WARNING_RESTART.
// - ApplySettings: when only the mode or full screen changed (same graphics API and adapter), the detour stores them
//   the way the original does (the globals are also what the game saves on exit), then resizes in place: the window is
//   restyled and sized as InitApp creates it (after Rect, InitApp's window rectangle, which WindowProc's
//   WM_GETMINMAXINFO pins the window to), the render system is resized (below), CRenderer::SetSize recomputes the
//   viewport and projection, and the UI follows (UIWindowMgr's cached screen size, full-screen windows, windows left
//   outside the screen). Anything else, a window Windows keeps smaller than the mode, or a resize that fails, goes to
//   the original (restart).
// - LookupMessage (hooked): while the graphics page has only such a change, the restart warning is replaced by the
//   game's plain "apply these settings?" message, MSI_GRAPHIC_SETTING_APPLY.
// Render systems (RenderSystemHolder::system->Backend()):
// - 2, DirectX 9: DeviceOwnerDX9's presentation gets the new size and Windowed flag (full screen: the adapter's mode
//   of that size), then IDirect3DDevice9Ex::ResetEx, as DeviceOwnerDX9::CheckState does after a mode change. On a 9Ex
//   device every resource survives a reset; the back buffer is re-acquired and the reset's default render states are
//   replaced by the game's (DeviceStateDX9 re-read, SetInitialStates, UpdateMipmapFiltering, ClipFullscreenCursor).
// - 3, DirectX 12 (RendererDX12 plugin): RendererDX12_Resize, looked up in RendererDX12.dll so that plugin stays
//   optional.
// - 1, DirectX 7: DirectDraw has no reset. The size-dependent surfaces (primary, back, depth, capture) are released and
//   made again by the exe's own DeviceOwnerDX7::CreateSurfaces, after the cooperative level for the new mode; the
//   Direct3D device is pointed at the new render target, the depth buffer rebuilt as CreateDepth does, and the texture
//   cache reloaded because a display mode change loses video-memory surfaces.
#include "RoPlugin.h"

// RenderSystemDX9.h needs d3d9.h first; DirectX 7 is in ResizeDX7.cpp (d3d.h and d3d9.h cannot share a file).
#include <d3d9.h>

#include "ResizeDX7.h"

#include "Client/Application/ApplicationWindow.h"
#include "Client/Application/Launcher.h"
#include "Contents/Tables/MessageTable.h"
#include "Render/DX7/RenderSystemDX7.h"
#include "Render/DX9/DeviceOwnerDX9.h"
#include "Render/DX9/RenderSystemDX9.h"
#include "Render/DeviceContext/DCSurface.h"
#include "Render/Renderer.h"
#include "Render/RenderSystemBase.h"
#include "Resource/MSGSTRINGID.h"
#include "UI/GameSettings/GameSettingsUI.h"
#include "UI/Buttons/UIRadioButton.h"
#include "UI/Window/UIWindow.h"
#include "UI/Window/UIWindowMgr.h"

#include <windows.h>

#include <algorithm>

namespace {
  constexpr const char* kName = "LiveResolution";
  constexpr int kBackendDX7 = 1;
  constexpr int kBackendDX9 = 2;
  constexpr int kBackendDX12 = 3;

  const RoHostApi* g_host;
  void (GameSettingsUI::CUIGraphicsPage::*g_applySettings)();
  decltype(&LookupMessage) g_lookupMessage;
  // The exe's GetRenderSystemHolder: the header's inline copy would have its own empty static in this DLL.
  RenderSystemHolder* (*g_getRenderSystemHolder)();

  struct Mode {
    int width;
    int height;
    bool fullscreen;
  };

  // The window as InitApp creates it: a pop-up covering the mode in full screen, else a caption window with that
  // client size, centred on the screen.
  void PlaceWindow(const Mode& mode) {
    const DWORD style = mode.fullscreen ? WS_POPUP : WS_CLIPCHILDREN | WS_CAPTION | WS_MINIMIZEBOX;
    const LONG current = GetWindowLongA(hWnd, GWL_STYLE);
    // Keep what other plugins added (WindowFrame's resizable frame); only the caption/pop-up part follows the mode.
    const LONG kept = current & ~(WS_POPUP | WS_CAPTION | WS_BORDER | WS_DLGFRAME | WS_THICKFRAME | WS_SYSMENU | WS_MAXIMIZEBOX);
    const LONG next = mode.fullscreen ? (kept & ~(WS_THICKFRAME | WS_MINIMIZEBOX)) | static_cast<LONG>(style)
                                      : kept | static_cast<LONG>(style) | (current & (WS_THICKFRAME | WS_SYSMENU | WS_MAXIMIZEBOX));
    SetWindowLongA(hWnd, GWL_STYLE, next | WS_VISIBLE);

    RECT rect = {0, 0, mode.width, mode.height};
    AdjustWindowRectEx(&rect, static_cast<DWORD>(next), FALSE, static_cast<DWORD>(GetWindowLongA(hWnd, GWL_EXSTYLE)));
    const int outerWidth = rect.right - rect.left;
    const int outerHeight = rect.bottom - rect.top;
    int x = 0;
    int y = 0;
    if (!mode.fullscreen) {
      x = std::max(0, (GetSystemMetrics(SM_CXSCREEN) - outerWidth) / 2);
      y = std::max(0, (GetSystemMetrics(SM_CYSCREEN) - outerHeight) / 2);
    }
    SetRect(&Rect, x, y, x + outerWidth, y + outerHeight);
    SetWindowPos(hWnd, mode.fullscreen ? HWND_TOPMOST : HWND_NOTOPMOST, x, y, outerWidth, outerHeight, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
  }

  // The window's client area is what every render system presents into; true when it is exactly the mode.
  bool ClientIs(const Mode& mode) {
    RECT client;
    return GetClientRect(hWnd, &client) && client.right == mode.width && client.bottom == mode.height;
  }

  // DeviceOwnerDX9::CreateDevice's full screen mode: the adapter's X8R8G8B8 mode of that size, highest refresh rate.
  bool FindDisplayModeDX9(DeviceOwnerDX9& owner, const Mode& mode, D3DDISPLAYMODEEX& found) {
    D3DDISPLAYMODEFILTER filter = {sizeof(filter), D3DFMT_X8R8G8B8, D3DSCANLINEORDERING_PROGRESSIVE};
    bool any = false;
    for (D3DSCANLINEORDERING order : {D3DSCANLINEORDERING_PROGRESSIVE, D3DSCANLINEORDERING_INTERLACED}) {
      filter.ScanLineOrdering = order;
      const UINT count = owner.direct3D->GetAdapterModeCountEx(owner.adapter, &filter);
      for (UINT i = 0; i < count; ++i) {
        D3DDISPLAYMODEEX candidate = {sizeof(candidate)};
        if (SUCCEEDED(owner.direct3D->EnumAdapterModesEx(owner.adapter, &filter, i, &candidate)) &&
            candidate.Width == static_cast<UINT>(mode.width) && candidate.Height == static_cast<UINT>(mode.height) &&
            (!any || candidate.RefreshRate > found.RefreshRate)) {
          found = candidate;
          any = true;
        }
      }
      if (any) {
        return true;
      }
    }
    return false;
  }

  HRESULT ResizeDX9(CRenderSystemBase* system, const Mode& mode) {
    DeviceOwnerDX9& owner = static_cast<CRenderSystemDX9*>(system)->Device();
    if (!owner.device) {
      return E_FAIL;
    }
    D3DPRESENT_PARAMETERS presentation = owner.presentation;
    D3DDISPLAYMODEEX displayMode = owner.displayMode;
    presentation.Windowed = !mode.fullscreen;
    presentation.BackBufferWidth = mode.width;
    presentation.BackBufferHeight = mode.height;
    presentation.FullScreen_RefreshRateInHz = 0;
    if (mode.fullscreen) {
      if (!FindDisplayModeDX9(owner, mode, displayMode)) {
        g_host->Log("%s: the display has no %dx%d mode", kName, mode.width, mode.height);
        return E_INVALIDARG;
      }
      presentation.FullScreen_RefreshRateInHz = displayMode.RefreshRate;
    }

    // The back buffer reference must be gone before a reset.
    if (owner.backBuffer) {
      owner.backBuffer->Release();
      owner.backBuffer = nullptr;
    }
    const HRESULT result = owner.device->ResetEx(&presentation, mode.fullscreen ? &displayMode : nullptr);
    if (FAILED(result)) {
      // Back to the size the device had; the game keeps running at it.
      owner.device->ResetEx(&owner.presentation, owner.presentation.Windowed ? nullptr : &owner.displayMode);
      owner.AcquireBackBuffer();
      return result;
    }
    owner.presentation = presentation;
    owner.displayMode = displayMode;
    owner.lastPresent = D3D_OK;
    owner.AcquireBackBuffer();
    // A reset sets every render state to its default; the game's cache must not skip the ones it sets again.
    owner.state.Initialize(owner.device);
    owner.SetInitialStates();
    owner.UpdateMipmapFiltering();
    owner.ClipFullscreenCursor();
    return D3D_OK;
  }

  HRESULT ResizeDX12(CRenderSystemBase* system, const Mode& mode) {
    using Resize = long (*)(CRenderSystemBase*, unsigned, unsigned, bool);
    const HMODULE module = GetModuleHandleA("RendererDX12.dll");
    const auto resize = module ? reinterpret_cast<Resize>(GetProcAddress(module, "?RendererDX12_Resize@@YAJPAVCRenderSystemBase@@II_N@Z")) : nullptr;
    if (!resize) {
      g_host->Log("%s: RendererDX12 1.2.0 or later is needed to resize the DirectX 12 renderer", kName);
      return E_NOTIMPL;
    }
    return resize(system, mode.width, mode.height, mode.fullscreen);
  }

  // A position on one axis after a resize: a window centred on the screen stays centred, one in the far half keeps its
  // distance to that edge (the minimap's zoom bar, the cash shop button and the chat box are placed from the right or
  // bottom when created and never again), one in the near half stays put; then it is kept on the screen.
  int Anchored(int position, int size, int oldExtent, int newExtent) {
    const int before = position;
    const int after = oldExtent - (position + size);
    int next = position;
    if (std::abs(before - after) <= 2) {
      next = (newExtent - size) / 2;
    } else if (after < before) {
      next = newExtent - size - after;
    }
    return std::clamp(next, 0, std::max(0, newExtent - size));
  }

  // Everything sized or placed from the screen once rather than each frame.
  void FitInterface(int oldWidth, int oldHeight, const Mode& mode) {
    g_windowMgr.screenWidth = mode.width;
    g_windowMgr.screenHeight = mode.height;
    for (UIWindow* window : g_windowMgr.rendered) {
      if (!window) {
        continue;
      }
      WindowGeometry& geometry = window->geometry;
      // Windows the game sizes to the whole screen (map, video, wait screen) keep covering it.
      if (geometry.x == 0 && geometry.y == 0 && geometry.width == oldWidth && geometry.height == oldHeight) {
        window->SetSize(mode.width, mode.height);
        continue;
      }
      const int x = Anchored(geometry.x, geometry.width, oldWidth, mode.width);
      const int y = Anchored(geometry.y, geometry.height, oldHeight, mode.height);
      if (x != geometry.x || y != geometry.y) {
        window->Move(x, y);
      }
    }
  }

  // The page's pending change, when it is one this plugin applies live.
  bool LiveChange(GameSettingsUI::CUIGraphicsPage* page, Mode& mode) {
    if (!page || !page->IsModified()) {
      return false;
    }
    GameSettingsUI::CUIGroupGraphicsAPI* api = page->m_graphicsApi;
    GameSettingsUI::CUIGroupGraphics* graphics = page->m_graphics;
    RenderSystemHolder* holder = g_getRenderSystemHolder();
    if (!holder || !holder->system || api->m_pendingBackend != api->m_backend || !graphics->m_adapter.Matches(graphics->m_pendingAdapter)) {
      return false;
    }
    const int backend = holder->system->Backend();
    if (backend != kBackendDX7 && backend != kBackendDX9 && backend != kBackendDX12) {
      return false;
    }
    mode = {static_cast<int>(graphics->m_pendingMode.width), static_cast<int>(graphics->m_pendingMode.height), page->m_fullscreen->m_onButton->checked};
    return mode.width > 0 && mode.height > 0;
  }

  struct GraphicsPageHook : GameSettingsUI::CUIGraphicsPage {
    void ApplySettingsDetour() {
      Mode mode;
      if (!LiveChange(this, mode)) {
        (this->*g_applySettings)();
        return;
      }

      RenderSystemHolder* holder = g_getRenderSystemHolder();
      CRenderSystemBase* system = holder->system;
      const int backend = system->Backend();
      const Mode old = {static_cast<int>(system->Width()), static_cast<int>(system->Height()), g_configuredFullscreen != 0};

      PlaceWindow(mode);
      if (!mode.fullscreen && !ClientIs(mode)) {
        // Windows kept the window smaller (a mode larger than the desktop): the image would be stretched into it.
        RECT client;
        GetClientRect(hWnd, &client);
        g_host->Log("%s: the window can only be %ldx%ld, not %dx%d; restarting as the game does", kName, client.right, client.bottom,
                    mode.width, mode.height);
        PlaceWindow(old);
        (this->*g_applySettings)();
        return;
      }
      HRESULT result;
      switch (backend) {
      case kBackendDX9:
        result = ResizeDX9(system, mode);
        break;
      case kBackendDX12:
        result = ResizeDX12(system, mode);
        break;
      default:
        result = ResizeDX7(mode.width, mode.height, mode.fullscreen);
        break;
      }
      if (FAILED(result)) {
        g_host->Log("%s: resizing to %dx%d%s failed (0x%08X), restarting as the game does", kName, mode.width, mode.height,
                    mode.fullscreen ? " full screen" : "", static_cast<unsigned>(result));
        PlaceWindow(old);
        (this->*g_applySettings)();
        return;
      }

      // What the original stores, without the restart; the game writes these to its options on exit.
      GameSettingsUI::CUIGroupGraphics* graphics = this->m_graphics;
      graphics->m_mode = graphics->m_pendingMode;
      g_configuredScreenWidth = mode.width;
      g_configuredScreenHeight = mode.height;
      g_configuredBitsPerPixel = graphics->m_pendingMode.bitsPerPixel;
      g_configuredFullscreen = mode.fullscreen;
      g_viewportWidth = mode.width;
      g_viewportHeight = mode.height;

      g_renderer->SetSize(static_cast<int>(system->Width()), static_cast<int>(system->Height()));
      FitInterface(old.width, old.height, mode);
      g_host->Log("%s: now %ux%u%s", kName, system->Width(), system->Height(), mode.fullscreen ? " full screen" : "");
    }
  };

  // CUIGameSettingsUI::OnApply asks MSI_GRAPHIC_SETTING_WARNING_RESTART when the graphics page is modified. It is
  // asked right before ApplySettings, so the page is known from the settings window it belongs to.
  const char* LookupMessageDetour(int id) {
    if (id == MSI_GRAPHIC_SETTING_WARNING_RESTART) {
      auto* settings = static_cast<CUIGameSettingsUI*>(g_windowMgr.LookupWindow(WID_GAMESETTINGSUI));
      Mode mode;
      if (settings && LiveChange(settings->m_graphicsPage, mode)) {
        return g_lookupMessage(MSI_GRAPHIC_SETTING_APPLY);
      }
    }
    return g_lookupMessage(id);
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  g_getRenderSystemHolder = reinterpret_cast<RenderSystemHolder* (*)()>(host->Resolve("?GetRenderSystemHolder@@YAPAURenderSystemHolder@@XZ"));
  if (!g_getRenderSystemHolder) {
    host->Log("%s: GetRenderSystemHolder not found", kName);
    return false;
  }
  return ro::Hook(host, &GameSettingsUI::CUIGraphicsPage::ApplySettings, &GraphicsPageHook::ApplySettingsDetour, g_applySettings, kName) &&
         ro::Hook(host, &LookupMessage, &LookupMessageDetour, g_lookupMessage, kName);
}
