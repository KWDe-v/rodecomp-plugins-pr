// Shadow mapping on a Direct3D 9 device, as shipped engines do it (a depth map rendered from the sun, compared per
// pixel with percentage-closer soft shadows):
//   1. the scene's depth buffer is a texture (the INTZ format), so the world's pixels can be placed back in the world;
//   2. the casters (the map's terrain and models, and this frame's sprites) are drawn from the sun into a depth map
//      that follows the camera and moves in whole texels, so shadow edges do not shimmer;
//   3. one full-screen pass darkens the world's pixels the sun does not reach: a blocker search, a penumbra that widens
//      with the distance to the caster (contact hardening), and a Vogel-disc filter;
//   4. the sprites are drawn after that pass, so they are darkened one by one: each is placed in the world as a card,
//      and compared with the depth map as it was before the sprites were drawn into it (a sprite never shades itself).
// Independent of the game: it takes plain vertices and matrices, so it also runs outside the client.
#ifndef RAGEXE_PLUGIN_ENHANCEDGRAPHICS_SHADOWSDX9_H
#define RAGEXE_PLUGIN_ENHANCEDGRAPHICS_SHADOWSDX9_H

#include <vector>

struct IDirect3DDevice9;
struct IDirect3DTexture9;

namespace enhanced {
  struct ShadowVertex {
    float x, y, z;  // world
    float u, v;
  };

  // `count` vertices from `first`, a triangle list. texture: its alpha cuts the caster out (sprites, foliage);
  // null: solid.
  struct ShadowBatch {
    IDirect3DTexture9* texture;
    unsigned first, count;
  };

  // A sprite as it was drawn (screen position, depth, rhw, texture coordinates), with where that corner is in the
  // world. Triangle lists, like the casters.
  struct ShadowReceiverVertex {
    float x, y, z, rhw;
    float u, v;
    float worldX, worldY, worldZ;
  };

  struct ShadowCasters {
    // The map: uploaded to the GPU again only when `fixedRevision` changes. Texture coordinates repeat.
    std::vector<ShadowVertex> fixed;
    std::vector<ShadowBatch> fixedBatches;
    unsigned fixedRevision = 0;
    // This frame's sprites.
    std::vector<ShadowVertex> moving;
    std::vector<ShadowBatch> movingBatches;
    // This frame's sprites as receivers; the batches' textures cut them out.
    std::vector<ShadowReceiverVertex> receivers;
    std::vector<ShadowBatch> receiverBatches;
  };

  // The camera the world was drawn with, as the game projects (CRenderer::Project):
  //   view = world * `view` (12 floats, rotation then translation), depth = view z,
  //   screen x = view x * numerator / depth * scaleX + centerX (y alike), device z = (depth - offset) * 1.0067114 * numerator / depth.
  struct ShadowView {
    float view[12];
    float scaleX, scaleY, centerX, centerY;
    float numerator, offset;
    float towardsLight[3];  // unit, world
    float focus[3];         // world point the depth map is centred on
    float radius;           // world half-size of the area that receives shadows
    float opacity;          // 0..1
    float softness;         // penumbra scale; 1 is natural
  };

  // Before the world is drawn: binds the depth texture as the device's depth buffer, cleared. False when the device
  // cannot do it (no INTZ or shader model 3): nothing is changed and shadows are unavailable.
  bool BeginSceneDepthDX9(IDirect3DDevice9* device);
  // After the world's opaque geometry is drawn into that depth buffer, inside the scene: draws the shadows onto the
  // current render target. Every device state it changes is put back.
  void DrawShadowsDX9(IDirect3DDevice9* device, const ShadowView& view, const ShadowCasters& casters);
  // After the sprites are drawn, with DrawShadowsDX9 done this frame: darkens the sprites' pixels the sun does not
  // reach through the map and its models. Each pixel once, however many sprites cover it. State is put back.
  void DrawSpriteShadowsDX9(IDirect3DDevice9* device, const ShadowView& view, const ShadowCasters& casters);
  // After the frame's world is drawn: gives the device its own depth buffer back.
  void EndSceneDepthDX9(IDirect3DDevice9* device);
  // Between BeginSceneDepthDX9 and EndSceneDepthDX9: the world's depth buffer as a texture (its red channel is the
  // depth), to read while it is not the device's depth buffer. Null otherwise.
  IDirect3DTexture9* SceneDepthTextureDX9(IDirect3DDevice9* device);
  // Releases every resource; before the device is closed.
  void ReleaseShadowsDX9();
}

#endif
