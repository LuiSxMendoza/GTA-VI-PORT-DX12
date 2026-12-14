#pragma once

#include <cstdint>

// [RDOC] In-application RenderDoc capture + DirectX 12 object naming.
// Fully gated by MENDOZA_RD_CAPTURE_FRAME / MENDOZA_RDOC_CAPTURE.
namespace mendoza::diagnostics::rdoc {

[[nodiscard]] bool enabled();
[[nodiscard]] uint64_t target_frame();

/// Attach to the RenderDoc in-app API for an ID3D12Device pointer.
void init_device(void* d3d12_device);
[[nodiscard]] bool api_loaded();
[[nodiscard]] bool is_capturing();

/// Set a debug name on an ID3D12Object (resource, heap, pipeline, etc.).
void name_object(void* d3d12_object, const char* name);

/// Insert a PIX/RenderDoc marker into an ID3D12GraphicsCommandList.
void cmd_insert_label(void* d3d12_cmd_list, const char* name);
[[nodiscard]] bool labels_active();

void on_present(uint64_t frame, uint64_t mesh_draws, uint64_t frame_draws);
void maybe_trigger_3d_capture(uint64_t frame, uint64_t mesh_draws, uint32_t world_streak);

} // namespace mendoza::diagnostics::rdoc
