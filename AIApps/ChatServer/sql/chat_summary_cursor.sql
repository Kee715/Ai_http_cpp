-- 已使用 summary_covered 的数据库：先停止旧服务写入，再执行一次（MySQL 8+ 或 MariaDB 10.2+）。
ALTER TABLE chat_sessions
    ADD COLUMN summary_last_message_id BIGINT UNSIGNED NOT NULL DEFAULT 0;

-- 旧进度是每个会话的消息条数。按会话排序，查出第 N 条消息真实的全局 ID。
-- 无法匹配到完整回答时保持 0；读取时回退到原文，不跳过任何消息。
UPDATE chat_sessions AS s
JOIN (
    SELECT m.session_id, m.id, m.role,
           ROW_NUMBER() OVER (PARTITION BY m.session_id ORDER BY m.id) AS position_in_session
    FROM chat_messages AS m
    JOIN chat_sessions AS old_session ON old_session.id = m.session_id
    WHERE old_session.summary_covered > 0 AND old_session.summary IS NOT NULL
) AS ranked ON ranked.session_id = s.id AND ranked.position_in_session = s.summary_covered
SET s.summary_last_message_id = ranked.id
WHERE ranked.role = 'assistant';

ALTER TABLE chat_sessions DROP COLUMN summary_covered;
