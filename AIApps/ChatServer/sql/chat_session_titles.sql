-- 在 AI_DB_NAME 对应的旧数据库中执行一次。空标题由后台任务在对话成功后按需填写。
ALTER TABLE chat_sessions
    ADD COLUMN title VARCHAR(32) CHARACTER SET utf8mb4 NULL DEFAULT NULL;
