// Water on a Direct3D 9 device: each quad of the game's water surface is drawn by a pixel shader instead of as a flat
// translucent texture. The game's water texture stays the surface's colour and the source of its fine ripples. Per pixel:
//   - how deep the water is there, from the world's depth buffer: clear in the shallows, the texture's colour in the
//     deep, a soft edge at the shore;
//   - the bottom seen through it, bent by the waves (a copy of the picture so far) and darkened as water absorbs light,
//     with caustics in the shallows;
//   - moving waves (four summed directional waves, and the texture's own relief drifting two ways) that reflect the
//     sky at grazing angles and glint in the sun;
//   - foam lapping where the water meets the land.
// Independent of the game: it takes plain vertices and numbers, so it also runs outside the client.
#ifndef RAGEXE_PLUGIN_ENHANCEDGRAPHICS_WATERDX9_H
#define RAGEXE_PLUGIN_ENHANCEDGRAPHICS_WATERDX9_H

struct IDirect3DDevice9;
struct IDirect3DTexture9;

namespace enhanced {
  // A corner as the game draws it (screen position, depth, rhw, colours, texture coordinates), with where it is in
  // the world.
  struct WaterVertex {
    float x, y, z, rhw;
    unsigned long diffuse, specular;  // specular's alpha: the game's fog factor (255: no fog)
    float u, v;
    float worldX, worldY, worldZ;
  };

  struct WaterFrame {
    float eye[3];            // the camera, world
    float towardsLight[3];   // unit, world
    float numerator;         // view depth = numerator / rhw (CRenderer::Project)
    float depthDecode[2];    // a depth buffer value z to a view depth: [0] / (1 - z / [1])
    float seconds;
    float strength;          // 0..1: waves, reflections, foam and caustics
    float tile;              // world units one repeat of the water texture covers
    float sky[3], sun[3];    // what the surface reflects
    float fogColor[3];
    bool fog;
  };

  // Before a run of water quads, inside a scene, with the game's alpha blending set and the water texture on stage 0.
  // sceneDepth: the world's depth buffer as a texture. copyScene: take a new copy of the picture to refract (the
  // first run of a frame must). False when the device cannot do it: nothing is changed.
  bool BeginWaterDX9(IDirect3DDevice9* device, IDirect3DTexture9* sceneDepth, const WaterFrame& frame, bool copyScene);
  // One quad: 4 vertices, a triangle strip.
  void DrawWaterDX9(IDirect3DDevice9* device, const WaterVertex* quad);
  // After the run: the shaders, vertex format, depth test and textures it changed are put back.
  void EndWaterDX9(IDirect3DDevice9* device);
  // Releases every resource; before the device is closed.
  void ReleaseWaterDX9();
}

#endif
