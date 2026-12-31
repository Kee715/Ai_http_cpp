#include "auth/AuthHandler.h"

#include <boost/json.hpp>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>

namespace {

constexpr int iterations = 120000;
constexpr auto sessionLifetime = std::chrono::minutes(30);

void setSessionCookie(HttpResponse& response, const std::string& token) {
    constexpr auto seconds = std::chrono::duration_cast<std::chrono::seconds>(sessionLifetime);
    response.setCookie("auth_session=" + token + "; Path=/; HttpOnly; SameSite=Strict; Max-Age="
                       + std::to_string(seconds.count()));
}

// 读取请求中的用户名和密码放进 username 和 password 中
bool credentials(const HttpRequest& request, std::string& username, std::string& password) {
    boost::system::error_code ec;
    const auto data = boost::json::parse(request.body(), ec);
    if (ec || !data.is_object()) return false;

    const auto* u = data.as_object().if_contains("username");
    const auto* p = data.as_object().if_contains("password");
    if (!u || !p || !u->is_string() || !p->is_string()) return false;

    username.assign(u->as_string().c_str(), u->as_string().size());
    password.assign(p->as_string().c_str(), p->as_string().size());

    if (username.size() < 3 || username.size() > 32 || password.size() < 8 || password.size() > 128) {
        return false;
    }

    return std::all_of(username.begin(), username.end(), [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               (c >= '0' && c <= '9') || c == '_';
    });
}

// 使用 PBKDF2-HMAC-SHA256 计算密码摘要
void derive(const std::string& password, const std::array<unsigned char, 16>& salt,
            std::array<unsigned char, 32>& out) {
    PKCS5_PBKDF2_HMAC(
        password.data(), static_cast<int>(password.size()),
        salt.data(), static_cast<int>(salt.size()),
        iterations,
        EVP_sha256(),
        static_cast<int>(out.size()),
        out.data());
}

// 生成 64 位随机十六进制登录令牌
std::string randomToken() {
    unsigned char bytes[32];
    RAND_bytes(bytes, sizeof bytes);

    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(64);
    for (unsigned char b : bytes) {
        result += hex[b >> 4];
        result += hex[b & 15];
    }
    return result;
}

HttpResponse invalid() {
    return HttpResponse(400, "Bad Request", R"({"error":"invalid username or password format"})");
}

HttpResponse unauth() {
    return HttpResponse(401, "Unauthorized", R"({"error":"unauthorized"})");
}

}  // namespace

HttpResponse AuthHandler::registerUser(const HttpRequest& request) {
    std::string username;
    std::string password;
    if (!credentials(request, username, password)) return invalid();

    UserRecord user{};
    RAND_bytes(user.salt.data(), static_cast<int>(user.salt.size()));
    derive(password, user.salt, user.hash);

    try {
        if (!users_.create(username, user)) {
            return HttpResponse(409, "Conflict", R"({"error":"username already exists"})");
        }
    } catch (const std::exception&) {
        return HttpResponse(503, "Service Unavailable", R"({"error":"user storage unavailable"})");
    }

    return HttpResponse(201, "Created", R"({"success":true})");
}

HttpResponse AuthHandler::login(const HttpRequest& request) {
    std::string username;
    std::string password;
    if (!credentials(request, username, password)) return invalid();

    UserRecord user{};
    try {
        if (!users_.find(username, user)) return unauth();
    } catch (const std::exception&) {
        return HttpResponse(503, "Service Unavailable", R"({"error":"user storage unavailable"})");
    }

    std::array<unsigned char, 32> hash{};
    derive(password, user.salt, hash);
    if (CRYPTO_memcmp(hash.data(), user.hash.data(), hash.size()) != 0) {
        return unauth();
    }

    const auto token = randomToken();
    {
        std::lock_guard lock(sessionsMutex_);
        sessions_[token] = LoginSession{username, now_() + sessionLifetime};
    }

    HttpResponse response(200, "OK", R"({"success":true})");
    setSessionCookie(response, token);
    return response;
}
//查询当前令牌是否已过期？
AuthHandler::LoginSession* AuthHandler::activeSession(const std::string& token, Clock::time_point now) {
    const auto it = sessions_.find(token);
    if (it == sessions_.end()) return nullptr;
    if (now >= it->second.expireAt) {
        sessions_.erase(it);
        return nullptr;
    }
    return &it->second;
}
//查询当前请求的令牌是否过期？
bool AuthHandler::authenticatedUser(const HttpRequest& request, std::string& username) {
    std::lock_guard lock(sessionsMutex_);
    const auto* session = activeSession(request.cookie("auth_session"), now_());
    if (!session) return false;
    username = session->username;
    return true;
}

void AuthHandler::renewSession(const HttpRequest& request, HttpResponse& response) {
    const auto& token = request.cookie("auth_session");
    std::lock_guard lock(sessionsMutex_);
    const auto now = now_();
    // 业务处理期间用户可能已退出，不能重新创建已失效的登录会话。
    auto* session = activeSession(token, now);
    if (!session) return;
    session->expireAt = now + sessionLifetime;
    setSessionCookie(response, token);
}

std::size_t AuthHandler::removeExpiredSessions() {
    std::lock_guard lock(sessionsMutex_);
    const auto now = now_();
    return std::erase_if(sessions_, [now](const auto& entry) {
        return entry.second.expireAt <= now;
    });
}

HttpResponse AuthHandler::me(const HttpRequest& request) {
    std::string username;
    if (!authenticatedUser(request, username)) return unauth();

    boost::json::object result;
    result["username"] = username;
    return HttpResponse(200, "OK", boost::json::serialize(result));
}

HttpResponse AuthHandler::logout(const HttpRequest& request) {
    {
        std::lock_guard lock(sessionsMutex_);
        sessions_.erase(request.cookie("auth_session"));
    }

    HttpResponse response(200, "OK", R"({"success":true})");
    response.setCookie("auth_session=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0");
    return response;
}
