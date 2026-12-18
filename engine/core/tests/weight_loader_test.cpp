// Unit tests for the weight loader and placement (PR-039, RT-MEM-001 /
// RT-MEM-002) plus the read-only MappedFile entry point.
//
// The tensor table is synthesized directly (the loader consumes the parsed
// table struct, not the wire bytes), and device placement is exercised through
// the MockBackend seam so the whole accounting path runs on GPU-less hosts.
//
// Supplies a live <cassert>: it undefines NDEBUG before including it, which a
// release build must not do for engine tests (#122).
#include "okaki/testing/assert_liveness.h"

#include <cassert>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

#include "okaki/mapped_file.h"
#include "okaki/testing/mock_backend.h"
#include "okaki/weight_loader.h"

using okaki::io::MappedFile;
using okaki::io::MappedFileStatus;
using okaki::loader::GgufTensorInfo;
using okaki::loader::GgufTensorTable;
using okaki::testing::MockBackend;
using okaki::testing::MockBackendConfig;
using okaki::weights::kNoBuffer;
using okaki::weights::kPlacementAlignment;
using okaki::weights::LoadRequest;
using okaki::weights::LoadedWeights;
using okaki::weights::WeightLoaderStatus;

namespace {

// Test geometry: type 0 -> 2 B/element, type 1 -> 4 B/element; anything else
// is refused so the unknown-type path is exercisable.
bool test_resolver(std::uint32_t type, std::uint64_t element_count,
                   std::uint64_t& bytes_out) noexcept {
  if (type == 0) {
    bytes_out = element_count * 2;
    return true;
  }
  if (type == 1) {
    bytes_out = element_count * 4;
    return true;
  }
  return false;
}

struct TensorSpec {
  const char* name;
  std::uint64_t elements;
  std::uint32_t type;
};

std::uint64_t spec_bytes(const TensorSpec& spec) noexcept {
  return spec.elements * (spec.type == 0 ? 2 : 4);
}

// Packs the specs back-to-back into an image and records the matching table.
// `names` owns the storage the table's string_views borrow.
std::vector<std::uint8_t> build_image(const std::vector<TensorSpec>& specs,
                                      std::vector<std::string>& names,
                                      std::vector<GgufTensorInfo>& infos) {
  names.clear();
  names.reserve(specs.size());
  for (const TensorSpec& spec : specs) names.emplace_back(spec.name);
  std::vector<std::uint8_t> image;
  std::uint64_t offset = 0;
  for (std::size_t i = 0; i < specs.size(); ++i) {
    const std::uint64_t bytes = spec_bytes(specs[i]);
    image.resize(image.size() + static_cast<std::size_t>(bytes));
    for (std::uint64_t b = 0; b < bytes; ++b) {
      image[static_cast<std::size_t>(offset + b)] =
          static_cast<std::uint8_t>((i * 31 + b) & 0xFF);
    }
    GgufTensorInfo info;
    info.name = names[i];
    info.element_count = specs[i].elements;
    info.type = specs[i].type;
    info.file_offset = offset;
    infos.push_back(info);
    offset += bytes;
  }
  return image;
}

// The canonical fixture: four layers plus embeddings and output head.
// Bytes: 16, 16, 16, 16, 16, 128, 16 (total 224).
std::vector<TensorSpec> canonical_specs() {
  return {
      {"blk.0.w", 8, 0},
      {"blk.0.b", 4, 1},
      {"blk.1.w", 8, 0},
      {"blk.2.w", 8, 0},
      {"blk.3.w", 8, 0},
      {"token_embd.weight", 32, 1},
      {"output.weight", 8, 0},
  };
}

void test_split_placement() {
  std::vector<std::string> names;
  std::vector<GgufTensorInfo> infos;
  const std::vector<std::uint8_t> image = build_image(canonical_specs(), names, infos);
  GgufTensorTable table;
  table.tensors = infos;

  MockBackend backend;
  assert(backend.initialize() == okaki::testing::SeamError::kOk);
  LoadRequest request;
  request.file_image = image;
  request.table = &table;
  request.gpu_layers = 2;
  request.resolver = test_resolver;

  LoadedWeights loaded;
  assert(LoadedWeights::load(backend, request, loaded) == WeightLoaderStatus::kOk);

  // Layer 0: w at 0..16, b aligned to 64 -> buffer 80 B.
  // Layer 1: 16 B. Aux (non-layer): embd 0..128, output at 128..144.
  assert(loaded.accounting().device_bytes == 80 + 16 + 144);
  assert(loaded.accounting().device_buffers == 3);
  assert(loaded.accounting().host_bytes == 32);  // blk.2.w + blk.3.w host views
  assert(loaded.placements().size() == 7);
  // Copies carry only tensor bytes; the layer-0 buffer has 48 B of padding.
  assert(backend.stats().host_to_device_bytes == 192);

  // Device tensors landed byte-identical in their contiguous layer buffers.
  const auto& placed = loaded.placements();
  const auto layer0 = loaded.device_buffer(0);
  assert(std::memcmp(layer0.data(), image.data(), 16) == 0);  // blk.0.w
  assert(std::memcmp(layer0.data() + 64, image.data() + 16, 16) == 0);  // blk.0.b
  const auto layer1 = loaded.device_buffer(1);
  assert(std::memcmp(layer1.data(), image.data() + 32, 16) == 0);  // blk.1.w
  const auto aux = loaded.device_buffer(4);  // aux lives at index layer_count
  assert(!aux.empty());
  assert(std::memcmp(aux.data(), image.data() + 80, 128) == 0);  // token_embd
  assert(std::memcmp(aux.data() + 128, image.data() + 208, 16) == 0);  // output

  // CPU layers are non-owning views into the image, no copy happened.
  assert(placed[5].layer_index == -1 && placed[5].on_device);
  assert(placed[6].name == "output.weight");
  for (std::size_t i = 3; i <= 4; ++i) {  // blk.2.w, blk.3.w
    assert(!placed[i].on_device);
    assert(placed[i].buffer_index == kNoBuffer);
    const std::span<const std::uint8_t> view = loaded.host_bytes(placed[i]);
    assert(view.size() == placed[i].bytes);
    assert(std::memcmp(view.data(), image.data() + placed[i].offset,
                       static_cast<std::size_t>(placed[i].bytes)) == 0);
  }
  assert(backend.stats().live_device_bytes == loaded.accounting().device_bytes);
  loaded.unload();
}

void test_cpu_only_placement() {
  std::vector<std::string> names;
  std::vector<GgufTensorInfo> infos;
  const std::vector<std::uint8_t> image = build_image(canonical_specs(), names, infos);
  GgufTensorTable table;
  table.tensors = infos;

  MockBackend backend;
  assert(backend.initialize() == okaki::testing::SeamError::kOk);
  LoadRequest request;
  request.file_image = image;
  request.table = &table;
  request.gpu_layers = 0;
  request.resolver = test_resolver;

  LoadedWeights loaded;
  assert(LoadedWeights::load(backend, request, loaded) == WeightLoaderStatus::kOk);
  assert(loaded.accounting().device_bytes == 0);
  assert(loaded.accounting().device_buffers == 0);
  assert(loaded.accounting().host_bytes == 224);
  assert(backend.stats().host_to_device_bytes == 0);
  for (const auto& placed : loaded.placements()) {
    assert(!placed.on_device);
    assert(!loaded.host_bytes(placed).empty());
  }
  loaded.unload();
}

void test_unload_zeroes_accounting() {
  std::vector<std::string> names;
  std::vector<GgufTensorInfo> infos;
  const std::vector<std::uint8_t> image = build_image(canonical_specs(), names, infos);
  GgufTensorTable table;
  table.tensors = infos;

  MockBackend backend;
  assert(backend.initialize() == okaki::testing::SeamError::kOk);
  LoadRequest request;
  request.file_image = image;
  request.table = &table;
  request.gpu_layers = 2;
  request.resolver = test_resolver;

  LoadedWeights loaded;
  assert(LoadedWeights::load(backend, request, loaded) == WeightLoaderStatus::kOk);
  assert(loaded.unload() == WeightLoaderStatus::kOk);
  assert(loaded.accounting().device_bytes == 0);
  assert(loaded.accounting().device_buffers == 0);
  assert(loaded.accounting().host_bytes == 0);
  assert(loaded.placements().empty());
  // The seam saw every handle released: no leaks, idempotent second unload.
  assert(backend.stats().live_device_bytes == 0);
  assert(backend.stats().live_device_buffers == 0);
  assert(loaded.unload() == WeightLoaderStatus::kOk);
}

void test_fail_closed_rejects() {
  std::vector<std::string> names;
  std::vector<GgufTensorInfo> infos;
  const std::vector<std::uint8_t> image = build_image(canonical_specs(), names, infos);
  GgufTensorTable table;
  table.tensors = infos;

  MockBackend backend;
  assert(backend.initialize() == okaki::testing::SeamError::kOk);
  LoadRequest request;
  request.file_image = image;
  request.table = &table;
  request.gpu_layers = 2;
  request.resolver = test_resolver;

  // Null table / resolver / uninitialized backend.
  {
    LoadRequest bad = request;
    bad.table = nullptr;
    LoadedWeights loaded;
    assert(LoadedWeights::load(backend, bad, loaded) == WeightLoaderStatus::kInvalidArgument);
  }
  {
    LoadRequest bad = request;
    bad.resolver = nullptr;
    LoadedWeights loaded;
    assert(LoadedWeights::load(backend, bad, loaded) == WeightLoaderStatus::kInvalidArgument);
  }
  MockBackend uninitialized_backend;
  {
    LoadedWeights loaded;
    assert(LoadedWeights::load(uninitialized_backend, request, loaded) ==
           WeightLoaderStatus::kNotInitialized);
    assert(uninitialized_backend.stats().live_device_buffers == 0);
  }
  // gpu_layers beyond the last present layer.
  {
    LoadRequest bad = request;
    bad.gpu_layers = 5;
    LoadedWeights loaded;
    assert(LoadedWeights::load(backend, bad, loaded) == WeightLoaderStatus::kInvalidArgument);
  }
  // Tensor declared past the image end (the deferred bounds check).
  {
    GgufTensorTable beyond = table;
    beyond.tensors[0].file_offset = image.size();
    LoadRequest bad = request;
    bad.table = &beyond;
    LoadedWeights loaded;
    assert(LoadedWeights::load(backend, bad, loaded) == WeightLoaderStatus::kTensorOutOfRange);
  }
  // Resolver refuses the type.
  {
    GgufTensorTable exotic = table;
    exotic.tensors[0].type = 9;
    LoadRequest bad = request;
    bad.table = &exotic;
    LoadedWeights loaded;
    assert(LoadedWeights::load(backend, bad, loaded) == WeightLoaderStatus::kUnknownTensorType);
  }
  // Malformed layer name.
  {
    std::vector<std::string> bad_names;
    std::vector<GgufTensorInfo> bad_infos;
    const std::vector<TensorSpec> specs = {{"blk.x.w", 8, 0}};
    const std::vector<std::uint8_t> bad_image = build_image(specs, bad_names, bad_infos);
    GgufTensorTable bad_table;
    bad_table.tensors = bad_infos;
    LoadRequest bad = request;
    bad.file_image = bad_image;
    bad.table = &bad_table;
    LoadedWeights loaded;
    assert(LoadedWeights::load(backend, bad, loaded) == WeightLoaderStatus::kInvalidLayerName);
  }
  // Device allocation failure leaves no live handles behind. The 80-byte cap
  // lets the two layer buffers (80 B and 16 B) allocate, so the failing 144 B
  // auxiliary allocation exercises rollback of buffers already acquired.
  {
    MockBackend small(MockBackendConfig{.device_count = 1, .max_allocatable_bytes = 80});
    assert(small.initialize() == okaki::testing::SeamError::kOk);
    LoadedWeights loaded;
    assert(LoadedWeights::load(small, request, loaded) == WeightLoaderStatus::kOutOfMemory);
    assert(small.stats().live_device_buffers == 0);
    assert(small.stats().live_device_bytes == 0);
    assert(loaded.accounting().device_bytes == 0);
  }
}

void test_mapped_file() {
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "okaki_weight_loader_mapped_test.bin";
  {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    const char data[] = "abcdefgh";
    file.write(data, 8);
    assert(file.good());
  }
  {
    MappedFile file;
    assert(MappedFile::open(path, file) == MappedFileStatus::kOk);
    assert(file.bytes().size() == 8);
    assert(std::memcmp(file.bytes().data(), "abcdefgh", 8) == 0);
    file.close();
    assert(file.bytes().empty());
  }
  // Missing file and empty file are distinct failures.
  {
    MappedFile missing;
    assert(MappedFile::open(path / "missing", missing) == MappedFileStatus::kOpenFailed);
    const std::filesystem::path empty =
        std::filesystem::temp_directory_path() / "okaki_weight_loader_empty_test.bin";
    { std::ofstream file(empty, std::ios::binary | std::ios::trunc); }
    MappedFile empty_mapping;
    assert(MappedFile::open(empty, empty_mapping) == MappedFileStatus::kStatFailed);
    std::filesystem::remove(empty);
  }
  std::filesystem::remove(path);
}

}  // namespace

int main() {
  test_split_placement();
  test_cpu_only_placement();
  test_unload_zeroes_accounting();
  test_fail_closed_rejects();
  test_mapped_file();
  return 0;
}