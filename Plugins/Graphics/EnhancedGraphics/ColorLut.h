// The two 3D colour transforms of the final pass: the weather / time-of-day look and the colour grade.
#ifndef RAGEXE_PLUGIN_ENHANCEDGRAPHICS_COLORLUT_H
#define RAGEXE_PLUGIN_ENHANCEDGRAPHICS_COLORLUT_H

#include <cstdint>

namespace enhanced {
  // Edge of each LUT: LutSize^3 texels, red along x, green along y, blue along z.
  constexpr unsigned LutSize = 32;

  enum class Lut { Weather, Grade };
  // Fills LutSize^3 A8R8G8B8 texels (bytes B, G, R, A) for the current settings.
  void BuildLut(Lut which, std::uint32_t* texels);
}

#endif
