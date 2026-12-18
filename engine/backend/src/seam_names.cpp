#include "okaki/backend/seam.h"

namespace okaki::backend {

const char* seam_error_name(SeamError error) noexcept {
  switch (error) {
    case SeamError::kOk:
      return "OK";
    case SeamError::kInvalidArgument:
      return "INVALID_ARGUMENT";
    case SeamError::kNotInitialized:
      return "NOT_INITIALIZED";
    case SeamError::kInvalidState:
      return "INVALID_STATE";
    case SeamError::kOutOfMemory:
      return "OUT_OF_MEMORY";
    case SeamError::kUnsupported:
      return "UNSUPPORTED";
    case SeamError::kInternal:
      return "INTERNAL";
  }
  return "INTERNAL";
}

const char* seam_error_message(SeamError error) noexcept {
  switch (error) {
    case SeamError::kOk:
      return "operation completed";
    case SeamError::kInvalidArgument:
      return "an argument is outside the valid range";
    case SeamError::kNotInitialized:
      return "the backend or device is not initialized";
    case SeamError::kInvalidState:
      return "the operation is not valid in the current lifecycle state";
    case SeamError::kOutOfMemory:
      return "the requested memory could not be allocated";
    case SeamError::kUnsupported:
      return "the backend, device, or capability is not available";
    case SeamError::kInternal:
      return "an internal backend fault occurred";
  }
  return "an internal backend fault occurred";
}

}  // namespace okaki::backend