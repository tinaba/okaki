#include "okaki/diag_routes.h"

namespace okaki::core {

bool is_known_operation(std::string_view operation) {
    for (const std::string_view known : kOperationClasses) {
        if (known == operation) {
            return true;
        }
    }
    return false;
}

bool RouteReporter::set_route(std::string_view operation, std::string_view route) {
    if (!is_known_operation(operation) || route.empty()) {
        return false;
    }
    const std::lock_guard<std::mutex> guard(mutex_);
    routes_.insert_or_assign(std::string(operation), std::string(route));
    return true;
}

std::vector<std::string> RouteReporter::routes() const {
    const std::lock_guard<std::mutex> guard(mutex_);
    std::vector<std::string> out;
    out.reserve(kOperationClasses.size());
    for (const std::string_view operation : kOperationClasses) {
        const auto it = routes_.find(std::string(operation));
        out.emplace_back(std::string(operation) + "=" +
                         (it != routes_.end() ? it->second
                                              : std::string(kPendingRoute)));
    }
    return out;
}

}  // namespace okaki::core