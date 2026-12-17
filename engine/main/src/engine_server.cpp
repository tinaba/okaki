#include "okaki/engine_server.h"

#include <chrono>

#include "okaki/handshake_policy.h"
#include "okaki/version.h"

namespace okaki::engine {
namespace {

std::uint64_t now_unix_ms() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
}

// Shared per-instance token check (SEC-005): the token arrives on stdin from
// the control plane and must appear as x-okaki-instance-token metadata.
// Loopback-only transport plus a per-instance ephemeral token means an
// early-exit string compare adds no practical side channel.
grpc::Status check_instance_token(grpc::ServerContext* context,
                                  const std::string& instance_token) {
    const auto& metadata = context->client_metadata();
    for (const auto& entry : metadata) {
        if (entry.first == kInstanceTokenHeader) {
            if (entry.second == instance_token) {
                return grpc::Status::OK;
            }
            return grpc::Status(grpc::UNAUTHENTICATED,
                                "instance token mismatch (OKK-SEC-0102)");
        }
    }
    return grpc::Status(grpc::UNAUTHENTICATED,
                        "missing x-okaki-instance-token metadata (OKK-SEC-0102)");
}

v1::EngineState map_state(RuntimeState state) {
    switch (state) {
        case RuntimeState::Starting:
            return v1::ENGINE_STATE_STARTING;
        case RuntimeState::Ready:
            return v1::ENGINE_STATE_READY;
        case RuntimeState::CompatFailClosed:
            return v1::ENGINE_STATE_COMPAT_FAIL_CLOSED;
    }
    return v1::ENGINE_STATE_UNSPECIFIED;
}

}  // namespace

LifecycleServiceImpl::LifecycleServiceImpl(EngineRuntimeState* state,
                                           std::string instance_token)
    : state_(state), instance_token_(std::move(instance_token)) {}

grpc::Status LifecycleServiceImpl::Handshake(grpc::ServerContext* context,
                                             const v1::HandshakeRequest* request,
                                             v1::HandshakeResponse* reply) {
    grpc::Status auth = check_instance_token(context, instance_token_);
    if (!auth.ok()) {
        return auth;
    }
    reply->set_proto_major(core::kProtoMajor);
    reply->set_proto_minor(core::kProtoMinor);
    reply->set_capability_bitmap(core::kRequiredCapabilities);
    reply->set_build_version(okaki::core::kVersion);

    const core::HandshakePolicyResult policy = core::evaluate_handshake(
        request->proto_major(), request->proto_minor(), request->capability_bitmap());
    reply->set_accepted(policy.accepted);
    reply->set_rejection_reason(policy.rejection_reason);
    // The rejection is reported in-band (accepted=false) per Appendix A; the
    // RPC itself succeeds so the control plane can log the exact reason.
    return grpc::Status::OK;
}

grpc::Status LifecycleServiceImpl::Load(grpc::ServerContext* context,
                                        const v1::LoadRequest* request,
                                        v1::LoadResponse* reply) {
    (void)request;
    (void)reply;
    grpc::Status auth = check_instance_token(context, instance_token_);
    if (!auth.ok()) {
        return auth;
    }
    if (state_->state() != RuntimeState::Ready) {
        return grpc::Status(grpc::FAILED_PRECONDITION,
                            "engine is not READY; see compat_decision (OKK-CPV-0001)");
    }
    // Model execution lands with M5; rejecting explicitly is safer than a
    // silent stub that could be mistaken for a successful load.
    return grpc::Status(grpc::UNIMPLEMENTED,
                        "model Load is implemented with M5 (PR-034..PR-043)");
}

grpc::Status LifecycleServiceImpl::Unload(grpc::ServerContext* context,
                                          const v1::UnloadRequest* request,
                                          v1::UnloadResponse* reply) {
    (void)request;
    (void)reply;
    grpc::Status auth = check_instance_token(context, instance_token_);
    if (!auth.ok()) {
        return auth;
    }
    return grpc::Status(grpc::UNIMPLEMENTED,
                        "model Unload is implemented with M5 (PR-034..PR-043)");
}

DiagnosticsServiceImpl::DiagnosticsServiceImpl(EngineRuntimeState* state,
                                               const core::RouteReporter* routes,
                                               std::string instance_token)
    : state_(state), routes_(routes), instance_token_(std::move(instance_token)) {}

void DiagnosticsServiceImpl::fill_health(v1::EngineHealth* health) {
    health->set_state(map_state(state_->state()));
    health->set_compat_decision(state_->decision_text());
    // diag-routes: per-operation-class route names, registered once per load
    // and never mutated from the generation hot path (RT-OP-006).
    if (routes_ != nullptr) {
        for (const std::string& route : routes_->routes()) {
            health->add_active_routes(route);
        }
    }
    const gpu::NvmlProbeResult probe = gpu::probe_nvml();
    if (probe.available) {
        v1::NvmlSnapshot* snapshot = health->mutable_nvml();
        snapshot->set_gpu_uuid(probe.gpu_uuid);
        snapshot->set_driver_version(probe.driver_version);
        snapshot->set_free_memory_bytes(probe.free_memory_bytes);
        snapshot->set_temperature_celsius(probe.temperature_celsius);
        snapshot->set_power_usage_milliwatts(probe.power_usage_milliwatts);
    }
    // Certification watermark: M2 binaries are never certified evidence yet
    // (PM-04); the console renders it verbatim.
    health->set_certification_watermark("experimental");
}

grpc::Status DiagnosticsServiceImpl::Health(grpc::ServerContext* context,
                                            const v1::HealthRequest* request,
                                            v1::EngineHealth* reply) {
    (void)request;
    grpc::Status auth = check_instance_token(context, instance_token_);
    if (!auth.ok()) {
        return auth;
    }
    fill_health(reply);
    return grpc::Status::OK;
}

grpc::Status DiagnosticsServiceImpl::Snapshot(grpc::ServerContext* context,
                                              const v1::SnapshotRequest* request,
                                              v1::EngineSnapshot* reply) {
    (void)request;
    grpc::Status auth = check_instance_token(context, instance_token_);
    if (!auth.ok()) {
        return auth;
    }
    fill_health(reply->mutable_health());
    const std::uint64_t now = now_unix_ms();
    reply->set_snapshot_unix_ms(now);
    reply->set_last_heartbeat_unix_ms(now);
    return grpc::Status::OK;
}

}  // namespace okaki::engine
