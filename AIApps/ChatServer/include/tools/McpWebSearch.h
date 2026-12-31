#pragma once 

#include <boost/json.hpp>

#include <string>

bool mcpSearchConfigured();
//联网搜索
std::string mcpWebSearch(const boost::json::object& args);

// 搜索可用工具
std::string mcpDiscoverTools(const boost::json::object& args);

// 调用指定工具
std::string mcpCallTool(const boost::json::object& args);
