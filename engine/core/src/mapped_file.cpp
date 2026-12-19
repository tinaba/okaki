// Read-only file mapping (PR-039). See okaki/mapped_file.h.

#include "okaki/mapped_file.h"

#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
// Keep windows.h from defining min/max macros: in the unity build they leak
// into sibling translation units and break std::max / numeric_limits<>::max.
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace okaki::io {

const char* mapped_file_status_name(MappedFileStatus status) noexcept {
  switch (status) {
    case MappedFileStatus::kOk:
      return "ok";
    case MappedFileStatus::kOpenFailed:
      return "open_failed";
    case MappedFileStatus::kStatFailed:
      return "stat_failed";
    case MappedFileStatus::kMapFailed:
      return "map_failed";
  }
  return "unknown";
}

MappedFile::MappedFile(MappedFile&& other) noexcept
    : mapped_(other.mapped_) {
#ifdef _WIN32
  file_handle_ = other.file_handle_;
  mapping_handle_ = other.mapping_handle_;
#endif
  other.mapped_ = {};
#ifdef _WIN32
  other.file_handle_ = nullptr;
  other.mapping_handle_ = nullptr;
#endif
}

MappedFile& MappedFile::operator=(MappedFile&& other) noexcept {
  if (this != &other) {
    close();
    mapped_ = other.mapped_;
#ifdef _WIN32
    file_handle_ = other.file_handle_;
    mapping_handle_ = other.mapping_handle_;
#endif
    other.mapped_ = {};
#ifdef _WIN32
    other.file_handle_ = nullptr;
    other.mapping_handle_ = nullptr;
#endif
  }
  return *this;
}

void MappedFile::close() noexcept {
#ifndef _WIN32
  if (!mapped_.empty()) {
    // mapped_ is a read-only view, but munmap takes void*; the pointer came
    // from mmap(), so casting away const here is safe (the mapping is
    // discarded immediately after).
    ::munmap(const_cast<void*>(static_cast<const void*>(mapped_.data())),
             mapped_.size());
  }
#endif
#ifdef _WIN32
  if (!mapped_.empty()) {
    // UnmapViewOfFile takes the view's base address, not the mapping handle;
    // the handle itself is released with CloseHandle below.
    UnmapViewOfFile(mapped_.data());
    mapped_ = {};
  }
#endif
  mapped_ = {};
#ifdef _WIN32
  if (mapping_handle_ != nullptr) {
    CloseHandle(static_cast<HANDLE>(mapping_handle_));
    mapping_handle_ = nullptr;
  }
  if (file_handle_ != nullptr) {
    CloseHandle(static_cast<HANDLE>(file_handle_));
    file_handle_ = nullptr;
  }
#endif
}

#ifdef _WIN32

MappedFileStatus MappedFile::open(const std::filesystem::path& path, MappedFile& out) noexcept {
  out.close();
  const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return MappedFileStatus::kOpenFailed;
  LARGE_INTEGER size{};
  if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0) {
    CloseHandle(file);
    return MappedFileStatus::kStatFailed;
  }
  const HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
  if (mapping == nullptr) {
    CloseHandle(file);
    return MappedFileStatus::kMapFailed;
  }
  void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
  if (view == nullptr) {
    CloseHandle(mapping);
    CloseHandle(file);
    return MappedFileStatus::kMapFailed;
  }
  out.file_handle_ = file;
  out.mapping_handle_ = mapping;
  out.mapped_ = {static_cast<const std::uint8_t*>(view), static_cast<std::size_t>(size.QuadPart)};
  return MappedFileStatus::kOk;
}

#else  // POSIX

MappedFileStatus MappedFile::open(const std::filesystem::path& path, MappedFile& out) noexcept {
  out.close();
  const int descriptor = ::open(path.c_str(), O_RDONLY);
  if (descriptor < 0) return MappedFileStatus::kOpenFailed;
  struct stat info {};
  if (::fstat(descriptor, &info) != 0 || info.st_size <= 0) {
    ::close(descriptor);
    return MappedFileStatus::kStatFailed;
  }
  // The mapping holds its own reference, so the descriptor closes immediately.
  void* view = ::mmap(nullptr, static_cast<std::size_t>(info.st_size), PROT_READ, MAP_PRIVATE,
                      descriptor, 0);
  if (view == MAP_FAILED) {
    ::close(descriptor);
    return MappedFileStatus::kMapFailed;
  }
  out.mapped_ = {static_cast<const std::uint8_t*>(view), static_cast<std::size_t>(info.st_size)};
  if (::close(descriptor) != 0) {
    ::munmap(const_cast<void*>(static_cast<const void*>(out.mapped_.data())),
             out.mapped_.size());
    out.mapped_ = {};
    return MappedFileStatus::kMapFailed;
  }
  return MappedFileStatus::kOk;
}

#endif  // _WIN32

}  // namespace okaki::io