#pragma once
#include <string>

struct UserModelConfig {
    std::string baseUrl;
    std::string model;
    std::string apiKey;
};

struct ValidatedModelEndpoint {
    std::string url;
    std::string pinnedAddress;
};

class UserModelConfigStore {
public:
    static bool load(const std::string& userId, UserModelConfig& config);
    static void save(const std::string& userId, const UserModelConfig& config);
    static void remove(const std::string& userId);
    static ValidatedModelEndpoint validateEndpoint(const std::string& baseUrl, bool resolve);
};
