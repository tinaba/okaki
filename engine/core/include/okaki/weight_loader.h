// Weight loading and placement (PR-039, RT-MEM-001/RT-MEM-002,
// design §4.1 "contiguous layer-boundary split" and §16 OD-7/OD-8 loader
// ownership).
//
// The loader consumes a mapped model file image plus the parsed tensor table
// and places every tensor exactly once:
//
//   * Layers [0, gpu_layers) go to the device. All tensors of one layer live
//     in ONE contiguous per-layer device buffer, which is what RT-MEM-001's
//     contiguous layer-boundary split needs: a layer never straddles the
//     GPU/host boundary.
//   * Non-layer tensors (embeddings, output, norms) follow the layers: to the
//     device once any layer is on it, to the host otherwise.
//   * Host-placed tensors are never copied: they stay non-owning views into
//     the mapped image, so there is no per-token host->device weight path
//     (RT-MEM-002).
//
// Fail-closed everywhere: every tensor's declared byte length must fit inside
// the mapped image (the bounds check the tensor-table parse explicitly defers
// to the load site), the injected byte-geometry resolver must vouch for the
// tensor type, and any backend error propagates verbatim. On any failure no
// device handle survives.
#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "okaki/backend/seam.h"
#include "okaki/gguf_tensor_table.h"

namespace okaki::weights {

enum class WeightLoaderStatus : std::uint8_t {
  kOk = 0,
  /// Null table or resolver, or gpu_layers beyond the last present layer.
  kInvalidArgument,
  /// A `blk.` tensor name does not carry a valid layer index.
  kInvalidLayerName,
  /// Degenerate geometry (zero bytes) or offset arithmetic overflow.
  kGeometryOverflow,
  /// A tensor's declared bytes do not fit inside the mapped file image.
  kTensorOutOfRange,
  /// The resolver refused the tensor type; geometry is unverified.
  kUnknownTensorType,
  /// Backend not initialized (propagated from the seam).
  kNotInitialized,
  /// Device allocation failed (propagated from the seam).
  kOutOfMemory,
  /// Backend refused the operation (propagated from the seam).
  kUnsupported,
};

const char* weight_loader_status_name(WeightLoaderStatus status) noexcept;

/// Resolves a tensor's byte length from its ggml type code and element count.
/// Injected rather than baked in: the type-geometry table belongs to runtime
/// assembly (PR-041), and this module must not depend on kernel quant layout.
/// A resolver that cannot vouch for the geometry fails closed by returning
/// false.
using TensorByteResolver = bool (*)(std::uint32_t type, std::uint64_t element_count,
                                    std::uint64_t& bytes_out) noexcept;

/// Alignment (bytes) between tensors packed into one contiguous per-layer
/// device buffer. Cache-line sized so each tensor starts on a clean line.
constexpr std::uint64_t kPlacementAlignment = 64;

/// Marks a placement that is not backed by a device buffer.
constexpr std::size_t kNoBuffer = static_cast<std::size_t>(-1);

struct PlacedTensor {
  /// Borrows the tensor-table name.
  std::string_view name;
  /// -1 for non-layer tensors (embeddings, output, ...).
  std::int64_t layer_index = -1;
  bool on_device = false;
  /// Device buffer index for device tensors, kNoBuffer for host tensors.
  std::size_t buffer_index = kNoBuffer;
  /// Device tensors: offset inside their layer buffer (kPlacementAlignment
  /// aligned). Host tensors: absolute offset inside the mapped image.
  std::uint64_t offset = 0;
  std::uint64_t bytes = 0;
};

struct WeightAccounting {
  /// Sum of the allocated device buffer sizes.
  std::size_t device_bytes = 0;
  /// Sum of the byte lengths of host-placed tensors (views, not copies).
  std::size_t host_bytes = 0;
  std::size_t device_buffers = 0;
};

struct LoadRequest {
  /// The mapped model file image (e.g. MappedFile::bytes()).
  std::span<const std::uint8_t> file_image;
  const loader::GgufTensorTable* table = nullptr;
  /// Layers [0, gpu_layers) go to the device; 0 places everything on the host.
  std::uint64_t gpu_layers = 0;
  std::size_t device_index = 0;
  TensorByteResolver resolver = nullptr;
};

// Loaded weights with handle accounting (RT-MEM-001/002). Owns its device
// buffers, which were allocated through the backend seam; host placements are
// non-owning views into the caller's mapped image, which must outlive the
// object. The destructor unloads best-effort, so a caller that forgets
// unload() still leaks no device handles; call unload() explicitly when the
// seam error matters (e.g. shutdown accounting).
class LoadedWeights {
 public:
  LoadedWeights() = default;
  ~LoadedWeights();

  LoadedWeights(const LoadedWeights&) = delete;
  LoadedWeights& operator=(const LoadedWeights&) = delete;
  LoadedWeights(LoadedWeights&&) noexcept;
  LoadedWeights& operator=(LoadedWeights&&) noexcept;

  /// Validates the request, places every tensor, and copies the device-resident
  /// tensors into contiguous per-layer buffers through the seam. On any failure
  /// `out` is left empty and no device handle survives.
  static WeightLoaderStatus load(backend::IBackend& backend, const LoadRequest& request,
                                 LoadedWeights& out) noexcept;

  /// Frees every device allocation and zeroes the accounting. Idempotent.
  WeightLoaderStatus unload() noexcept;

  const WeightAccounting& accounting() const noexcept { return accounting_; }
  std::span<const PlacedTensor> placements() const noexcept { return placements_; }

  /// Non-owning byte view of a host-placed tensor, borrowed from the mapped
  /// image. Empty for device tensors.
  std::span<const std::uint8_t> host_bytes(const PlacedTensor& placed) const noexcept;

  /// Non-owning byte view of a placed device buffer (index from
  /// PlacedTensor::buffer_index). Empty for an out-of-range index.
  std::span<const std::uint8_t> device_buffer(std::size_t buffer_index) const noexcept;

 private:
  std::vector<std::unique_ptr<backend::IDeviceBuffer>> device_buffers_;
  std::vector<PlacedTensor> placements_;
  std::span<const std::uint8_t> image_;
  backend::IBackend* backend_ = nullptr;
  WeightAccounting accounting_{};
};

}  // namespace okaki::weights