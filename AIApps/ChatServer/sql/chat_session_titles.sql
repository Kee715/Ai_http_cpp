-- 在 AI_DB_NAME 对应的旧数据库中执行一次。服务启动时会补填有历史消息的会话名。
ALTER TABLE chat_sessions
    ADD COLUMN title VARCHAR(32) CHARACTER SET utf8mb4 NULL DEFAULT NULL;
