#pragma once
#include "model/ModelProtocol.h"
#include <stdexcept>
#include <string>

struct UserModelConfig {
    std::string baseUrl;
    std::string model;
    std::string apiKey;
    ModelProtocol protocol = ModelProtocol::OpenAIChatCompletions;
};

struct ValidatedModelEndpoint {
    std::string url;
    std::string pinnedAddress;
};

class ModelConfigInputError : public std::invalid_argument {
public:
    using std::invalid_argument::invalid_argument;
};

class UserModelConfigStore {
public:
    static bool load(const std::string& userId, UserModelConfig& config);
    static void save(const std::string& userId, const UserModelConfig& config);
    static void remove(const std::string& userId);
    static ValidatedModelEndpoint validateEndpoint(const std::string& baseUrl, bool resolve,
        ModelProtocol protocol = ModelProtocol::OpenAIChatCompletions,
        ModelOperation operation = ModelOperation::Chat);
};
