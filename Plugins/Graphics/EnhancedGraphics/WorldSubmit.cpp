#include "WorldSubmit.h"

#include "Settings.h"
#include "Shadows.h"
#include "Water.h"
#include "WorldFrame.h"

#include "RoPlugin.h"

#include "Render/Renderer.h"

namespace enhanced {
  namespace {
    void (CRenderer::*g_submit)(RenderCommand*, int);

    struct RendererHook : CRenderer {
      void SubmitDetour(RenderCommand* command, int flags) {
        if (InWorldRender()) {
          const Settings& s = g_settings;
          if (s.shadows > 0.0f) OnShadowSubmit(*this, command, flags);
          if (s.water > 0.0f) OnWaterSubmit(*this, command, flags);
        }
        (this->*g_submit)(command, flags);
      }
    };
  }

  bool InstallWorldSubmit(const RoHostApi* host) {
    return ro::Hook(host, &CRenderer::Submit, &RendererHook::SubmitDetour, g_submit, kName);
  }
}
