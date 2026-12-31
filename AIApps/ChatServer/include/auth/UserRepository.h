#pragma once

#include <array>
#include <string>

// 用户密码记录，保存随机盐和密码摘要。
struct UserRecord {
    std::array<unsigned char, 16> salt{};
    std::array<unsigned char, 32> hash{};
};

// 基于 MySQL 的用户存储，只负责创建和查找用户。
class UserRepository {
public:
    bool create(const std::string& username, const UserRecord& user);
    bool find(const std::string& username, UserRecord& user) const;
};
