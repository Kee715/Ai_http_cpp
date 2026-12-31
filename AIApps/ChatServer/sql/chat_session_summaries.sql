-- 仅用于尚未添加摘要字段的会话表。已有 summary_covered 的库改用 chat_summary_cursor.sql。
ALTER TABLE chat_sessions
    ADD COLUMN summary TEXT CHARACTER SET utf8mb4 NULL,
    ADD COLUMN summary_last_message_id BIGINT UNSIGNED NOT NULL DEFAULT 0;
