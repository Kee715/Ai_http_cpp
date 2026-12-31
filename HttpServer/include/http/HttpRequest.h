#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// HttpContext 填写请求，Router 在匹配成功的副本上补充路径参数。
class HttpRequest {
public:
    using Fields = std::unordered_map<std::string, std::string>;
    using QueryParams = std::unordered_map<std::string, std::vector<std::string>>;

    const std::string& method() const { return method_; }
    const std::string& path() const { return path_; }
    const std::string& version() const { return version_; }
    const std::string& query() const { return query_; } // 问号之后的原始查询字符串
    const QueryParams& queryParams() const { return queryParams_; }
    // 返回第一个解码后的值；要区分缺失、空值或重复参数，使用 queryParams()。
    const std::string& queryParam(const std::string& name) const;
    const std::string& body() const { return body_; }
    const Fields& pathParams() const { return pathParams_; } // 参数名 → 路径中的值
    const Fields& headers() const { return headers_; }

    // 请求头名称忽略大小写，Cookie 名称区分大小写。缺失时返回空字符串。
    const std::string& header(const std::string& name) const;
    const std::string& cookie(const std::string& name) const;

    // 预检请求声明的头名称。未指定时列表为空，格式错误时为 nullopt。
    const std::optional<std::vector<std::string>>& requestedHeaderNames() const {
        return requestedHeaderNames_;
    }

private:
    friend class HttpContext;
    friend class Router;
    HttpRequest() = default;

    //为友元类提供了函数使用
    void storeHeader(std::string name, std::string value);
    bool storeQuery(std::string_view query);

    std::string method_;
    std::string path_;
    std::string version_;
    std::string query_;
    QueryParams queryParams_;
    std::string body_;//请求体
    Fields pathParams_;//路径参数
    Fields headers_;//请求头
    Fields cookies_;
    std::optional<std::vector<std::string>> requestedHeaderNames_{std::in_place};//直接构造了一个空vector
};
