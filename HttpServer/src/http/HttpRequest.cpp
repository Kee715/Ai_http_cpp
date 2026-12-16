#include "http/HttpRequest.h"
#include "HttpSyntax.h"

#include <charconv>
#include <string_view>
#include <utility>

namespace {

// 先按原始的 & 和 = 分段，再解码，避免把值中的 %26 和 %3D 当成分隔符。
bool decodeQueryPart(std::string_view part, std::string& result) {
    result.reserve(part.size());
    for (std::size_t i = 0; i < part.size(); ++i) {
        unsigned char c = part[i];
        if (c == '%') {
            if (part.size() - i < 3) return false;
            const auto* begin = part.data() + i + 1;
            const auto parsed = std::from_chars(begin, begin + 2, c, 16);
            if (parsed.ec != std::errc{} || parsed.ptr != begin + 2) return false;
            i += 2;
        } else if (c == '+') {
            c = ' ';
        }
        if (c < 0x20 || c == 0x7f) return false;
        result.push_back(static_cast<char>(c));
    }
    return true;
}

const std::string& lookup(const HttpRequest::Fields& fields, const std::string& name) {//由建取值
    static const std::string empty;
    const auto it = fields.find(name);
    return it == fields.end() ? empty : it->second;
}
//解析cookie
//Cookie: theme=dark; auth_session=abc123
HttpRequest::Fields parseCookies(std::string_view value) {//value:theme=dark; auth_session=abc123
    HttpRequest::Fields cookies;
    while (!value.empty()) {
        const auto end = value.find(';');
        const auto item = httpSyntax::trim(value.substr(0, end));
        const auto equal = item.find('=');
        if (equal != std::string_view::npos && httpSyntax::isToken(item.substr(0, equal))) {
            // 保留值中的等号。同名 Cookie 沿用第一个值。
            cookies.emplace(item.substr(0, equal), item.substr(equal + 1));
        }
        if (end == std::string_view::npos) break;
        value.remove_prefix(end + 1);//根据；获取下一个cookie键值对 观察end+1后的字符串
    }
    return cookies;
}
//Content-Type, Authorization, X-Request-ID
std::optional<std::vector<std::string>> parseHeaderNames(std::string_view value) {//解析请求头
    std::vector<std::string> names;
    if (value.empty()) return names;

    for (;;) {
        const auto end = value.find(',');
        const auto name = httpSyntax::trim(value.substr(0, end));
        if (!httpSyntax::isToken(name)) return std::nullopt;//格式错误，解析失败，代表没有容器构造出来。
        names.push_back(httpSyntax::lower(name));
        if (end == std::string_view::npos) return names;
        value.remove_prefix(end + 1);
    }
}

} // namespace

bool HttpRequest::storeQuery(std::string_view query) {
    query_ = query;
    while (!query.empty()) {
        const auto end = query.find('&');
        const auto item = query.substr(0, end);
        if (!item.empty()) {
            const auto equal = item.find('=');
            std::string name, value;
            if (!decodeQueryPart(item.substr(0, equal), name) || name.empty()) return false;
            if (equal != std::string_view::npos && !decodeQueryPart(item.substr(equal + 1), value))
                return false;
            queryParams_[std::move(name)].push_back(std::move(value));
        }
        if (end == std::string_view::npos) break;
        query.remove_prefix(end + 1);
    }
    return true;
}

const std::string& HttpRequest::getQueryParam(const std::string& name) const {
    static const std::string empty;
    const auto it = queryParams_.find(name);
    return it == queryParams_.end() ? empty : it->second.front();
}

void HttpRequest::storeHeader(std::string name, std::string value) {//存储请求头
    if (name == "cookie") {
        cookies_ = parseCookies(value);//解析cookie
    } else if (name == "access-control-request-headers") {//值本身就是一个请求投列表
        // 多行声明属于同一份列表，后面的行不能覆盖前面的请求头名称。
        const auto previous = headers_.find(name);
        if (previous != headers_.end())
            value = previous->second + ", " + value;//末尾拼接
        requestedHeaderNames_ = parseHeaderNames(value);
    }
    headers_.insert_or_assign(std::move(name), std::move(value));
}

const std::string& HttpRequest::getHeader(const std::string& name) const {//获取请求头
    return lookup(headers_, httpSyntax::lower(name));
}

const std::string& HttpRequest::getCookie(const std::string& name) const {//根据名字获取cookie
    return lookup(cookies_, name);
}
