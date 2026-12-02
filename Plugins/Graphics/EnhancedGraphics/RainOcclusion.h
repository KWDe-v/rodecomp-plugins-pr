// What rain lands on: a top-down height map of the map, the technique shipped engines use to keep rain from falling
// through roofs and trees (Remember Me's depth map from above, Alan Wake 2's world height buffer).
// Each texel holds the highest model surface above that spot: every triangle of the map's static models (buildings,
// trees, bridges) is rasterised into it once, as the game publishes the model. A drop ends at the first of that
// surface, the water's surface and the terrain.
#ifndef RAGEXE_PLUGIN_ENHANCEDGRAPHICS_RAINOCCLUSION_H
#define RAGEXE_PLUGIN_ENHANCEDGRAPHICS_RAINOCCLUSION_H

class CWorld;
struct RoHostApi;

namespace enhanced {
  enum class Surface { Ground, Model, Water };

  struct RainHit {
    float height;  // world y of the first surface a falling drop meets; y grows downwards
    Surface surface;
  };

  // CWorld::OnExitFrame (hooked): forgets the map being unloaded, here, in the shadows and in the sprite in-betweens.
  bool InstallRainOcclusion(const RoHostApi* host);
  // Once per frame: starts the map of a new world, and adds the models published since the last call.
  void PrepareRainOcclusion(CWorld& world);
  // The surface under (x, z), after PrepareRainOcclusion this frame.
  RainHit RainSurface(float x, float z);
}

#endif
