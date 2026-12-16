#pragma once

#include <string>
#include <string_view>

namespace httpSyntax {

// HTTP 可选空白只有空格和水平制表符，保留值内部的空白。
inline std::string_view trim(std::string_view value) {
    const auto first = value.find_first_not_of(" \t");//空格或者制表符
    if (first == std::string_view::npos) return {};
    return value.substr(first, value.find_last_not_of(" \t") - first + 1);
}

inline std::string lower(std::string_view text) {//文本转小写
    std::string result(text);
    for (char& c : result) {
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    }
    return result;
}

// 方法和请求头名称共用 HTTP token 字符集。
inline bool isToken(std::string_view text) {
    constexpr std::string_view allowed =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!#$%&'*+-.^_`|~";
    return !text.empty() && text.find_first_not_of(allowed) == std::string_view::npos;
}

} // namespace httpSyntax
