#pragma once

#include <boost/json.hpp>
#include <string>

enum class ModelProtocol { OpenAIChatCompletions, AnthropicMessages };
enum class ModelOperation { Chat, ListModels };

std::string protocolName(ModelProtocol protocol);
ModelProtocol parseProtocol(const std::string& name);
boost::json::object encodeModelRequest(ModelProtocol protocol, const boost::json::object& request);//编码
boost::json::object decodeAnthropicResponse(const boost::json::object& response);//将 Anthropic 内容块转换为统一消息
