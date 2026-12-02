// The post-processing passes on a Direct3D 9 device. Independent of the game: they read the settings and the frame's
// constants (PassConstants), so they also run outside the client.
#ifndef RAGEXE_PLUGIN_ENHANCEDGRAPHICS_POSTDX9_H
#define RAGEXE_PLUGIN_ENHANCEDGRAPHICS_POSTDX9_H

struct IDirect3DDevice9;

namespace enhanced {
  // On the device's current render target (the back buffer), inside a scene; every device state it changes, the
  // render target and depth buffer included, is put back.
  void RunPostDX9(IDirect3DDevice9* device);
  // Releases every resource; before the device is closed or reset.
  void ReleasePostDX9();
}

#endif
