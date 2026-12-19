// Backend abstraction seam (design §4.2, ARC-003/004): the vendor-neutral
// boundary through which the Runtime Core touches any GPU backend. Vendor
// types, handles, and error codes stay behind this interface inside the
// backend adapters (engine/backend/cuda); the core never sees them.
//
// Conventions:
// - Every operation returns a SeamError; nothing throws across the seam and
//   no vendor status escapes it (adapters translate).
// - Buffers, streams, and events are owned through std::unique_ptr: freeing
//   takes the pointer by reference and resets it, so a double free is a
//   detectable invalid argument, not undefined behavior.
// - Backends fail closed: an uninitialized or unavailable backend reports
//   SeamError::kUnsupported rather than degrading silently.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace okaki::backend {

/// Vendor-neutral outcome class shared by every backend operation.
enum class SeamError : std::uint8_t {
  kOk = 0,
  /// An argument (size, device index, pointer) is outside the valid range.
  kInvalidArgument,
  /// The backend or device has not been initialized.
  kNotInitialized,
  /// The operation is not valid in the current lifecycle state.
  kInvalidState,
  /// The requested device/host memory could not be allocated.
  kOutOfMemory,
  /// The backend, device, or capability is not available in this environment.
  kUnsupported,
  /// Anything else: reported verbatim so adapters never mask faults.
  kInternal,
};

/// Stable machine-readable name (diagnostics, matrix rows, tests).
const char* seam_error_name(SeamError error) noexcept;

/// Human-readable one-liner for logs and diagnostics.
const char* seam_error_message(SeamError error) noexcept;

/// A device-resident allocation owned by the backend (ARC-003: the handle
/// hides the vendor pointer; the core only ever sees this interface).
class IDeviceBuffer {
 public:
  virtual ~IDeviceBuffer() = default;

  virtual void* data() const noexcept = 0;
  virtual std::size_t size_bytes() const noexcept = 0;
  virtual std::size_t device_index() const noexcept = 0;
};

/// A page-locked host allocation for async transfers (device + pinned pair is
/// the RT-MEM transfer primitive).
class IPinnedBuffer {
 public:
  virtual ~IPinnedBuffer() = default;

  virtual void* data() const noexcept = 0;
  virtual std::size_t size_bytes() const noexcept = 0;
};

/// An ordered command stream. Synchronize blocks until all prior work on the
/// stream has completed.
class IStream {
 public:
  virtual ~IStream() = default;

  virtual SeamError synchronize() noexcept = 0;
};

/// A point in a stream's timeline: record attaches the event to a stream,
/// synchronize waits until the recorded work has completed.
class IEvent {
 public:
  virtual ~IEvent() = default;

  virtual SeamError record(IStream& stream) noexcept = 0;
  virtual SeamError synchronize() noexcept = 0;
};

struct GemmKey;  // defined in okaki/backend/gemm.h (forward decl breaks the cycle)

/// GEMM execution surface (RT-BE-003). Implementations live behind the seam
/// inside backend adapters; the runtime core never sees vendor types
/// (ARC-003/004). Ownership of the operand pointers stays with the caller;
/// the GEMM is enqueued on the caller's stream and completes before the
/// caller's next synchronization point.
class IGemm {
 public:
  virtual ~IGemm() = default;

  /// D = alpha * op(A) * op(B) + beta * C with alpha = 1, beta = 0 and
  /// C = D (the inference GEMM form). Pointers are device-resident and
  /// non-null; `stream` orders the operation.
  virtual SeamError matmul(const GemmKey& key, const void* a, const void* b, void* d,
                           IStream& stream) noexcept = 0;
};

/// One GPU backend instance (device context + allocation + stream/event
/// services). Exactly one active instance exists in the first release
/// (design §2); the factory that builds an adapter lives with the adapter,
/// never here, so this header stays vendor-free (ARC-004).
class IBackend {
 public:
  virtual ~IBackend() = default;

  /// Bring the backend (and its device context) up. Idempotent.
  virtual SeamError initialize() noexcept = 0;

  virtual std::size_t device_count() const noexcept = 0;
  virtual SeamError device_name(std::size_t index, std::string& name_out) const noexcept = 0;

  /// Allocate `bytes` on `device_index`. Zero-size allocations are rejected
  /// (kInvalidArgument) so callers cannot confuse them with failure sentinels.
  virtual SeamError allocate_device(std::size_t device_index, std::size_t bytes,
                                    std::unique_ptr<IDeviceBuffer>& out) noexcept = 0;
  /// Release a device allocation and reset `buffer`.
  virtual SeamError free_device(std::unique_ptr<IDeviceBuffer>& buffer) noexcept = 0;

  virtual SeamError allocate_pinned(std::size_t bytes, std::unique_ptr<IPinnedBuffer>& out) noexcept = 0;
  virtual SeamError free_pinned(std::unique_ptr<IPinnedBuffer>& buffer) noexcept = 0;

  /// Copies `bytes` from host memory into a device allocation at `dst_offset`.
  /// Synchronous: it returns only once the copy is complete. This is the
  /// load-time weight-placement primitive (RT-MEM-001); per-token weight
  /// movement never goes through it (RT-MEM-002).
  virtual SeamError copy_host_to_device(const void* src, std::size_t bytes,
                                        IDeviceBuffer& dst, std::size_t dst_offset) noexcept = 0;

  /// Queue a host-to-device copy on `copy_stream` (design §7: hybrid plans
  /// move activations on a dedicated copy stream so CPU-layer compute can
  /// overlap transfers; RT-MEM-002 — weights never ride this path per token).
  /// `src` must stay valid until the stream's next synchronization point.
  /// Adapters without queued-copy support report kUnsupported and callers
  /// must fail closed — there is no silent synchronous fallback.
  virtual SeamError enqueue_copy_host_to_device(const void* src, std::size_t bytes,
                                                IDeviceBuffer& dst, std::size_t dst_offset,
                                                IStream& copy_stream) noexcept {
    (void)src;
    (void)bytes;
    (void)dst;
    (void)dst_offset;
    (void)copy_stream;
    return SeamError::kUnsupported;
  }

  /// Queue a device-to-host copy on `copy_stream`. `dst` must stay valid
  /// until the stream's next synchronization point. Same fail-closed contract
  /// as `enqueue_copy_host_to_device`.
  virtual SeamError enqueue_copy_device_to_host(const IDeviceBuffer& src, std::size_t src_offset,
                                                void* dst, std::size_t bytes,
                                                IStream& copy_stream) noexcept {
    (void)src;
    (void)src_offset;
    (void)dst;
    (void)bytes;
    (void)copy_stream;
    return SeamError::kUnsupported;
  }

  virtual SeamError create_stream(std::unique_ptr<IStream>& out) noexcept = 0;
  virtual SeamError create_event(std::unique_ptr<IEvent>& out) noexcept = 0;

  /// Block until all work submitted through this backend has completed.
  virtual SeamError synchronize() noexcept = 0;

  /// Create the backend's GEMM surface (RT-BE-003). Backends without a GEMM
  /// implementation report kUnsupported rather than exposing a degraded
  /// surface; adapters that serve GEMM override this (design §4.2).
  virtual SeamError create_gemm(std::unique_ptr<IGemm>& out) noexcept {
    out.reset();
    return SeamError::kUnsupported;
  }
};

}  // namespace okaki::backend