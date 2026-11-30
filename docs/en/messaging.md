# Messages

[Index](README.md) · Previous: [Sync](sync.md) · Next: [Letter Sealing](letter-sealing.md)

This page covers the chat list, reading history, the Message struct, sending text, and everything you can do to a message. Encryption is on the [Letter Sealing](letter-sealing.md) page, and attachments on the [Media](media.md) page. Almost all of it is in [`messaging.c`](../../src/messaging.c), with the worker-side request handling in [`main.c`](../../src/main.c).

## Chat IDs

A chat is identified by a MID (see [Overview](overview.md#words-you-will-meet-everywhere)):

- a **one-to-one chat** by the *other person's* `u…` MID;
- a **group** by its `c…` MID;
- a **room** (an older kind of multi-person chat) by its `r…` MID;
- your own `u…` MID is your **Keep Memo** chat.

`talk_id()` in `messaging.c` validates the 33-character form. The worker keeps every chat ID it has seen in `w->chats` and refuses chat requests for any other ID, so the UI can't be tricked into acting on an arbitrary MID.

## The chat list

Drag the divider between the chat list and conversation to resize the sidebar. Its width is saved for the next launch. Drag either scrollbar to move through the current chat list or the messages already loaded. Use **Earlier messages** to load older pages.

`line_chats()` builds the list from **message boxes**, LINE's per-chat delivery state, not from the full chat objects.

**Request.** `getMessageBoxes` on `/S4`, with `{2: {1: cursor, 3: true (activeOnly), 4: 100 (count), 5: true (withUnreadCount), 6: 0, 7: false}, 3: 7}`. The cursor is omitted on the first page and is the last box's chat ID afterwards. If the reply's field 2 ("has more") is true it fetches the next page. A cursor that repeats is an error ("LINE did not advance the chat list").

**Each box** (reply field 1 is the list) is read as:

| Field | Meaning |
| ----- | ------- |
| 1 | Chat ID |
| 4 | Last delivered message: field 1 its time, field 2 its ID |
| 5 | The last message ID you've seen (read up to) |
| 6 | Unread count |
| 8, 10 | "Removed" and "hidden" message IDs. A chat whose last message is at or below the larger of them was cleared or hidden, and is skipped. |

**Names.** The boxes carry no names. `line_resolve_names()` fills them in:

- users with `getContactsV3` on `/RE4` (or `getContactsV2` on `/S4` on older servers), cached in `s->profiles` for the session;
- groups and rooms with `getChats` on `/S4`, `{1: {1: [ids], 2: false, 3: false}}`, reading the name from chat field 6;
- your own chat is called "Keep Memo".

**Rows returned to the UI**, sorted newest first:

```json
{"id": "c…", "name": "Family", "time": 1764000000000, "unread": 3,
 "lastId": "5125…", "lastSeenId": "5120…", "avatarKey": "/0h…", "clearThrough": 0}
```

The worker's `chat_directory()` in `main.c` also remembers the rows, for validating chat IDs, unread heads and announcements.

## The Message struct

Messages from history and from sync use the same Thrift struct. The fields the client reads and writes:

| Field | Name | Notes |
| ----- | ---- | ----- |
| 1 | from | Sender MID |
| 2 | to | Recipient MID: a user, group or room |
| 3 | toType | 0 user, 1 room, 2 group |
| 4 | id | Message ID, a decimal string. IDs increase over time. |
| 5 | createdTime | Unix milliseconds |
| 6 | deliveredTime | Unix milliseconds. Used for history paging. |
| 10 | text | Plain text, for unencrypted messages |
| 11 | location | For location messages: field 2 is the address |
| 14 | hasContent | |
| 15 | contentType | See the next table |
| 18 | contentMetadata | `map<string,string>`: metadata that travels **outside** the encryption |
| 19 | sessionId | Sent as 0 |
| 20 | chunks | `list<binary>`: the Letter Sealing envelope |
| 21 | relatedMessageId | The message this one replies to |
| 22 | messageRelationType | 3 means a reply |
| 24 | relatedMessageServiceCode | 1 for a reply in the same Talk service |
| 27 | reactions | List of reactions. Each has field 3, whose field 1 is the reaction type. |

### Content types

`contentType` (field 15) values and the names the worker gives them in rows (`kinds[]` in `history_rows()`):

| Value | Name | Value | Name |
| ----- | ---- | ----- | ---- |
| 0 | text | 12 | link |
| 1 | photo | 13 | contact |
| 2 | video | 14 | file |
| 3 | audio | 15 | location |
| 4 | html | 16 | post |
| 5 | pdf | 17 | rich (imagemap) |
| 6 | call or chat event | 18 | chat event |
| 7 | sticker | 19 | music |
| 8 | presence | 20 | payment |
| 9 | gift | 21 | externalImage |
| 10 | board | 22 | flex |
| 11 | app | | |

Anything else is shown as "other".

Call records show the type, result, and duration LINE sent. `DURATION` is in milliseconds. Group call starts, endings, and invitations appear as centered notices. Other chat notices use `LOC_KEY` to choose the action and `LOC_ARGS` for names or titles. Unknown notices show the text sent by LINE when available.

### Metadata keys you'll meet

| Key | Used for |
| --- | -------- |
| `e2eeVersion` | `"1"` or `"2"`: the Letter Sealing version. Missing or empty means 2. |
| `contentType` | The content type again, as a string (`"0"` for text) |
| `e2eeMark` | `"2"` on messages this client seals |
| `MENTION` | Mentions, see below |
| `STICON_OWNERSHIP` | The LINE emoji packs used, see below |
| `REPLACE` | LINE emoji in *unencrypted* text |
| `SID`, `OID`, `FILE_SIZE`, `FILE_NAME`, `DURATION`, `MEDIA_CONTENT_INFO` | Attachments, see [Media](media.md) |
| `STKID`, `STKPKGID`, `STKVER`, `STKTXT`, `STKOPT` | Stickers |
| `FLEX_JSON`, `ALT_TEXT` | Flex Messages |
| `DOWNLOAD_URL`, `MARKUP_JSON`, `ALT_TEXT` (or their `RICH_…` aliases) | Rich messages |
| `DOWNLOAD_URL`, `PREVIEW_URL` on an image message | An official account's picture and its smaller copy, see [Media](media.md#downloading) |
| `displayName` | Contact cards |

## Reading history

### The latest page

`line_history_with_summary()` calls `getRecentMessagesV2` on `/S4` with `{2: chat, 3: 50}`. If LINE returns an empty page while the chat list says the chat has a latest message, it retries from that message's position with the older-page call. Some servers answer the recent call empty after a gap.

### Older pages

`line_history_older_since()` calls `getPreviousMessagesV2WithRequest` with `{2: {1: chat, 2: {1: deliveredTime, 2: message ID}, 3: 50}, 3: 7}`. The boundary is the oldest message on the current page (`line_history_cursor()` picks the smallest `deliveredTime`, then the smallest ID). Paging stops at the chat's "cleared through" ID, so history you cleared on the phone stays cleared.

### From Message to row

`history_rows()` turns raw Messages into rows the UI can draw:

```json
{"id": "5125…", "from": "Alice", "senderId": "u…", "own": false, "time": 1764000000000,
 "type": "text", "text": "hello", "emojis": [...], "replyTo": "5120…",
 "reactions": {"love": 2}, "avatarKey": "/0h…"}
```

On the way:

- **Text** (type 0): sealed text is opened with `line_open_payload()`. If this device lacks the key generation, the text becomes "[Letter Sealing key missing on this device]". Other failures become "[Unable to decrypt this message]". Both rows get `"unreadable": true`. LINE emoji ranges come from the payload's `REPLACE.sticon.resources` (or the metadata, for unencrypted text).
- **Flex** (22): `add_flex()` validates `FLEX_JSON` (at most 64 KiB) and puts it in the row. The text becomes the alternative text.
- **Rich** (17): `line_rich_parse()` ([`rich_message.c`](../../src/rich_message.c)) builds a compact layout. See [Media](media.md#rich-messages).
- **Video** (2): `DURATION` becomes `durationMs`.
- **Files and videos**: `FILE_NAME` becomes `filename` when `line_received_filename()` accepts it: valid UTF-8 of at most 255 bytes, no slash, backslash, control character or bidirectional override, and no leading dot, so a sender can't disguise an extension or suggest a hidden file such as `.bash_profile`. Other names are shown and saved as `attachment`.
- **Location** (15), **contact** (13): the address or display name becomes the text.
- **Reactions**: counted by type.
- **Names**: senders are resolved through the profile cache, and your own messages say "You".

Rows are sorted by time, then ID. The raw Messages are also kept, keyed by ID, in `w->messages`. The worker needs them later to reply, react, forward, download attachments or build sticker URLs, and it never trusts the UI to send a message back.

### The history cache

The worker keeps recently opened chats' pages in an LRU cache (`history_cache` in `struct line_worker`). Reopening a chat answers from memory at once and then **revalidates** with LINE right after (`revalidate_history()`), emitting a `history` event if anything changed. A new message in a chat marks its cache entry stale, or drops it if the chat isn't open.

Avernella also keeps a bounded history of messages it has loaded for each account, including OpenChat. This encrypted cache lets you read previously opened chats when you start Avernella offline with a saved session. Reopening the cache after quitting requires the original unlocked [desktop keyring](sign-in.md#the-session-file). Avernella refreshes the chat list and history when the connection returns. Fetching uncached attachments requires a connection.

## Sending text

`send` with `{chat, text, replyTo?, emojis?, mentions?}` reaches `line_send_decorated()`:

1. **Validate.** The text must be non-empty UTF-8 of at most 20,000 bytes. `replyTo` must be a message in the open chat.
2. **Build the payload.** `{"text": "…"}`, plus, when there are LINE emoji, `{"REPLACE": {"sticon": {"resources": [...]}}}`.
3. **Seal it** with `line_seal_payload()` (content type 0). See [Letter Sealing](letter-sealing.md).
4. **Build the metadata**: `e2eeVersion: "2"`, `contentType: "0"`, `e2eeMark: "2"`, plus `MENTION` and `STICON_OWNERSHIP` when used.
5. **Send** with `line_send_sealed()`: `sendMessage` on `/S4` with

   ```
   {1: reqSeq,
    2: {2: chat, 5: 0, 6: 0, 14: false, 15: contentType, 18: metadata,
        19: 0, 20: chunks,
        21: replyTo, 22: 3, 24: 1 (replies only)}}
   ```

6. **Read the reply.** LINE returns the new message ID in field 4 and its time in field 5. The ID confirms the send. A timeout, broken connection or missing ID can leave the outcome uncertain.

### Offline sending and delivery recovery

You can queue one text message per direct or group chat while offline, including in Keep Memo. The desktop keyring protects the queue across restarts. OpenChat sends and attachments require a connection.

Before sending, Avernella records a SHA-256 fingerprint of the encrypted Letter Sealing chunks. If the reply goes missing, Avernella compares that fingerprint with your own messages from chat history and sync. The random salt and nonce distinguish two sends with identical text. When Avernella finds the exact message, it clears the pending entry and shows the message once.

Avernella can retry on reconnect when it knows the earlier request never went out. If the request may have reached LINE, the message stays pending for **Check delivery** or **Stop tracking**. **Check delivery** looks for the original message again. **Stop tracking** removes the local pending entry.

### LINE emoji in text

The UI converts each emoji in the draft into a range. Positions are counted in **UTF-16 code units**, as LINE's apps count them (`utf16_units()` in `ui.c`). In the sealed payload each resource is:

```json
{"S": 0, "E": 2, "productId": "670e0cce840a8236ddd4ee4c", "sticonId": "001",
 "version": 1, "resourceType": "STATIC"}
```

`S` and `E` are the start and end offsets, and the text at that range is the emoji's alternative label, so clients without the picture still show something sensible. `STICON_OWNERSHIP` in the plain metadata lists the product IDs used. `emoji_ranges()` validates every range against the text before sending and after receiving.

### Mentions

In groups, `mentions` is a list of `{id, start, length}` in UTF-16 units, each pointing at an `@Name` in the text. `mention_metadata()` checks each one (at most 20, each a `u…` MID, each starting with `@`) and produces:

```json
{"MENTIONEES": [{"S": "0", "E": "6", "M": "u…"}]}
```

It is stored as the `MENTION` metadata value. **Note:** metadata isn't encrypted, so LINE's servers can see who was mentioned and where, as with LINE's own apps. Typing `@` in a group or OpenChat queries `mentionCandidates` (`line_group_members()` or `line_square_search_mentionables()`) to show an inline autocomplete popup above the composer.

### Contact cards, location cards and audio playback

- **Contact cards** (`contentType = 13`) expose `contactMid` and `contactName` from `contentMetadata` and render as clickable cards that open the person's profile card (`ui_profile_open()`).
- **Location cards** (`contentType = 15`) expose `location: {title, address, lat, lon, phone}` from Thrift field `11` and open coordinates on OpenStreetMap via `SDL_OpenURL()`.
- **Voice messages and sound stickers** play in-app via `ffplay` over sealed memory-file leases (`openAudio` and `stickerSound`, fetching `stickershop/v1/sticker/<id>/android/sticker_sound.m4a` and verifying ISO BMFF `ftyp` headers). Playback accepts local audio formats and uses the MOV demuxer with external track loading disabled for sticker sounds.

## Reactions and unsend

`line_message_action()`:

- **React:** `react` on `/S4` with `{1: {1: reqSeq, 2: message ID (i64), 3: {1: type}}}`. Types (PredefinedReactionType): 2 nice, 3 love, 4 fun, 5 amazing, 6 sad, 7 omg. The UI labels them Like, Love, Laugh, Amazing, Sad and Surprised.
- **Remove your reaction:** `cancelReaction` on `/S4` with `{1: {1: reqSeq, 2: message ID (i64)}}`. The enum has no "none" value, so the UI's **Remove reaction** (`react` with `"reaction": "none"`) goes here. OpenChat reactions use SquareService's own enum, where 1 is UNDO.
- **Unsend:** `unsendMessage` with `{1: reqSeq, 2: message ID}`. The worker allows it only for your own messages.

When LINE confirms an unsend or sends operation 64 or 65, Avernella replaces the matching message, including a sticker, with a centered **Message unsent** label. The app discards the content from its cached history and keeps a bounded local record of the chat, message ID, and original send time when known. That record belongs to the signed-in account and keeps a delayed history response from restoring the original content.

## Mute, hide and delete a chat

Right-click a person or group chat for these. All three act on LINE, so every signed-in device follows. Evidence: [analysis/linejs-gap.md](../../analysis/linejs-gap.md).

| Worker method | RPC on `/S4` | Arguments |
| --- | --- | --- |
| `chatMute` (person) | `updateNotificationSetting` | `{1: {1: reqSeq, 2: user MID, 3: mute}}` |
| `chatMute` (group) | `updateChat` | `{1: {1: reqSeq, 2: {2: chat MID, 4: notificationDisabled}, 3: 8}}` (8 = ChatAttribute NOTIFICATION_SETTING) |
| `chatHide` | `setChatHiddenStatus` | `{1: {1: reqSeq, 2: chat MID, 3: last message ID (i64), 4: true}}` |
| `chatRemove` | `sendChatRemoved` | `{1: seq, 2: chat MID, 3: last message ID (string), 4: 0}` (flat arguments; session ID always 0) |

`chat_setting()` in `main.c` checks that the chat is in the worker's list, is not an OpenChat, and, for hide and delete, that `last` is the newest message ID the worker itself saw for that chat. A stale UI gets "Refresh the chat list, then try again." Each call takes a fresh `reserve_sequence()`. The message box then reports `hiddenAtMessageId` (field 10) or `lastRemovedMessageId` (field 8), and `line_chats()` already leaves a chat out while its newest message is at or below the larger of the two. A hidden chat comes back with its history when a newer message arrives; a deleted chat comes back empty, because history up to that ID is cleared (`clearThrough`). OpenChat rooms mute through SquareService instead ([social](social.md#openchat-actions-added-from-line-2619)); hide and delete are for person and group chats only.

## Postback buttons

A bot's Flex button can carry a `postback` action (`data`, and optionally `text`, `displayText`, `inputOption`, `fillInText`). `ui_flex.c` marks such a button with an internal `postback:<data>` target that is never opened. A click sends `postback` with only the chat, the message ID and the data, at most one at a time. `line_send_postback()` finds the action again in the stored message's `FLEX_JSON` by its data, so the UI cannot make up a URL, and refuses messages from yourself or with no such action. It builds `linepostback://postback?_data=…&_text=…&_displayText=…&_io=…&_fi=…` with the parameters present, escaped as Android's `Uri.encode()` does, and calls `sendPostback` on `/S4` with `{2: {1: message ID (string), 2: url, 3: chat MID, 4: sender MID}}`. The call carries no request sequence. A `datetimepicker` action (`data`, `mode` date/time/datetime, optional `initial`, `min`, `max`) is a `datetime:<data>` target: the click opens a small prompt with the initial value or now, in the shape the app's `aw1.b` uses (`yyyy-MM-dd`, `HH:mm`, `yyyy-MM-dd'T'HH:mm`). `postback` then carries the `value`, and the worker checks it against the action's mode, shape and range before sending `linepostback://postback/datetimepicker?_data=…&_mode=<mode>&_<mode>=<value>`, as `zv1.o` builds it.

## Read receipts

`line_mark_read()` calls `sendChatChecked` on `/S4` with `{1: reqSeq, 2: chat, 3: last message ID}`, omitting the optional session ID as the desktop app does. It refuses your own Keep Memo chat. The UI decides when to send it (see [UI: read receipts](ui.md#read-receipts)), and the worker keeps receipt targets monotonic (`read_acks`, `unread_heads`), so a late acknowledgement never moves a receipt backwards.

`markRead` accepts a message from the latest page when `line_read_point()` in `messaging.c` allows it: the chat's head from `unread_heads`, or, when the page was fetched from LINE with that head already known (`history_head`) and does not contain it, the newest message on the page. LINE treats the receipt as "read up to this message", so a head that was unsent or removed no longer blocks it. `tests/messaging.c` covers this.

## Forwarding

`forwardMessage` takes a message ID from the open chat and a destination chat. `forward_message()` in `main.c` supports text, attachments, stickers, locations and contact cards across both standard Talk chats and OpenChats:

- **Text** is re-sent with `line_forward_text()` (or `line_square_send_text()`): opened and sealed again for the new chat, with LINE emoji preserved.
- **Attachments** are downloaded, decrypted, and re-uploaded with a fresh key for the destination (`line_forward_attachment()` in `media.c`). A key is never shared between chats.
- **Stickers, locations and contacts** are forwarded with `line_forward_sticker()`, `line_forward_location()`, and `line_forward_contact()` (and their `line_square_forward_*()` counterparts), preserving sticker metadata (`STKID`/`STKPKGID`/`STKVER`/`STKOPT`/`STKHASH`), location coordinates (`11:obj` with IEEE 754 `double` fields), or contact MID/display name.

## Announcements

Announcements are pinned notes at the top of a chat. They live on LINE's servers **outside Letter Sealing**, so the UI warns before creating one.

| Action | RPC on `/S4` | Arguments |
| ------ | ------------ | --------- |
| List | `getChatRoomAnnouncements` | `{2: chat}`. Each entry: 1 ID, 3 contents (field 2 text), 4 creator, 6 permission (0 anyone may remove, 1 only the creator). |
| Create | `createChatRoomAnnouncement` | `{1: reqSeq, 2: chat, 3: 0, 4: {1: 5, 2: text, 3: "line://nv/chatMsg?chatId=<chat>&messageId=<id>"}}` |
| Remove | `removeChatRoomAnnouncement` | `{1: reqSeq, 2: chat, 3: announcement ID (i64)}` |

OpenChat uses `getSquareChatAnnouncements`, `createSquareChatAnnouncement` and `deleteSquareChatAnnouncement` on SquareService. The client reads the original message ID from the text announcement, or from a chat-scoped LINE message link for a regular chat. Talk operation 30 and Square event 37 refresh the banner for the open conversation.

## Searching

There is no server-side search API for personal chats, so search runs over pages the worker fetches:

- **In one chat** (`findMessages`, `find_messages()` in `main.c`): searches the open chat's pages, newest first, case-insensitively (`search_text()`), and can continue into older pages, remembering the boundary between calls.
- **Across chats** (`findAllMessages`, `find_all_messages()`): takes the latest 50 messages of up to six chats per call, within a 350 ms budget, and continues from where it stopped on the next call. A chat whose latest page is in the history cache and not stale is searched from memory, without asking LINE again.

## Things to keep in mind

- **Always reserve a sequence before a mutating RPC.** See [Signing in](sign-in.md#the-request-sequence).
- **Never trust the UI's copy of a message.** Look the raw Message up in `w->messages` by ID.
- **Metadata is public; chunks are private.** Anything confidential goes in the sealed payload, not in `contentMetadata`.
- **Offsets for emoji and mentions are UTF-16 units**, not bytes or characters.
