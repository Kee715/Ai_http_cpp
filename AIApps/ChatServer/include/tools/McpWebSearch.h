#pragma once 

#include <boost/json.hpp>

#include <string>

bool mcpSearchConfigured();

std::string mcpWebSearch(const boost::json::object& args);
// 按自然语言搜索 AutoMCP 工具信息。
std::string mcpDiscoverTools(const boost::json::object& args);

// 调用指定的 AutoMCP 工具；调用前由 AIClient 检查它是否来自本轮发现结果。
std::string mcpCallTool(const boost::json::object& args);
