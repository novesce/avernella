# Marking a chat read

Evidence from LINE for Android 26.19.0 (jadx output). No personal data is included.

## The receipt is "read up to"

- `LegacyTalkServiceClientImpl.L0(int reqSeq, String chat, String messageId)` sends `sendChatChecked` with `{1: reqSeq, 2: chat, 3: messageId}` and field 4 (`sessionId`) left at 0.
- The operation processor `jp.naver.line.android.talkop.processor.impl.SEND_CHAT_CHECKED` (`kk8/n3`) handles operation 40, which LINE sends when another of your devices marks a chat read. It takes param 1 as the chat and param 2 as the message ID. It records the pair in a read-state store, then calls a method on the local chat store that marks the chat read through that message ID (`yl3.e.N1(messageId, chat)`). Nothing requires the ID to be the chat's newest message.

## What this means for Avernella

A badge must not depend on the chat's newest delivered message, the `MessageBox` field 4 head, being visible in the history. When the newest page LINE returns ends before that head (the head was unsent or removed on the server), Avernella marks the chat read up to the newest message it can show. `line_read_point()` in `messaging.c` and `ui_read_reaches()` in `ui_private.h` implement this. Both require the page to have been fetched from LINE while that head was already known, so a message that has just arrived is never marked read before it loads.

Operation 40 from another device still reaches Avernella only as a generic change that reloads the chat list. LINE's reloaded unread count clears the badge.
