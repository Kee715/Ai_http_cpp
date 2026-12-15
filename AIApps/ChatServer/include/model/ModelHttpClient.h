#pragma once

#include "model/UserModelConfig.h"
#include "model/ModelStream.h"
#include <boost/json.hpp>
#include <stdexcept>
#include <vector>

class ModelHttpError : public std::runtime_error {
public:
    ModelHttpError(long status, const std::string& message) : std::runtime_error(message), status(status) {}
    long status;
};

struct ModelInfo {
    std::string id;
    std::string name;
};

boost::json::object requestModelJson(const UserModelConfig& config,
    ModelOperation operation, const boost::json::object* payload = nullptr, const std::string& cursor = {});
boost::json::object streamModelMessage(const UserModelConfig& config,
    const boost::json::object& payload, const ModelTextSink& onText);
std::vector<ModelInfo> listAvailableModels(const UserModelConfig& config);
