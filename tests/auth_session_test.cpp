#include "auth/AuthHandler.h"
#include "http/HttpContext.h"

#include <chrono>
#include <stdexcept>
#include <string>

using namespace std::chrono_literals;

namespace {
UserRecord record;

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

HttpRequest request(const std::string& cookie = {}) {
    const std::string body = R"({"username":"alice","password":"test-password"})";
    muduo::net::Buffer input;
    input.append("POST /login HTTP/1.1\r\nCookie: " + cookie + "\r\nContent-Length: " +
                 std::to_string(body.size()) + "\r\n\r\n" + body);
    HttpContext context;
    check(context.parse(&input) == HttpContext::Result::Complete, "invalid test request");
    return context.request();
}

std::string cookieOf(const HttpResponse& response) {
    const auto data = response.serialize();
    const auto pos = data.find("auth_session=");
    if (pos == std::string::npos) return {};
    const auto end = data.find(';', pos);
    check(data.substr(end).starts_with("; Path=/; HttpOnly; SameSite=Strict; Max-Age=1800\r\n"),
          "session cookie lifetime or flags changed");
    return data.substr(pos, end - pos);
}
}

// 只替换用户存储，走真实的注册、登录和 Cookie 解析流程。
bool UserRepository::create(const std::string&, const UserRecord& user) {
    record = user;
    return true;
}
bool UserRepository::find(const std::string&, UserRecord& user) const {
    user = record;
    return true;
}

int main() {
    auto now = std::chrono::steady_clock::time_point{};
    AuthHandler auth([&] { return now; });
    check(auth.registerUser(request()).status() == 201, "registration failed");
    const auto desktop = cookieOf(auth.login(request()));
    const auto phone = cookieOf(auth.login(request()));
    check(!desktop.empty() && !phone.empty() && desktop != phone, "distinct device logins");

    now += 25min;
    check(auth.me(request(phone)).status() == 200, "passive check should succeed");
    HttpResponse reply(200, "OK", "");
    auth.renewSession(request(desktop), reply);
    check(cookieOf(reply) == desktop, "renewal must refresh the same cookie");

    now += 5min;
    check(auth.removeExpiredSessions() == 1, "only the passive session should expire");
    check(auth.removeExpiredSessions() == 0, "cleanup should be idempotent");
    check(auth.me(request(phone)).status() == 401, "polling must not renew");
    check(auth.me(request(desktop)).status() == 200, "active session should survive");

    now += 25min;
    check(auth.me(request(desktop)).status() == 401, "expiry must apply even before cleanup");
    HttpResponse late(200, "OK", "");
    auth.renewSession(request(desktop), late);
    check(cookieOf(late).empty(), "expired session must not be recreated");

    const auto login = request(cookieOf(auth.login(request())));
    check(auth.logout(login).serialize().find("Max-Age=0") != std::string::npos, "logout cookie");
    auth.renewSession(login, late);
    check(cookieOf(late).empty() && auth.me(login).status() == 401, "late reply after logout");
}
