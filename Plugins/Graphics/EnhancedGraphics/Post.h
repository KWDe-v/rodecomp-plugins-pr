// The post-processing passes of each backend, run on the finished world image before the interface is drawn.
#ifndef RAGEXE_PLUGIN_ENHANCEDGRAPHICS_POST_H
#define RAGEXE_PLUGIN_ENHANCEDGRAPHICS_POST_H

struct RoHostApi;

namespace enhanced {
  // Direct3D 9: hooks CRendererDX9::DrawDepthQueue, to run the passes right before the first interface queue, and
  // DeviceOwnerDX9::Close, to release their resources with the device.
  bool InstallPostDX9(const RoHostApi* host);

  // Direct3D 12: registers the passes as RendererDX12's world-stage callback; false when RendererDX12 is not loaded or
  // is older than 1.3.0.
  bool InstallPostDX12();
}

#endif
