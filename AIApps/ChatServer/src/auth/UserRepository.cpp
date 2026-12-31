#include "auth/UserRepository.h"
#include "storage/DbConnectionPool.h"

#include <cppconn/connection.h>
#include <cppconn/exception.h>
#include <cppconn/prepared_statement.h>
#include <cppconn/resultset.h>

#include <memory>
#include <stdexcept>

namespace {

template <std::size_t N>
std::string hexEncode(const std::array<unsigned char, N>& bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string output;
    output.reserve(N * 2);
    for (unsigned char b : bytes) {
        output += digits[b >> 4];
        output += digits[b & 15];
    }
    return output;
}

int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

template <std::size_t N>
void hexDecode(const std::string& text, std::array<unsigned char, N>& result) {
    if (text.size() != N * 2) {
        throw std::runtime_error("invalid stored hash");
    }
    for (std::size_t i = 0; i < N; ++i) {
        const int high = hexValue(text[2 * i]);
        const int low = hexValue(text[2 * i + 1]);
        if (high < 0 || low < 0) {
            throw std::runtime_error("invalid stored hash");
        }
        result[i] = static_cast<unsigned char>((high << 4) | low);
    }
}

}  // namespace

bool UserRepository::create(const std::string& username, const UserRecord& user) {
    auto conn = DbConnectionPool::instance().acquire();
    try {
        std::unique_ptr<sql::PreparedStatement> stmt(conn->prepareStatement("INSERT INTO users (username, salt_hex, hash_hex) VALUES (?, ?, ?)"));
        stmt->setString(1, username);
        stmt->setString(2, hexEncode(user.salt));
        stmt->setString(3, hexEncode(user.hash));
        stmt->executeUpdate();
        return true;
    } catch (const sql::SQLException& error) {
        if (error.getErrorCode() == 1062) {
            return false;
        }
        throw;
    }
}

bool UserRepository::find(const std::string& username, UserRecord& user) const {
    auto conn = DbConnectionPool::instance().acquire();
    std::unique_ptr<sql::PreparedStatement> stmt(conn->prepareStatement("SELECT salt_hex, hash_hex FROM users WHERE username = ?"));
    stmt->setString(1, username);
    std::unique_ptr<sql::ResultSet> result(stmt->executeQuery());
    if (!result->next()) {
        return false;
    }
    //解密
    hexDecode(std::string(result->getString("salt_hex")), user.salt);
    hexDecode(std::string(result->getString("hash_hex")), user.hash);
    return true;
}
