// The world stage of RendererDX12: callbacks that record their own Direct3D 12 work on the finished world image (the
// 3D scene and its effects), before the interface is drawn over it. Plain C types only, so a plugin can use it without
// depending on RendererDX12: it looks the C exports up in RendererDX12.dll and stays optional.
//
//   extern "C" bool RendererDX12_AddWorldCallback(RendererDX12WorldCallback callback, void* user);
//   extern "C" void RendererDX12_RemoveWorldCallback(RendererDX12WorldCallback callback, void* user);
//
// Contract for a callback:
// - `list` is open and records this frame; `scene` is in D3D12_RESOURCE_STATE_RENDER_TARGET and must be left in it.
// - The callback may set its own root signature, pipeline, descriptor heaps, viewport and render target: RendererDX12
//   binds its own again afterwards. It must not touch the depth buffer.
// - Resources the callback references must live until the GPU has finished the frame: `frameIndex` (0 to
//   frameCount - 1) names the frame slot being recorded; RendererDX12 waits for a slot's previous use before reusing it,
//   so data written per slot (descriptors, constants) is safe, and anything released must wait frameCount callbacks.
#ifndef RAGEXE_PLUGIN_RENDERERDX12_RENDERERDX12WORLD_H
#define RAGEXE_PLUGIN_RENDERERDX12_RENDERERDX12WORLD_H

#include <d3d12.h>

struct RendererDX12WorldContext {
  ID3D12Device* device;
  ID3D12GraphicsCommandList* list;
  ID3D12Resource* scene;
  D3D12_CPU_DESCRIPTOR_HANDLE sceneRtv;
  UINT width;
  UINT height;
  DXGI_FORMAT format;
  UINT frameIndex;
  UINT frameCount;
};

using RendererDX12WorldCallback = void (*)(const RendererDX12WorldContext& context, void* user);

#endif
