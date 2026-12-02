// The shader constants of each pass (float4 k[11], c0-c10 on Direct3D 9, root constants on Direct3D 12):
//   k[0] 1/width, 1/height, width, height of the pass's render target
//   k[1] sharpen, diffusion, motion blur, vignette
//   k[2] gray, seconds, tilt-shift, view depth of the tilt-shift's focus (its unit of distance)
//   k[3] fog colour rgb, fog amount
//   k[4] sampling step (u, v), bright-pass threshold, ground depth coefficient u
//   k[5..7] camera motion map rows (pixels); w: ground depth coefficient v, ground depth constant, shutter
//   k[8] sun position (u, v), light shafts, depth buffer decode: offset
//   k[9] player centre (u, v), radius in screen heights, depth buffer decode: scale (0: no depth buffer to read, set
//        by the pass that binds one)
//   k[10] tilt-shift focus plane: view depth * dot((u, v, 1), xyz) + w = distance along the ground from it
#ifndef RAGEXE_PLUGIN_ENHANCEDGRAPHICS_PASSCONSTANTS_H
#define RAGEXE_PLUGIN_ENHANCEDGRAPHICS_PASSCONSTANTS_H

namespace enhanced {
  struct Constants {
    float k[11][4];
  };
  constexpr unsigned ConstantCount = 11;

  // The light diffusion (bloom) targets are this many times smaller than the screen on each axis.
  constexpr unsigned BloomDivisor = 4;

  // A bloom pass: its target size and the step it samples its source with.
  void FillPassConstants(Constants& constants, unsigned width, unsigned height, float stepU, float stepV);
  // The final pass on the width x height world image, from the settings and g_frame.
  void FillFinalConstants(Constants& constants, unsigned width, unsigned height);
}

#endif
