// Read-only file mapping for the weight loader's "mmap" entry point (PR-039,
// RT-MEM-001 prep). POSIX mmap / Win32 CreateFileMapping+MapViewOfFile, both
// read-only and private: the mapped image is never written through, and the
// loader places tensors out of it without a second copy.
//
// An empty file is rejected (there is no zero-length mapping contract worth
// relying on across the two platforms). Move-only; the destructor closes.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>

namespace okaki::io {

enum class MappedFileStatus : std::uint8_t {
  kOk = 0,
  /// The file could not be opened (missing, permissions, ...).
  kOpenFailed,
  /// The size could not be determined, or the file is empty.
  kStatFailed,
  /// The mapping itself failed (out of address space, ...).
  kMapFailed,
};

const char* mapped_file_status_name(MappedFileStatus status) noexcept;

class MappedFile {
 public:
  MappedFile() noexcept = default;
  ~MappedFile() noexcept { close(); }

  MappedFile(const MappedFile&) = delete;
  MappedFile& operator=(const MappedFile&) = delete;
  MappedFile(MappedFile&& other) noexcept;
  MappedFile& operator=(MappedFile&& other) noexcept;

  /// Maps `path` read-only into `out`, replacing whatever `out` held.
  static MappedFileStatus open(const std::filesystem::path& path, MappedFile& out) noexcept;

  /// The mapped image. Empty between open() failures and close().
  std::span<const std::uint8_t> bytes() const noexcept { return mapped_; }

  void close() noexcept;

 private:
#ifdef _WIN32
  // Opaque handles (HANDLE), kept as void* to keep windows.h out of the
  // public header.
  void* file_handle_ = nullptr;
  void* mapping_handle_ = nullptr;
#endif
  std::span<const std::uint8_t> mapped_;
};

}  // namespace okaki::io