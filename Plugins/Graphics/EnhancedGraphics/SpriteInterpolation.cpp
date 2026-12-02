// SmoothSprites. CRenderObject::DrawSprite (hooked) draws monsters, NPCs, items and other single-sprite actors: it
// reads the action's frame for render.curMotion, which CRenderObject::ProcessMotion sets from the time since the
// motion started (elapsed / 24 ms / speed, truncated); a walking actor's is set by CGameActor::ProcessMotionWithDist
// from the distance it has covered. The detour computes the same position with its fraction, and
// while the fraction is past a step it shows an in-between: for the length of the original call the sprite's image
// table entry and the frame's cell are replaced by a generated image and its position, then put back, so nothing else
// in the game ever sees them. The game draws the in-between like any frame (its own atlas caches the texture).
//
// Only what can be followed exactly is interpolated; everything else keeps the game's animation:
// - looping motions and one-shot motions, not scripted sequences, frozen or finished motions;
// - frames made of one palette image, unscaled and unrotated, whose next frame is another such image;
// - pairs of images that move into each other (SpriteMorph refuses the rest).
// Players are not interpolated: their body, head and equipment are separate sprites tied by per-frame anchor points
// that this does not move.
#include "SpriteInterpolation.h"

#include "Settings.h"
#include "SpriteMorph.h"
#include "WorldFrame.h"

#include "RoPlugin.h"

#include "Contents/Actors/ActorEnums.h"
#include "Contents/Actors/GameActor.h"
#include "Contents/Actors/RenderObject.h"
#include "Render/Renderer.h"
#include "Resource/Sprites/ActionResource.h"
#include "Resource/Sprites/SpriteResource.h"

#include <windows.h>
#include <timeapi.h>

#include <cmath>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace enhanced {
  namespace {
    constexpr int kBuildsPerFrame = 2;  // new pairs prepared per rendered frame: a crowd fills in over a few frames

    struct Step {
      SpriteRleImage image;             // what the game draws; runs point into `runs`
      std::vector<std::uint8_t> runs;
      int x, y;                         // the frame cell's position for this image
    };

    // The in-betweens of one pair of frames; `valid` false: the pair keeps the game's animation.
    struct Pair {
      bool valid = false;
      Step steps[kMorphSteps];
    };

    struct Key {
      const CSprRes* sprite;
      const CActRes* action;
      std::uint32_t frames;  // animation << 16 | frame; the next frame follows from the motion type
      bool looping;
      bool operator==(const Key& other) const {
        return sprite == other.sprite && action == other.action && frames == other.frames && looping == other.looping;
      }
    };
    struct KeyHash {
      std::size_t operator()(const Key& key) const {
        return std::hash<const void*>()(key.sprite) * 31u ^ std::hash<const void*>()(key.action) * 17u ^ key.frames * 2u ^ (key.looping ? 1u : 0u);
      }
    };

    std::unordered_map<Key, std::unique_ptr<Pair>, KeyHash> g_pairs;
    unsigned g_frame;
    int g_builtThisFrame;

    void (CRenderObject::*g_drawSprite)(int, bool, float);
    void (CSprRes::*g_unload)();

    // A frame this can interpolate from or to: one unscaled, unrotated palette image.
    const SpriteFrameCell* PlainCell(const CSprRes& sprite, const ActionFrame& frame) {
      if (frame.cellCount != 1 || frame.cells.size() != 1) return nullptr;
      const SpriteFrameCell& cell = frame.cells[0];
      if (cell.imageType != 0 || cell.image < 0 || static_cast<std::size_t>(cell.image) >= sprite.images[0].size()) return nullptr;
      if (cell.scaleX != 1.0f || cell.scaleY != 1.0f || cell.rotation != 0) return nullptr;
      const SpriteRleImage* image = sprite.images[0][cell.image];
      return image && image->runs && !image->surface && image->width > 0 && image->height > 0 && !image->doubleWidth && !image->doubleHeight ? &cell : nullptr;
    }

    // The game's sprite colours as SpriteMorph compares them: palette entries are A1R5G5B5 (ConvertSpritePalette),
    // with 1057 for the transparent magenta.
    void Colours(const std::uint32_t* palette, std::uint32_t* argb) {
      for (int i = 0; i < 256; ++i) {
        const std::uint32_t c = palette[i];
        argb[i] = i == 0 || c == 1057 ? 0u : 0xFF000000u | (((c >> 10) & 31u) << 19) | (((c >> 5) & 31u) << 11) | ((c & 31u) << 3);
      }
    }

    std::unique_ptr<Pair> Build(const CSprRes& sprite, const SpriteFrameCell& from, const SpriteFrameCell& to) {
      auto pair = std::make_unique<Pair>();
      const SpriteRleImage& a = *sprite.images[0][from.image];
      const SpriteRleImage& b = *sprite.images[0][to.image];
      // A mirrored cell is drawn flipped around its position: both frames must be drawn the same way.
      if (&a == &b || (from.mirrored & 1) != (to.mirrored & 1) || from.color != to.color) return pair;
      std::vector<std::uint8_t> pixelsA(static_cast<std::size_t>(a.width) * a.height), pixelsB(static_cast<std::size_t>(b.width) * b.height);
      DecodeSpriteRuns(a.runs, a.width, a.height, pixelsA.data());
      DecodeSpriteRuns(b.runs, b.width, b.height, pixelsB.data());
      std::uint32_t colours[256];
      Colours(sprite.palette, colours);
      // Cells are placed by their top-left corner (CRenderObject::PrepareSprite; CActRes::ReCalcClipXY made x and y
      // that corner). A mirrored cell's image runs leftwards from x + width, so its corner moves the other way.
      const bool mirrored = (from.mirrored & 1) != 0;
      const int dx = mirrored ? (from.x + a.width) - (to.x + b.width) : to.x - from.x;
      MorphInput input{a.width, a.height, pixelsA.data(), b.width, b.height, pixelsB.data(), dx, to.y - from.y, colours};
      MorphResult result;
      if (!BuildMorph(input, result)) return pair;
      for (int i = 0; i < kMorphSteps; ++i) {
        Step& step = pair->steps[i];
        step.runs = EncodeSpriteRuns(result.steps[i].data(), result.width * result.height);
        step.image.width = static_cast<std::int16_t>(result.width);
        step.image.height = static_cast<std::int16_t>(result.height);
        step.image.runs = step.runs.data();
        step.x = mirrored ? from.x + a.width - result.x - result.width : from.x + result.x;
        step.y = from.y + result.y;
      }
      pair->valid = true;
      return pair;
    }

    struct RenderObjectHook : CRenderObject {
      // Where the motion is between its current frame and the next: the next frame's index (or -1) and how far, 0..1.
      // The same clock and arithmetic as CRenderObject::ProcessMotion, which chose render.curMotion.
      int NextFrame(const CActRes& action, float& fraction) const {
        const RenderObjectState& r = this->render;
        if (r.animationSequenceActive != 0 || r.isMotionFinished || r.isMotionFreezed || !(r.speed > 0.0f)) return -1;
        if (r.motionType != MT_LOOP && r.motionType != MT_ONETIME) return -1;
        const int count = static_cast<int>(action.FrameCount(r.previousAnimation));
        if (count < 2) return -1;
        float position = static_cast<float>(static_cast<double>(timeGetTime() - r.motionStartTime) / 24.0) / r.speed;
        int whole = static_cast<int>(position);
        if (whole % count != r.curMotion) {
          // Not the clock's frame: a walking actor's comes from the distance covered (ProcessMotionWithDist).
          const auto* actor = dynamic_cast<const CGameActor*>(static_cast<const CRenderObject*>(this));
          if (!actor || r.motionType != MT_LOOP) return -1;
          position = actor->dist * 0.37f * 4.0f / r.speed;
          whole = static_cast<int>(position);
          // Neither: the frame was set some other way, or the clock moved on since; nothing to add.
          if (!(position >= 0.0f) || whole % count != r.curMotion) return -1;
        }
        fraction = position - static_cast<float>(whole);
        if (r.curMotion + 1 < count) return r.curMotion + 1;
        return r.motionType == MT_LOOP ? 0 : -1;
      }

      void DrawSpriteDetour(int argument, bool seasonal, float offset) {
        CSprRes* sprite = this->render.sprite;
        CActRes* action = this->render.action;
        float fraction = 0.0f;
        const int next = g_settings.smoothSprites && InWorldRender() && !seasonal && sprite && action ? this->NextFrame(*action, fraction) : -1;
        const int step = next < 0 ? -1 : static_cast<int>(fraction * (kMorphSteps + 1)) - 1;  // -1: the frame itself
        if (step < 0) {
          (this->*g_drawSprite)(argument, seasonal, offset);
          return;
        }
        const unsigned animation = static_cast<unsigned>(this->render.previousAnimation);
        const std::vector<ActionFrame>& frames = action->Animation(animation);
        const unsigned current = static_cast<unsigned>(this->render.curMotion);
        const SpriteFrameCell* from = current < frames.size() ? PlainCell(*sprite, frames[current]) : nullptr;
        const SpriteFrameCell* to = from && static_cast<unsigned>(next) < frames.size() ? PlainCell(*sprite, frames[next]) : nullptr;
        const Pair* pair = nullptr;
        if (to && animation < 0x10000u && current < 0x10000u) {
          const Key key{sprite, action, animation << 16 | current, this->render.motionType == MT_LOOP};
          auto found = g_pairs.find(key);
          if (found == g_pairs.end()) {
            if (g_frame != g_renderer->frame) {
              g_frame = g_renderer->frame;
              g_builtThisFrame = 0;
            }
            if (g_builtThisFrame < kBuildsPerFrame) {
              ++g_builtThisFrame;
              found = g_pairs.emplace(key, Build(*sprite, *from, *to)).first;
            }
          }
          if (found != g_pairs.end() && found->second->valid) pair = found->second.get();
        }
        if (!pair) {
          (this->*g_drawSprite)(argument, seasonal, offset);
          return;
        }
        // For this call only: the frame's cell shows the in-between. The image is put in the sprite's own table so
        // the game's atlas (keyed by image and palette) caches its texture like any other frame's.
        const Step& shown = pair->steps[step];
        SpriteFrameCell& cell = const_cast<SpriteFrameCell&>(*from);
        SpriteRleImage*& slot = sprite->images[0][cell.image];
        const SpriteFrameCell savedCell = cell;
        SpriteRleImage* const savedImage = slot;
        slot = const_cast<SpriteRleImage*>(&shown.image);
        cell.x = shown.x;
        cell.y = shown.y;
        (this->*g_drawSprite)(argument, seasonal, offset);
        cell = savedCell;
        slot = savedImage;
      }
    };

    struct SpriteHook : CSprRes {
      // The sprite's images are about to be deleted: an in-between left in the game's atlas would be looked up by
      // an address that can be reused, so its pairs go with it (the atlas entry expires unused, as any frame's).
      void UnloadDetour() {
        for (auto it = g_pairs.begin(); it != g_pairs.end();) {
          it = it->first.sprite == this ? g_pairs.erase(it) : std::next(it);
        }
        (this->*g_unload)();
      }
    };
  }

  void ForgetSpriteInterpolation() {
    g_pairs.clear();
  }

  bool InstallSpriteInterpolation(const RoHostApi* host) {
    return ro::Hook(host, &CRenderObject::DrawSprite, &RenderObjectHook::DrawSpriteDetour, g_drawSprite, kName) &&
           ro::HookVirtual(host, "?Unload@CSprRes@@UAEXXZ", &SpriteHook::UnloadDetour, g_unload, kName);
  }
}
