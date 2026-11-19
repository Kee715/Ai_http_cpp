-- 为 RabbitMQ 异步聊天历史增加可恢复的事务发件箱。
-- 在 AI_DB_NAME 对应的数据库中执行；不会修改既有的聊天表。
CREATE TABLE IF NOT EXISTS chat_history_outbox (
    id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,
    event_id CHAR(32) CHARACTER SET ascii COLLATE ascii_bin NOT NULL UNIQUE,
    username VARCHAR(32) CHARACTER SET utf8mb4 COLLATE utf8mb4_bin NOT NULL,
    session_id VARCHAR(20) CHARACTER SET ascii COLLATE ascii_bin NOT NULL,
    snapshot MEDIUMTEXT CHARACTER SET utf8mb4 NULL,
    processed TINYINT NOT NULL DEFAULT 0,
    created_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP,
    INDEX pending_events (processed, id),
    INDEX pending_session (session_id, processed, id)
) ENGINE=InnoDB;
