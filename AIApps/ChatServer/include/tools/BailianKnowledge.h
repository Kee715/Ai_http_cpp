#pragma once

#include <boost/json.hpp>
#include <string>

// 百炼知识库配置完整时才对模型提供检索工具。
bool knowledgeSearchConfigured();

// 查询知识库并返回有限长度的文档片段及来源。
std::string knowledgeSearch(const boost::json::object& args);
