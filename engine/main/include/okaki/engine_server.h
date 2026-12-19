// gRPC service surface for okaki-engine (PR-016/PR-018, design §5.3):
// Lifecycle.Handshake enforces the protocol policy fail-closed; Diagnostics
// is the sole NVML state path to the control plane (PB-03). All methods
// require the per-instance token the control plane passed on stdin (SEC-005)
// via the x-okaki-instance-token metadata header.
#pragma once

#include <memory>
#include <string>

#include <grpcpp/grpcpp.h>

#include "okaki/engine_state.h"
#include "okaki/diag_routes.h"
#include "okaki/generation.h"
#include "okaki/gpu/nvml_probe.h"
#include "okaki/engine/v1/diagnostics.grpc.pb.h"
#include "okaki/engine/v1/inference.grpc.pb.h"
#include "okaki/engine/v1/lifecycle.grpc.pb.h"

namespace okaki::engine {

// Metadata header carrying the per-instance token (design §5.3).
inline constexpr const char* kInstanceTokenHeader = "x-okaki-instance-token";

class LifecycleServiceImpl final : public v1::Lifecycle::Service {
  public:
    LifecycleServiceImpl(EngineRuntimeState* state, GenerationSlot* slot,
                         std::string instance_token);

    grpc::Status Handshake(grpc::ServerContext* context,
                           const v1::HandshakeRequest* request,
                           v1::HandshakeResponse* reply) override;
    // Load binds the admitted plan to the single generation slot (PR-041).
    // Per OD-12 (design §16, issue #190) the request must carry the model
    // locator (registry ID + file SHA-256 + resolved path); a missing,
    // malformed, or digest-mismatching locator fails closed before binding.
    // Weight provisioning lands with a later M5 PR; the binding itself is
    // the fail-closed gate every generation path checks.
    grpc::Status Load(grpc::ServerContext* context, const v1::LoadRequest* request,
                      v1::LoadResponse* reply) override;
    grpc::Status Unload(grpc::ServerContext* context,
                        const v1::UnloadRequest* request,
                        v1::UnloadResponse* reply) override;

  private:
    EngineRuntimeState* state_;
    GenerationSlot* slot_;
    std::string instance_token_;
};

class DiagnosticsServiceImpl final : public v1::Diagnostics::Service {
  public:
    // `routes` reports the selected implementation route per operation class
    // (diag-routes, RT-OP-006); null reports no routes at all, which is the
    // fail-closed default — Health then carries an empty route list.
    DiagnosticsServiceImpl(EngineRuntimeState* state,
                           const core::RouteReporter* routes,
                           std::string instance_token);

    grpc::Status Health(grpc::ServerContext* context, const v1::HealthRequest* request,
                        v1::EngineHealth* reply) override;
    grpc::Status Snapshot(grpc::ServerContext* context,
                          const v1::SnapshotRequest* request,
                          v1::EngineSnapshot* reply) override;

  private:
    void fill_health(v1::EngineHealth* health);

    EngineRuntimeState* state_;
    const core::RouteReporter* routes_;
    std::string instance_token_;
};

// Inference.GenerateStream (PR-041, design Appendix A): single-slot greedy
// generation streamed as one delta per token. Every failure maps to exactly
// one stable gRPC status so a worker failure can never surface as a partial
// success (RT-COMP-007).
class InferenceServiceImpl final : public v1::Inference::Service {
  public:
    InferenceServiceImpl(GenerationSlot* slot, LogitsProvider* provider,
                         std::string instance_token);

    grpc::Status GenerateStream(grpc::ServerContext* context,
                                const v1::GenerateRequest* request,
                                grpc::ServerWriter<v1::GenerateDelta>* writer) override;

  private:
    GenerationSlot* slot_;
    // Null until model provisioning binds weights to the slot; a null
    // provider fails generation closed with kNoExecutor semantics.
    LogitsProvider* provider_;
    std::string instance_token_;
};

}  // namespace okaki::engine
