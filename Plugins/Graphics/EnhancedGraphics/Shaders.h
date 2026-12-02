// HLSL of every post-processing pass, compiled at run time: with DX12 defined (vs_5_0 / ps_5_0) or not (vs_3_0 /
// ps_3_0). Entry points: VSMain, PSBright (world -> bloom), PSBlur (bloom -> bloom along k[4].xy), PSFinal
// (world -> world). Sources: s0 the world image, s1 bloom, s2 weather LUT (3D), s3 grade LUT (3D), and on Direct3D 9
// s4 the world's depth buffer (tilt-shift).
#ifndef RAGEXE_PLUGIN_ENHANCEDGRAPHICS_SHADERS_H
#define RAGEXE_PLUGIN_ENHANCEDGRAPHICS_SHADERS_H

namespace enhanced {
  extern const char kShaderSource[];
  extern const unsigned kShaderSourceLength;
}

#endif
