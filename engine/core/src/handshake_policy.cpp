#include "okaki/handshake_policy.h"

namespace okaki::core {

HandshakePolicyResult evaluate_handshake(std::uint32_t client_major,
                                         std::uint32_t client_minor,
                                         std::uint64_t client_capabilities) {
    HandshakePolicyResult result;
    if (client_major != kProtoMajor) {
        result.rejection_reason =
            "OKK-CPV-0001: protocol major " + std::to_string(client_major) +
            " is unknown; engine speaks major " + std::to_string(kProtoMajor) + ".";
        return result;
    }
    if (client_minor > kProtoMinor) {
        result.rejection_reason =
            "OKK-CPV-0001: control plane requires protocol minor " +
            std::to_string(client_minor) + " but this engine build speaks " +
            std::to_string(kProtoMinor) + ".";
        return result;
    }
    if ((client_capabilities & kRequiredCapabilities) != kRequiredCapabilities) {
        result.rejection_reason =
            "OKK-CPV-0001: control plane is missing required capability bit 0 "
            "(lifecycle/diagnostics v1).";
        return result;
    }
    result.accepted = true;
    return result;
}

}  // namespace okaki::core
