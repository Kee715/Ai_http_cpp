#include "http/HttpRequest.h"
#include "HttpSyntax.h"

#include <string_view>
#include <utility>

namespace {

const std::string& lookup(const HttpRequest::Fields& fields, const std::string& name) {
    static const std::string empty;
    const auto it = fields.find(name);
    return it == fields.end() ? empty : it->second;
}

HttpRequest::Fields parseCookies(std::string_view value) {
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
        value.remove_prefix(end + 1);
    }
    return cookies;
}

std::optional<std::vector<std::string>> parseHeaderNames(std::string_view value) {
    std::vector<std::string> names;
    if (value.empty()) return names;

    for (;;) {
        const auto end = value.find(',');
        const auto name = httpSyntax::trim(value.substr(0, end));
        if (!httpSyntax::isToken(name)) return std::nullopt;
        names.push_back(httpSyntax::lower(name));
        if (end == std::string_view::npos) return names;
        value.remove_prefix(end + 1);
    }
}

} // namespace

void HttpRequest::storeHeader(std::string name, std::string value) {
    if (name == "cookie") {
        cookies_ = parseCookies(value);
    } else if (name == "access-control-request-headers") {
        // 多行声明属于同一份列表，后面的行不能覆盖前面的请求头名称。
        const auto previous = headers_.find(name);
        if (previous != headers_.end()) value = previous->second + ", " + value;
        requestedHeaderNames_ = parseHeaderNames(value);
    }
    headers_.insert_or_assign(std::move(name), std::move(value));
}

const std::string& HttpRequest::getHeader(const std::string& name) const {
    return lookup(headers_, httpSyntax::lower(name));
}

const std::string& HttpRequest::getCookie(const std::string& name) const {
    return lookup(cookies_, name);
}
