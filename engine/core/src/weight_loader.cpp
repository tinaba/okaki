// Weight loading and placement (PR-039, RT-MEM-001/RT-MEM-002).
// See okaki/weight_loader.h for the placement contract.

#include "okaki/weight_loader.h"

#include <cstddef>
#include <limits>
#include <string>
#include <utility>

namespace okaki::weights {
namespace {

// Ceiling on the layer index a `blk.<n>.` tensor name may declare, tracking
// the tensor-count ceiling in okaki/gguf_tensor_table.h. A name beyond it is
// a malformed table, not a deep model.
constexpr std::uint64_t kMaxLayerCount = 65536;

WeightLoaderStatus to_loader_status(backend::SeamError error) noexcept {
  switch (error) {
    case backend::SeamError::kOk:
      return WeightLoaderStatus::kOk;
    case backend::SeamError::kInvalidArgument:
      return WeightLoaderStatus::kInvalidArgument;
    case backend::SeamError::kNotInitialized:
      return WeightLoaderStatus::kNotInitialized;
    case backend::SeamError::kOutOfMemory:
      return WeightLoaderStatus::kOutOfMemory;
    // kInvalidState, kUnsupported and kInternal all mean "this backend cannot
    // serve the operation here"; report them as kUnsupported rather than
    // inventing separate loader states the callers do not act on.
    default:
      return WeightLoaderStatus::kUnsupported;
  }
}

// Result of reading the layer index out of a tensor name.
enum class LayerNameVerdict : std::uint8_t {
  kNonLayer,    // no `blk.` prefix: embedding, output, ...
  kLayer,       // `blk.<n>.` with a valid index n
  kInvalidName  // `blk.` prefix present but the index is not a valid number
};

LayerNameVerdict classify_layer_name(std::string_view name, std::int64_t& layer_out) noexcept {
  constexpr std::string_view prefix = "blk.";
  if (name.size() <= prefix.size() || name.substr(0, prefix.size()) != prefix) {
    return LayerNameVerdict::kNonLayer;
  }
  const std::size_t dot = name.find('.', prefix.size());
  const std::string_view digits = name.substr(prefix.size(), dot - prefix.size());
  if (digits.empty() || digits.size() > 6) return LayerNameVerdict::kInvalidName;
  std::uint64_t value = 0;
  for (const char digit : digits) {
    if (digit < '0' || digit > '9') return LayerNameVerdict::kInvalidName;
    const std::uint64_t next = value * 10 + static_cast<std::uint64_t>(digit - '0');
    if (next > kMaxLayerCount) return LayerNameVerdict::kInvalidName;
    value = next;
  }
  layer_out = static_cast<std::int64_t>(value);
  return LayerNameVerdict::kLayer;
}

std::uint64_t align_up(std::uint64_t value) noexcept {
  const std::uint64_t mask = kPlacementAlignment - 1;
  // value + mask cannot wrap: callers keep sizes below the image bound.
  return (value + mask) & ~mask;
}

// Per-tensor facts resolved in the first pass.
struct SizedTensor {
  const loader::GgufTensorInfo* info = nullptr;
  std::uint64_t bytes = 0;
  std::int64_t layer_index = -1;
};

}  // namespace

const char* weight_loader_status_name(WeightLoaderStatus status) noexcept {
  switch (status) {
    case WeightLoaderStatus::kOk:
      return "ok";
    case WeightLoaderStatus::kInvalidArgument:
      return "invalid_argument";
    case WeightLoaderStatus::kInvalidLayerName:
      return "invalid_layer_name";
    case WeightLoaderStatus::kGeometryOverflow:
      return "geometry_overflow";
    case WeightLoaderStatus::kTensorOutOfRange:
      return "tensor_out_of_range";
    case WeightLoaderStatus::kUnknownTensorType:
      return "unknown_tensor_type";
    case WeightLoaderStatus::kNotInitialized:
      return "not_initialized";
    case WeightLoaderStatus::kOutOfMemory:
      return "out_of_memory";
    case WeightLoaderStatus::kUnsupported:
      return "unsupported";
  }
  return "unknown";
}

LoadedWeights::~LoadedWeights() {
  // Best effort: no observable error channel in a destructor.
  (void)unload();
}

LoadedWeights::LoadedWeights(LoadedWeights&&) noexcept = default;
LoadedWeights& LoadedWeights::operator=(LoadedWeights&&) noexcept = default;

WeightLoaderStatus LoadedWeights::unload() noexcept {
  WeightLoaderStatus status = WeightLoaderStatus::kOk;
  if (backend_ != nullptr) {
    for (std::unique_ptr<backend::IDeviceBuffer>& buffer : device_buffers_) {
      if (!buffer) continue;
      const backend::SeamError error = backend_->free_device(buffer);
      if (error != backend::SeamError::kOk) {
        status = to_loader_status(error);
      }
    }
  }
  device_buffers_.clear();
  placements_.clear();
  image_ = {};
  backend_ = nullptr;
  accounting_ = WeightAccounting{};
  return status;
}

WeightLoaderStatus LoadedWeights::load(backend::IBackend& backend, const LoadRequest& request,
                                       LoadedWeights& out) noexcept {
  if (request.table == nullptr || request.resolver == nullptr) {
    return WeightLoaderStatus::kInvalidArgument;
  }
  // Replace anything `out` already owns before touching the backend.
  out.unload();

  // ---- Pass 1: classify every tensor, resolve geometry, bounds-check. ----
  std::vector<SizedTensor> sized;
  sized.reserve(request.table->tensors.size());
  std::uint64_t layer_count = 0;
  for (const loader::GgufTensorInfo& tensor : request.table->tensors) {
    std::int64_t layer = -1;
    const LayerNameVerdict verdict = classify_layer_name(tensor.name, layer);
    if (verdict == LayerNameVerdict::kInvalidName) {
      return WeightLoaderStatus::kInvalidLayerName;
    }
    if (verdict == LayerNameVerdict::kLayer) {
      const std::uint64_t index = static_cast<std::uint64_t>(layer);
      if (index + 1 > layer_count) layer_count = index + 1;
    }
    std::uint64_t bytes = 0;
    if (!request.resolver(tensor.type, tensor.element_count, bytes)) {
      return WeightLoaderStatus::kUnknownTensorType;
    }
    if (bytes == 0) return WeightLoaderStatus::kGeometryOverflow;
    // The bounds check the tensor-table parse defers to the load site:
    // never trust a declared offset+length past the mapped image end.
    if (tensor.file_offset > request.file_image.size() ||
        bytes > request.file_image.size() - tensor.file_offset) {
      return WeightLoaderStatus::kTensorOutOfRange;
    }
    sized.push_back(SizedTensor{&tensor, bytes, layer});
  }
  if (request.gpu_layers > layer_count) return WeightLoaderStatus::kInvalidArgument;

  // ---- Pass 2: plan one contiguous buffer per device layer (+ aux). ----
  // Buffers are indexed by layer for layer tensors; non-layer tensors share
  // one auxiliary buffer at index `layer_count` when anything is on device.
  const bool any_device = request.gpu_layers > 0;
  std::vector<std::size_t> buffer_of(sized.size(), kNoBuffer);
  std::vector<std::uint64_t> offset_of(sized.size(), 0);
  std::vector<std::uint64_t> buffer_size;
  const std::size_t buffer_count = static_cast<std::size_t>(layer_count) + (any_device ? 1 : 0);
  buffer_size.assign(buffer_count, 0);
  for (std::size_t i = 0; i < sized.size(); ++i) {
    const SizedTensor& entry = sized[i];
    const bool on_device = any_device && (entry.layer_index < 0 ||
                                          static_cast<std::uint64_t>(entry.layer_index) < request.gpu_layers);
    if (!on_device) continue;
    const std::size_t buffer_index =
        entry.layer_index < 0 ? static_cast<std::size_t>(layer_count)
                              : static_cast<std::size_t>(entry.layer_index);
    const std::uint64_t aligned = align_up(buffer_size[buffer_index]);
    // align_up + bytes stays below the address-space bound for any plausible
    // image; guard anyway so a hostile table cannot wrap the cursor.
    if (aligned > std::numeric_limits<std::uint64_t>::max() - entry.bytes) {
      return WeightLoaderStatus::kGeometryOverflow;
    }
    buffer_of[i] = buffer_index;
    offset_of[i] = aligned;
    buffer_size[buffer_index] = aligned + entry.bytes;
  }

  // ---- Pass 3: allocate through the seam, then copy. ----
  // Record the backend before the first allocation: every failure path below
  // rolls back through out.unload(), which can only release already-acquired
  // buffers via free_device when backend_ is set. Recording it later would
  // leak live handles the backend still counts (fail closed requires no
  // partial device state to survive).
  out.backend_ = &backend;
  out.device_buffers_.resize(buffer_count);
  for (std::size_t buffer_index = 0; buffer_index < buffer_count; ++buffer_index) {
    if (buffer_size[buffer_index] == 0) continue;
    const backend::SeamError error = backend.allocate_device(
        request.device_index, static_cast<std::size_t>(buffer_size[buffer_index]),
        out.device_buffers_[buffer_index]);
    if (error != backend::SeamError::kOk) {
      out.unload();  // fail closed: no partial device state survives
      return to_loader_status(error);
    }
  }
  for (std::size_t i = 0; i < sized.size(); ++i) {
    if (buffer_of[i] == kNoBuffer) continue;
    const SizedTensor& entry = sized[i];
    const backend::SeamError error = backend.copy_host_to_device(
        request.file_image.data() + entry.info->file_offset,
        static_cast<std::size_t>(entry.bytes), *out.device_buffers_[buffer_of[i]],
        static_cast<std::size_t>(offset_of[i]));
    if (error != backend::SeamError::kOk) {
      out.unload();
      return to_loader_status(error);
    }
  }

  // ---- Pass 4: record placements and accounting. ----
  out.placements_.reserve(sized.size());
  for (std::size_t i = 0; i < sized.size(); ++i) {
    const SizedTensor& entry = sized[i];
    PlacedTensor placed;
    placed.name = entry.info->name;
    placed.layer_index = entry.layer_index;
    placed.on_device = buffer_of[i] != kNoBuffer;
    placed.buffer_index = placed.on_device ? buffer_of[i] : kNoBuffer;
    placed.offset = placed.on_device ? offset_of[i] : entry.info->file_offset;
    placed.bytes = entry.bytes;
    out.placements_.push_back(placed);
  }
  for (const std::uint64_t size : buffer_size) {
    out.accounting_.device_bytes += static_cast<std::size_t>(size);
    if (size != 0) out.accounting_.device_buffers += 1;
  }
  for (std::size_t i = 0; i < sized.size(); ++i) {
    if (buffer_of[i] == kNoBuffer) {
      out.accounting_.host_bytes += static_cast<std::size_t>(sized[i].bytes);
    }
  }
  out.image_ = request.file_image;
  return WeightLoaderStatus::kOk;  // backend_ was recorded before pass 3.
}

std::span<const std::uint8_t> LoadedWeights::host_bytes(const PlacedTensor& placed) const noexcept {
  if (placed.on_device || placed.bytes == 0) return {};
  return image_.subspan(static_cast<std::size_t>(placed.offset),
                        static_cast<std::size_t>(placed.bytes));
}

std::span<const std::uint8_t> LoadedWeights::device_buffer(std::size_t buffer_index) const noexcept {
  if (buffer_index >= device_buffers_.size() || !device_buffers_[buffer_index]) return {};
  const backend::IDeviceBuffer& buffer = *device_buffers_[buffer_index];
  const void* data = buffer.data();
  if (data == nullptr) return {};
  return {static_cast<const std::uint8_t*>(data), buffer.size_bytes()};
}

}  // namespace okaki::weights