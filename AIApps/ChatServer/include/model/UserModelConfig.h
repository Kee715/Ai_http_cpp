#pragma once

#include "model/ModelProtocol.h"
#include <boost/json/object.hpp>
#include <stdexcept>
#include <string>

struct UserModelConfig {
    std::string baseUrl;
    std::string model;
    std::string apiKey;
    ModelProtocol protocol = ModelProtocol::OpenAIChatCompletions;

    // 查询模型列表时还没有选定模型。空密钥仅允许复用当前用户同一接口的密钥。
    static UserModelConfig fromInput(const std::string& username, const boost::json::object& input,
                                     ModelOperation operation);
    // 校验通过后才写入数据库，返回本次保存的配置。
    static UserModelConfig save(const std::string& username, const boost::json::object& input);
    static bool load(const std::string& userId, UserModelConfig& config);
    static void remove(const std::string& userId);

    // 校验 HTTPS 基础地址，按协议和操作补全接口路径及查询参数。
    static std::string buildEndpointUrl(const std::string& baseUrl,
        ModelProtocol protocol = ModelProtocol::OpenAIChatCompletions,
        ModelOperation operation = ModelOperation::Chat);
};

class ModelConfigInputError : public std::invalid_argument {
public:
    using std::invalid_argument::invalid_argument;
};
