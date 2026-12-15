-- 在 AI_DB_NAME 对应的数据库中执行。
CREATE TABLE IF NOT EXISTS user_model_configs (
    username VARCHAR(32) CHARACTER SET utf8mb4 COLLATE utf8mb4_bin PRIMARY KEY,
    config_json JSON NULL,
    FOREIGN KEY (username) REFERENCES users(username) ON DELETE CASCADE
) ENGINE=InnoDB;
