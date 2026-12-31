#include "http/HttpContext.h"
#include "HttpSyntax.h"

#include <charconv>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {

constexpr std::size_t maxHeader = 8192;
constexpr std::size_t maxBody = 65536;

} // namespace

const HttpRequest& HttpContext::request() const {
    if (state_ != State::Complete) {
        throw std::logic_error("request is not complete");
    }
    return request_;
}

HttpContext::Result HttpContext::fail(int status,const std::string& reason,const std::string& body){
    errorStatus_ = status;
    errorReason_ = reason;
    errorBody_ = body;

    state_ = State::Error;

    return Result::Error;
}

bool HttpContext::parseRequestLine(const std::string& line) {
    const auto first = line.find(' ');
    if (first == std::string::npos) return false;
    const auto second = line.find(' ', first + 1);
    if (second == std::string::npos) return false;

    const std::string_view input(line);
    const auto method = input.substr(0, first);
    const auto target = input.substr(first + 1, second - first - 1);
    const auto version = input.substr(second + 1);
    if (!httpSyntax::isToken(method) || version != "HTTP/1.1" ||
        target.empty() || target.front() != '/') {
        return false;
    }
    for (unsigned char c : target) {
        if (c <= 0x20 || c == 0x7f || c == '#') return false;
    }

    const auto mark = target.find('?');
    request_.method_ = method;
    request_.version_ = version;
    request_.path_ = target.substr(0, mark);
    return mark == std::string_view::npos || request_.storeQuery(target.substr(mark + 1));
}

bool HttpContext::parseHeader(const std::string& line) {
    const auto colon = line.find(':');
    if (colon == std::string::npos) return false;

    const std::string_view input(line);
    const auto field = input.substr(0, colon);
    if (!httpSyntax::isToken(field)) return false;

    auto name = httpSyntax::lower(field);
    const auto value = httpSyntax::trim(input.substr(colon + 1));
    for (unsigned char c : value) {
        if ((c < 0x20 && c != '\t') || c == 0x7f) return false;
    }

    if (name == "connection") {
        std::string_view options = value;
        while (!options.empty()) {
            const auto comma = options.find(',');
            const auto token = httpSyntax::trim(options.substr(0, comma));
            if (httpSyntax::lower(token) == "close") keepAlive_ = false;
            if (comma == std::string_view::npos) break;
            options.remove_prefix(comma + 1);
        }
    }
    if (name == "transfer-encoding") return false;
    if (name == "content-length") {
        if (hasContentLength_ || value.empty() ||
            value.find_first_not_of("0123456789") != std::string_view::npos) {
            return false;
        }
        // 超出整数范围的纯数字也按正文过大处理。
        const auto result = std::from_chars(value.data(), value.data() + value.size(), contentLength_);
        if (result.ec == std::errc::result_out_of_range || contentLength_ > maxBody) {
            fail(413, "Payload Too Large", R"({"error":"body too large"})");
            return false;
        }
        hasContentLength_ = true;
    }

    request_.storeHeader(std::move(name), std::string(value));
    return true;
}

// 按行解析请求行和请求头，随后按 Content-Length 读取原始正文。
HttpContext::Result HttpContext::parse(muduo::net::Buffer* buffer){
     while (true) {
        if (state_ == State::Complete) {
            return Result::Complete;
        }

        if (state_ == State::Error) {
            return Result::Error;
        }

        if (state_ == State::Body) {
            // 正文尚未收齐时，不消费已有数据。
            if (buffer->readableBytes() < contentLength_) {
                return Result::NeedMore;
            }


            request_.body_ = buffer->retrieveAsString(contentLength_);//解析请求体
            state_ = State::Complete;//解析完成

            continue;
        }

        // 请求行和请求头按 CRLF 分行。
        const char* crlf = buffer->findCRLF();//在缓冲区找\r\n

        if (!crlf) {
            if (headerBytes_ + buffer->readableBytes() > maxHeader) {//请求头和请求行的总最大长度
                return fail(431,"Request Header Fields Too Large",R"({"error":"headers too large"})");
            }

            // 当前一行数据还没有收齐，等待更多数据。
            return Result::NeedMore;
        }

        //当前行的字节数
        const std::size_t lineBytes =static_cast<std::size_t>(crlf - buffer->peek());
        // 加上行尾的两个字节：\r\n。
        headerBytes_ += lineBytes + 2;
        if (headerBytes_ > maxHeader) {
            return fail(431,"Request Header Fields Too Large",R"({"error":"headers too large"})");
        }
        // 复制当前行
        std::string line(buffer->peek(),lineBytes);
        buffer->retrieve(lineBytes + 2);//消费当前行

        if (state_ == State::RequestLine) {
            if (!parseRequestLine(line)) {//解析请求行，将请求行的数据放到request类成员变量中
                return fail(400,"Bad Request",R"({"error":"invalid request line"})");
            }
            state_ = State::Headers;
        } else if (line.empty()) {//请求头解析结束，表示下面要解析的是请求体
            // 空行表示请求头结束。
            //没找到 Content-Length
            if (request_.method() == "POST" && !hasContentLength_) {
                return fail(411,"Length Required",R"({"error":"content length required"})");
            }
            state_ = State::Body;
        } else if (!parseHeader(line)) {//解析请求头失败
            // parseHeader 可能已记录 413 错误。
            if (state_ == State::Error) {
                return Result::Error;
            }

            return fail(400,"Bad Request",R"({"error":"invalid or unsupported header"})");
        }
    }
}
