#pragma once

#include <utility>
#include <boost/asio/awaitable.hpp>

#include "model/UserModelConfig.h"
#include "model/ModelStream.h"
#include <boost/json.hpp>
#include <stdexcept>
#include <vector>
//继承一个报错类
class ModelHttpError : public std::runtime_error {
public:
    ModelHttpError(long status, const std::string& message) : std::runtime_error(message), status(status) {}
    long status;
};
//模型信息结构体
struct ModelInfo {
    std::string id;
    std::string name;
};
// onText 仅用于实时显示，协程完成后返回本轮完整消息。
boost::asio::awaitable<boost::json::object> streamModelMessage(
    const UserModelConfig& config, const boost::json::object& payload,
    const ModelTextSink& onText, std::string outputPrefix = {});
//列出可用模型
std::vector<ModelInfo> listAvailableModels(const UserModelConfig& config);

// 工作线程退出后、清空缓存的curl连接
void clearModelConnections();
