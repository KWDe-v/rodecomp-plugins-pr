#include "RainOcclusion.h"

#include "ModelTriangles.h"
#include "Settings.h"
#include "Shadows.h"
#include "SpriteInterpolation.h"

#include "RoPlugin.h"

#include "Contents/Ground/GroundGeometry.h"
#include "Contents/World/World.h"
#include "Resource/World/TerrainResource.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <vector>

namespace enhanced {
  namespace {
    constexpr int kTexelsPerCell = 4;  // a ground cell is 10 units: 2.5 units per texel, about 6 cm

    struct State {
      const GroundGeometry* ground = nullptr;  // the map the height map was built for
      const C3dAttr* terrain = nullptr;
      int columns = 0, rows = 0;               // ground cells
      int width = 0, height = 0;               // texels
      float originX = 0.0f, originZ = 0.0f;    // world position of texel (0, 0)'s corner
      float texel = 1.0f;
      bool water = false;
      int built = 0;                           // world.models[0, built) are in the map
      std::vector<float> heights;              // highest model surface per texel (smallest y); FLT_MAX: none
      std::vector<vector3d> scratch;
    } g_state;

    void (CWorld::*g_onExitFrame)();

    // Lowers the texels under one triangle to its surface (top-down rasterisation, sampled at texel centres).
    void AddTriangle(const vector3d& a, const vector3d& b, const vector3d& c) {
      const State& s = g_state;
      const float inv = 1.0f / s.texel;
      const float ax = (a.x - s.originX) * inv, az = (a.z - s.originZ) * inv;
      const float bx = (b.x - s.originX) * inv, bz = (b.z - s.originZ) * inv;
      const float cx = (c.x - s.originX) * inv, cz = (c.z - s.originZ) * inv;
      const float area = (bx - ax) * (cz - az) - (bz - az) * (cx - ax);
      if (std::fabs(area) < 1e-4f) return;  // a wall seen from above: no area, the roof over it covers it
      const int x0 = std::max(0, static_cast<int>(std::floor(std::min({ax, bx, cx}) - 0.5f)));
      const int z0 = std::max(0, static_cast<int>(std::floor(std::min({az, bz, cz}) - 0.5f)));
      const int x1 = std::min(s.width - 1, static_cast<int>(std::ceil(std::max({ax, bx, cx}) - 0.5f)));
      const int z1 = std::min(s.height - 1, static_cast<int>(std::ceil(std::max({az, bz, cz}) - 0.5f)));
      const float scale = 1.0f / area;
      for (int z = z0; z <= z1; ++z) {
        const float pz = z + 0.5f;
        float* row = &g_state.heights[static_cast<std::size_t>(z) * s.width];
        for (int x = x0; x <= x1; ++x) {
          const float px = x + 0.5f;
          const float wa = ((bx - px) * (cz - pz) - (bz - pz) * (cx - px)) * scale;
          const float wb = ((cx - px) * (az - pz) - (cz - pz) * (ax - px)) * scale;
          const float wc = 1.0f - wa - wb;
          if (wa < 0.0f || wb < 0.0f || wc < 0.0f) continue;
          const float y = wa * a.y + wb * b.y + wc * c.y;
          if (y < row[x]) row[x] = y;
        }
      }
    }

    void AddModel(C3dActor& model) {
      VisitModelFaces(model, g_state.scratch, [](const C3dNode&, int, const vector3d& a, const vector3d& b, const vector3d& c) { AddTriangle(a, b, c); });
    }

    struct WorldHook : CWorld {
      // The map is being unloaded: its ground and models are about to be deleted.
      void OnExitFrameDetour() {
        g_state.ground = nullptr;
        g_state.terrain = nullptr;
        ForgetShadowWorld();
        ForgetSpriteInterpolation();
        (this->*g_onExitFrame)();
      }
    };
  }

  bool InstallRainOcclusion(const RoHostApi* host) {
    return ro::Hook(host, &CWorld::OnExitFrame, &WorldHook::OnExitFrameDetour, g_onExitFrame, kName);
  }

  void PrepareRainOcclusion(CWorld& world) {
    State& s = g_state;
    const GroundGeometry* ground = world.ground;
    if (!ground || !world.terrain || ground->width <= 0 || ground->height <= 0) {
      s.ground = nullptr;
      s.terrain = nullptr;
      return;
    }
    if (s.ground != ground) {
      s.ground = ground;
      s.columns = ground->width;
      s.rows = ground->height;
      s.width = s.columns * kTexelsPerCell;
      s.height = s.rows * kTexelsPerCell;
      s.texel = ground->cellSize / kTexelsPerCell;
      // GroundBase::SpatialCell: column = floor(x / cellSize) + width / 2.
      s.originX = -static_cast<float>(s.columns / 2) * ground->cellSize;
      s.originZ = -static_cast<float>(s.rows / 2) * ground->cellSize;
      // GroundGeometry::WaterLevel divides by these.
      s.water = ground->waterColumns > 0 && ground->waterRows > 0 && s.columns >= ground->waterColumns && s.rows >= ground->waterRows;
      s.heights.assign(static_cast<std::size_t>(s.width) * s.height, FLT_MAX);
      s.built = 0;
    }
    s.terrain = world.terrain;
    // Models load on a worker thread; the game publishes them in order (CWorld::OnProcess), and only those are safe.
    const int published = std::min(world.published, static_cast<int>(world.models.size()));
    for (; s.built < published; ++s.built) {
      if (C3dActor* model = world.models[s.built]) AddModel(*model);
    }
  }

  RainHit RainSurface(float x, float z) {
    const State& s = g_state;
    RainHit hit{0.0f, Surface::Ground};
    if (!s.ground) return hit;
    hit.height = s.terrain->Height(x, z);
    const float fx = (x - s.originX) / s.texel, fz = (z - s.originZ) / s.texel;
    if (fx < 0.0f || fz < 0.0f || fx >= static_cast<float>(s.width) || fz >= static_cast<float>(s.height)) return hit;
    const int tx = static_cast<int>(fx), tz = static_cast<int>(fz);
    if (s.water) {
      // The game draws water over a cell whose ground is below the water level (BuildWaterPrimitive).
      const int column = tx / kTexelsPerCell, row = tz / kTexelsPerCell;
      const std::size_t index = static_cast<std::size_t>(column) + static_cast<std::size_t>(row) * s.columns;
      if (index < s.ground->cells.size() && s.ground->cells[index].top) {
        const float level = s.ground->WaterLevel(column, row);
        if (hit.height > level) hit = {level, Surface::Water};
      }
    }
    const float model = s.heights[static_cast<std::size_t>(tz) * s.width + tx];
    if (model < hit.height) hit = {model, Surface::Model};
    return hit;
  }
}
