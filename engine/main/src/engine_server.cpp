#include "okaki/engine_server.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "okaki/handshake_policy.h"
#include "okaki/model_digest.h"
#include "okaki/version.h"

namespace okaki::engine {
namespace {

// Protobuf string fields carry UTF-8. MSVC's narrow std::filesystem::path
// constructor would interpret those bytes in the active ANSI code page, so on
// Windows the path is converted to wide characters as UTF-8 explicitly.
// Invalid UTF-8 yields an empty path, which fails closed at open/verify time.
std::filesystem::path path_from_utf8(const std::string& utf8) {
#ifdef _WIN32
    if (utf8.empty()) {
        return std::filesystem::path();
    }
    const int needed = ::MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return std::filesystem::path();
    }
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                          static_cast<int>(utf8.size()), wide.data(), needed);
    return std::filesystem::path(std::move(wide));
#else
    return std::filesystem::path(utf8);
#endif
}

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

LifecycleServiceImpl::LifecycleServiceImpl(EngineRuntimeState* state, GenerationSlot* slot,
                                           std::string instance_token)
    : state_(state), slot_(slot), instance_token_(std::move(instance_token)) {}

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
    (void)reply;
    grpc::Status auth = check_instance_token(context, instance_token_);
    if (!auth.ok()) {
        return auth;
    }
    if (state_->state() != RuntimeState::Ready) {
        return grpc::Status(grpc::FAILED_PRECONDITION,
                            "engine is not READY; see compat_decision (OKK-CPV-0001)");
    }
    if (request->plan_id().empty()) {
        return grpc::Status(grpc::INVALID_ARGUMENT, "Load requires a non-empty plan_id");
    }
    // OD-12 model locator (design §16, issue #190): the request must carry
    // the registry ID, the canonical SHA-256 digest, and the resolved file
    // path. A missing or malformed locator fails closed instead of silently
    // falling back, so the engine never binds a plan without a verifiable
    // model identity (RT-COMP-007, RT-MEM-001).
    if (request->model_registry_id().empty() || request->model_file_path().empty() ||
        !core::is_canonical_sha256_hex(request->model_digest_sha256())) {
        return grpc::Status(
            grpc::INVALID_ARGUMENT,
            "Load requires the OD-12 model locator: non-empty model_registry_id and "
            "model_file_path plus a 64-char lowercase-hex model_digest_sha256 "
            "(OKK-MDL-LOCATOR-ABSENT)");
    }
    // Digest verification runs before the plan is bound and before any
    // mapping (§8 VERIFY precedent): an unreadable or mismatched locator
    // file rejects the load fail-closed and leaves the slot unbound.
    const core::ModelDigestStatus digest_status =
        core::verify_model_file_digest(path_from_utf8(request->model_file_path()),
                                       request->model_digest_sha256());
    if (digest_status != core::ModelDigestStatus::kOk) {
        return grpc::Status(
            grpc::FAILED_PRECONDITION,
            std::string("model locator file failed digest verification (")
                .append(core::model_digest_status_name(digest_status))
                // Only the digest-mismatch code here: OKK-MDL-LOCATOR-ABSENT
                // is reserved for malformed locator requests (errors registry).
                .append("; OKK-MDL-DIGEST-MISMATCH)"));
    }
    // Binding the admitted plan is the fail-closed gate: until weights are
    // provisioned (later M5 PR) every generation path checks this binding and
    // fails closed, so binding alone can never produce silent empty output.
    // Generation stays kNoExecutor until a digest-verified load path exists;
    // the locator check above is that path's trust precondition (issue #190).
    if (!slot_->bind(request->plan_id(), request->plan_digest())) {
        return grpc::Status(
            grpc::FAILED_PRECONDITION,
            "plan already bound or digest is not a canonical 64-char lowercase-hex plan digest");
    }
    // The engine does not resolve registry revisions yet; the control plane
    // already carries the revision from the applied plan (design §6.2).
    return grpc::Status::OK;
}

grpc::Status LifecycleServiceImpl::Unload(grpc::ServerContext* context,
                                          const v1::UnloadRequest* request,
                                          v1::UnloadResponse* reply) {
    (void)reply;
    grpc::Status auth = check_instance_token(context, instance_token_);
    if (!auth.ok()) {
        return auth;
    }
    if (!slot_->unbind(request->plan_id())) {
        return grpc::Status(grpc::FAILED_PRECONDITION,
                            "no generation slot bound to this plan_id, or a generation is active");
    }
    return grpc::Status::OK;
}

namespace {

// Fallback provider while no weights are provisioned: an empty vocabulary
// drives run_greedy_generation into its fail-closed kNoExecutor outcome
// instead of letting the service dereference a null provider.
class NoWeightsProvider final : public LogitsProvider {
  public:
    std::uint32_t vocab_size() const noexcept override { return 0; }
    std::uint32_t eos_token() const noexcept override { return 0; }
    bool compute_logits(std::span<const std::uint32_t>, float*) noexcept override {
        return false;
    }
};

grpc::Status generation_error_status(GenerationError error) {
    switch (error) {
        case GenerationError::kOk:
            return grpc::Status::OK;
        case GenerationError::kNotLoaded:
            return grpc::Status(grpc::FAILED_PRECONDITION,
                                "no model plan is bound to the generation slot; Load first");
        case GenerationError::kPlanMismatch:
            return grpc::Status(grpc::FAILED_PRECONDITION,
                                "request plan does not match the loaded plan (PLAN_STALE)");
        case GenerationError::kSlotBusy:
            // Registered overload code: the single slot is the bounded queue.
            return grpc::Status(grpc::RESOURCE_EXHAUSTED,
                                "generation slot busy (OKK-SRV-OVERLOADED)");
        case GenerationError::kNoExecutor:
            return grpc::Status(
                grpc::UNAVAILABLE,
                "model weights are not provisioned; execution core lands with M5 (RT-COMP-007 "
                "stable error, stream not reported as successful)");
        case GenerationError::kInvalidRequest:
            return grpc::Status(grpc::INVALID_ARGUMENT,
                                "Generate requires a non-empty prompt and positive "
                                "max_new_tokens");
    }
    return grpc::Status(grpc::UNKNOWN, "unmapped generation error");
}

}  // namespace

InferenceServiceImpl::InferenceServiceImpl(GenerationSlot* slot, LogitsProvider* provider,
                                           std::string instance_token)
    : slot_(slot), provider_(provider), instance_token_(std::move(instance_token)) {}

grpc::Status InferenceServiceImpl::GenerateStream(
    grpc::ServerContext* context, const v1::GenerateRequest* request,
    grpc::ServerWriter<v1::GenerateDelta>* writer) {
    grpc::Status auth = check_instance_token(context, instance_token_);
    if (!auth.ok()) {
        return auth;
    }

    NoWeightsProvider no_weights;
    LogitsProvider& provider = provider_ != nullptr ? *provider_ : no_weights;

    GenerateParams params;
    params.plan_id = request->plan_id();
    params.correlation_id = request->correlation_id();
    params.prompt_tokens =
        std::span<const std::uint32_t>(request->prompt_tokens().data(),
                                       static_cast<std::size_t>(request->prompt_tokens_size()));
    params.max_new_tokens = request->max_new_tokens();

    bool write_failed = false;
    GenerationResult result = run_greedy_generation(
        *slot_, params, provider, [&](std::uint32_t token) {
            if (write_failed) {
                return false;
            }
            v1::GenerateDelta delta;
            delta.add_tokens(token);
            delta.set_done(false);
            if (!writer->Write(delta)) {
                // Client cancellation or transport failure (RT-API-007):
                // closing here reclaims the slot for the next request.
                write_failed = true;
                return false;
            }
            return true;
        });

    if (result.error != GenerationError::kOk) {
        // Never stream a final delta after an error: the response must not be
        // reported as successful (RT-COMP-007).
        return generation_error_status(result.error);
    }
    if (write_failed) {
        // Cancellation closes the stream cleanly per RT-API-007.
        return grpc::Status::OK;
    }

    v1::GenerateDelta final_delta;
    final_delta.set_done(true);
    final_delta.set_finish_reason(result.finish == FinishReason::kStop ? "stop" : "length");
    if (!writer->Write(final_delta)) {
        return grpc::Status::OK;
    }
    return grpc::Status::OK;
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
