# What LINEJS does that Avernella does not

LINEJS (MIT, [licence](linejs-LICENSE), read at v3.6.12 in `packages/linejs/base/service/*` and `packages/linejs/client/features/*`) was used only as a list of what exists. Every method name, field ID and struct below was read from LINE for Android 26.19.0: the `base.apk` inside `LINE_26.19.0.xapk`, decompiled with jadx 1.5 (`--no-res`). No code or field tables were copied from LINEJS. Where the app disagrees with LINEJS, the app wins; methods LINEJS lists that the app no longer contains are marked *absent*.

The ban-safety rule used for sorting: a feature is built only if it is one user-triggered action that LINE's own clients perform, on a service Avernella already talks to, at a person's pace. Anything that loops, automates, imitates another client type, or calls an endpoint a desktop client has no reason to call is not built.

## How the evidence was gathered

Thrift structs in the app are generated classes whose static fields are `new vs8.d("<name>", (byte) <type>, <id>)` (TField) and whose `toString()` starts with the struct name. Service calls are `vhVar.c("<method>", args)` / `vhVar.b("<method>", result)` on a `jm8.vh` (TalkService client) or the matching client of another service. A small indexer over the jadx tree maps struct names to classes and fields. Types below: `i32`, `i64`, `str`, `bool`, `struct`, `list`, `map`.

## Group 1 — fits the rules (built, or next to build)

| Feature | LINEJS name | App evidence | Status |
| --- | --- | --- | --- |
| Mute a chat on the server (all devices) | `updateChat` / `setNotificationsEnabled` | See [Mute](#mute-a-chat-on-the-server) | Built |
| Hide a chat from the list | `setChatHiddenStatus` | `jm8.jo` / `jm8.xg` | Built |
| Delete a chat (clear history up to a message) | `sendChatRemoved` | `jm8.co` | Built |
| Remove your reaction | `cancelReaction` | `jm8.ei` / `jm8.s4` | Built |
| Postback buttons in bot Flex and rich messages | `sendPostback` | `jm8.ho` / `jm8.sg`, `zv1.n`, `zv1.p`, `gh2.b` | Built |
| Your birthday on your profile | `getExtendedProfile`, `updateExtendedProfileAttribute` | `jm8.hk`, `jm8.hp`, `jm8.o9`, `jm8.q9` | Built |
| Friends' birthdays | `getContactCalendarEvents` | RelationService `p97.f5` / `p97.p2` / `p97.q2`, `jm8.j7`, `jm8.g7`; caller `pm3.n0` (`RelationServiceClient.getContactCalendarEvents`) from `ContactDataManager.syncSpecifiedContacts` | Built (one friend per opened card) |
| OpenChat reply threads | `getSquareThreadMid`, `getSquareThread`, `joinSquareThread`, `leaveSquareThread`, `sendSquareThreadMessage`, `markThreadsAsRead`, `fetchSquareChatEvents` with threadMid | `SquareMessage` 6 `threadInfo` (`SquareMessageThreadInfo`: 1 chatThreadMid, 2 threadRoot); `GetSquareThreadMidRequest` (1 chatMid, 2 messageId); `GetSquareThreadRequest` (1 threadMid, 2 includeRootMessage) → 1 `SquareThread` (1 threadMid, 2 chatMid, 3 squareMid, 4 messageId, 5 state ALIVE 1 / DELETED 2, 6 expiresAt, 7 readOnlyAt, 8 revision), 2 `SquareThreadMember` (5 membershipState JOINED 1 / LEFT 2), 3 root `SquareMessage`; `FetchSquareChatEventsRequest` 9 threadMid; `SendSquareThreadMessageRequest` (1 reqSeq, 2 chatMid, 3 threadMid, 4 SquareMessage with fromType SQUARE 3); `Join/LeaveSquareThreadRequest` (1 chatMid, 2 threadMid); `MarkThreadsAsReadRequest` (1 chatMid). Callers: `com.linecorp.line.square.remotedata.client.square.SquareRemoteDataSourceImpl` | Built (text replies) |
| OpenChat room notifications | `updateSquareChatMember` | `UpdateSquareChatMemberRequest` (2 updatedAttrs, 3 chatMember), `SquareChatMember` (1 member, 2 room, 3 revision, 4 state, 5 notificationForMessage, 6 notificationForNewMember), `SquareChatMemberAttribute` NOTIFICATION_MESSAGE 6; built by `df6.b.p()` | Built |
| OpenChat admin: delete OpenChat or room | `deleteSquare`, `deleteSquareChat` | `DeleteSquareRequest` (2 mid, 3 revision), `DeleteSquareChatRequest` (2 squareChatMid, 3 revision); revisions from `Square` 10 and `SquareChat` 6; `SquareChatType` SQUARE_DEFAULT 4 | Built |
| OpenChat permissions and hiding a member's posts | `updateSquareAuthority`, `hideSquareMemberContents`, `unhideSquareMemberContents` | `UpdateSquareAuthorityRequest` (2 updateAttributes, 3 authority), `SquareAuthority` (1 squareMid, 2–10 and 12–15 role per permission, 11 revision), `SquareAuthorityAttribute` 1–13; the app's screen `SquareManageAuthoritySettingsFragment` offers only CREATE_OPEN_SQUARE_CHAT, UPDATE_MAX_CHAT_MEMBER_COUNT, SEND_ALL_MENTION, REMOVE_SQUARE_MEMBER (co-admin or admin) and CREATE_POST (any role) via `ti6.h$a` (ALL = MEMBER, CO_ADMIN, ADMIN; EXCLUDE_MEMBER = CO_ADMIN, ADMIN); `Hide/UnhideSquareMemberContentsRequest` (1 squareMemberMid); state in `GetSquareMemberResponse` 4 `contentsAttribute` (`ContentsAttribute` NONE 1, CONTENTS_HIDDEN 2) | Built |
| Invite friends into an OpenChat room | `inviteIntoSquareChat` | `InviteIntoSquareChatRequest` (1 inviteeMids, 2 squareChatMid) | Built |
| Report an OpenChat, room, member or message | `reportSquare`, `reportSquareChat`, `reportSquareMember`, `reportSquareMessage` | `ReportSquareRequest` (2 squareMid, 3 type, 4 otherReason), `ReportSquareChatRequest` (2, 3 room, 5 type, 6), `ReportSquareMemberRequest` (2 member, 3 type, 4, 5 room, 6 thread), `ReportSquareMessageRequest` (2, 3, 4 messageId, 5 type, 6, 7 thread); `ReportType` 1–7 | Built |
| Report a user or chat | `reportAbuseEx` | `jm8.mn` / `jm8.ag` / `jm8.c` (union: 1 message, 2 lineMeeting), `AbuseReport` `jm8.b` (1 reportSource `jm8.cg`, 2 applicationType `jm8.f0`, 3 spammerReasons `jm8.gh`, 4 abuseMessages `jm8.a`, 5 metadata) | Not built: `com.linecorp.line.abusereport.impl.k0.c()` fills metadata from pluggable providers (`impl.a`) whose output jadx (even `-m simple`) does not show, and attaches the reported messages' text. A hand-built report could not match the app's, so it is left out. |
| Photos in group notes, sharing a note to a chat | `uploadNoteMedia`, `sharePost` | Partial (more in [Note photos](#note-photos-still-unbuilt)): note media go to OBS service `privnote`, namespace `post` (`az3.b.c`, `az3.c.b`; `h51.x$a.NOTE`; the old `myhome`/`h` is `NOTE_DEPRECATED`), comment images to namespace `cmt` (`az3.c.a`). `dy3.b1` and `sx3.p0` build a `NoteOBSUploadRequest`; `gz3.b` adds `X-Line-ChannelToken` (and `X-Line-Access`); the post's media item JSON is `objectId`, `serviceName`, `obsNamespace`, `type` (`PHOTO`/`ANIGIF`), `width`, `height` (`gm6.f.b()`). The upload URL and `x-obs-params` come from the generic uploader behind `fz3.g` and are not traced yet. | Not built yet |
| Free sticker packs (from a sticker link) | `getProductV2`, `placePurchaseOrderForFreeProduct` | `/TSHOP4` via `jp.naver.line.android.thrift.client.impl.e2` (`k()`); `GetProductRequest` (`im8.w0`: 1 productType `im8.b3` STICKER 1, 2 productId), `ProductDetail` (`im8.s2`: 11 name, 12 author, 31 owned, 51 onSale, 54 availableForMyself, 62 price), `PurchaseOrder` (`im8.p3`: 1 shopId, 2 productId, 5 recipientMid, 11 price `im8.p2` {1 currency, 2 amount, 3 priceString}, 12 enablePointAutoExchange, 21 locale `im8.l2` {1 language, 2 country}, 31 presentAttributes) built by `x06.f.i()` with price {"NLC", "0", "0"} and locale from `util.r0.a()` and the profile region (`x97.a.b()`) | Built |
| Official account details | `getBuddyDetail` | `/BUDDY4` (`jp.naver.line.android.buddy.b`, `ua0.a`), `getBuddyDetail_args` (`jm8.v2`: 4 buddyMid), `BuddyDetail` (`jm8.c2`: 1 mid, 2 memberCount, 12 channelProviderName, 26 searchId, …) | Built (on card open) |

## Group 2 — conflicts with the rules (not built)

| LINEJS capability | Why not |
| --- | --- |
| Bot framework: event loop that auto-replies, `notifyChatAdEntry`, `notifyOATalkroomEvents`, `getSquareBot` | Automation and bot APIs; no ordinary desktop user sends these. |
| Bulk friend and contact work: `bulkFollow`, `syncContacts`, `findContactsByPhone`, loops over `addFriendBy*` | Bulk search and add. `bulkFollow` and `findContactsByPhone` are *absent* from 26.19. |
| History crawlers: `messageFetcher`, loops over `getPreviousMessagesV2WithRequest` and `fetchSquareChatEvents` | Bulk history fetch. Avernella pages history only when the user scrolls. |
| `sendCompactMessage`, `sendCompactE2EEMessage`, `sendCompactPlainMessage` | Android-only compact path; *absent* from 26.19's dex. DESKTOPWIN uses `sendMessage`. |
| Choosing another device type (ANDROID, IOSIPAD, CHROMEOS…) | Avernella must look like one `DESKTOPWIN` client. |
| `acquireEncryptedAccessToken`, exporting tokens | Secrets stay in the worker. |
| Coin purchases, paid sticker orders, paid calls, photobooth tickets (`reserveCoinPurchase`, `placePurchaseOrderWithLineCoin`, `acquirePaidCallRoute`, `usePhotoboothTicket`) | Financial actions; out of scope ([desktop-features.md](desktop-features.md)). |
| VOOM following (`follow`, `unfollow`, `getFollowers`, `getFollowings`, follow blacklist) and the VOOM feed | VOOM is out of scope; `follow`/`getFollowers` are not TalkService methods in 26.19. |
| `blockRecommendation`, `unblockRecommendation`, `getRecommendationIds` | *Absent* from 26.19. |

## Group 3 — the desktop endpoints may not offer these (not built)

| LINEJS capability | App evidence | Reason |
| --- | --- | --- |
| Group call links (`createGroupCallUrl`, `getGroupCallUrls`, `updateGroupCallUrl`, `deleteGroupCallUrl`, `getGroupCallUrlInfo`, `joinChatByCallUrl`), `inviteIntoGroupCall`, `kickoutFromGroupCall` | `CallServiceClientImpl` | Mobile call-link flow; Avernella's group calls are still experimental. |
| LiveTalk (OpenChat voice rooms) | `acquireLiveTalk` and friends | Needs a separate media stack. |
| Multi-profile (`createMultiProfile` …) | present | Mobile profile management. |
| LINE ID registration (`isUseridAvailable`, `registerUserid`) | `jm8.fm`, `jm8.bn` | One-time and permanent; the desktop app sends you to the phone. |
| Email/password change, account registration and migration, device attestation, E2EE key backup, safety check | various | Primary-device flows. |
| Legacy rooms (`createRoomV2`, `inviteIntoRoom`, `leaveRoom`) | present | LINE merged rooms into groups; Avernella already creates groups. |
| Chat room BGM, chat effects, premium font, premium status, sticker collections, themes, birthday board | present | Mobile presentation features or premium-only. |
| `bulkGetSetting`/`bulkSetSetting` | present | The talk-level `getSettings` Avernella uses covers the desktop settings. |
| `getApprovedChannels` / revoke | present (no revoke method) | Without revoke there is nothing to act on. |

## Evidence for the built features

### Mute a chat on the server

The chat menu's mute action goes through `yl3.f` (chat settings view model). It picks the call by chat type:

- **One-to-one (`u…`)**: `com.linecorp.line.mainchatdata.contact.c.K()` → `pm3.m` / `pm3.f` (`ContactTalkServiceClient.updateNotificationSetting`). Args `jm8.jp`: 1 `request` = `UpdateNotificationSettingRequest` (`jm8.gq`): 1 `reqSeq` i32, 2 `userMid` str, 3 `mute` bool. Result `jm8.kp`: 0 success (`jm8.hq`, empty), 1 TalkException.
- **Group (`c…`)**: `xm3.g1` builds a `Chat` (`jm8.i6`) with 2 `chatMid` and 4 `notificationDisabled` = !enabled, and calls `updateChat` (`jm8.fp`): 1 `request` = `UpdateChatRequest` (`jm8.zp`): 1 `reqSeq`, 2 `chat`, 3 `updatedAttribute` i32. `jm8.j6` (ChatAttribute): NAME 1, PICTURE_STATUS 2, PREVENTED_JOIN_BY_TICKET 4, NOTIFICATION_SETTING 8, INVITATION_TICKET 16, FAVORITE_TIMESTAMP 32.
- **Legacy room (`r…`)**: `un3.b` → `setNotificationsEnabled` (`jm8.lo`) with type ROOM (`jm8.kd`: USER 0, ROOM 1, GROUP 2, SQUARE 3…). Avernella has no rooms, so this arm is not used.

### Hide a chat

`TalkServiceClientImpl.m()` → `setChatHiddenStatus` (`jm8.jo`): 1 `setChatHiddenStatusRequest` = `jm8.xg`: 1 `reqSeq` i32, 2 `chatMid` str, 3 `lastMessageId` i64, 4 `hidden` bool. Result `jm8.ko`: 1 TalkException only.

### Delete a chat

`LegacyTalkServiceClientImpl` (`f3.a.recv_sendChatRemoved`) → `sendChatRemoved` (`jm8.co`): 1 `seq` i32, 2 `chatMid` str, 3 `lastMessageId` str, 4 `sessionId` byte. Result `jm8.eo`: 1 TalkException only. The arguments are flat, not a request struct.

### Remove your reaction

`TalkServiceClientImpl.x0()` → `cancelReaction` (`jm8.ei`): 1 `cancelReactionRequest` = `jm8.s4`: 1 `reqSeq` i32, 2 `messageId` i64. Result `jm8.fi`: 1 TalkException only.

### Postback buttons

Date/time pickers (built): `gh2.b$a` builds `linepostback://postback/datetimepicker?_data&_mode&_initial&_max&_min` for the dialog; after a choice `zv1.o` sends `linepostback://postback/datetimepicker?_data=…&_mode=<mode>&<key>=<value>`. The mode enum `aw1.b` has DATE (`yyyy-MM-dd`), TIME (`HH:mm`) and DATETIME (`yyyy-MM-dd'T'HH:mm`); jadx drops the keys, but the `const-string`s of `aw1.b$b`, `aw1.b$d` and `aw1.b$c` `<init>` in `classes6.dex` are `_date`, `_time` and `_datetime`.

`gh2.b` turns a bot message's postback action into a `linepostback://postback` URI with query parameters `_data` (the action's data), and when present `_text`, `_displayText`, `_io` (input option) and `_fi` (fill-in text). A date/time picker action uses the path `/datetimepicker` with `_data`, `_mode`, `_initial`, `_max`, `_min` (not built: it needs a picker). `zv1.n` (`PostbackUrlHandler`) accepts only scheme `linepostback`, host `postback` and an empty path, and `zv1.p` (`sendPostbackEvent`) calls `LegacyTalkServiceClientImpl.f(url, chatMid, originMid, messageId)` → `sendPostback` (`jm8.ho`): 2 `request` = `SendPostbackRequest` (`jm8.sg`): 1 `messageId` str (the message's numeric ID as text), 2 `url` str, 3 `chatMID` str, 4 `originMID` str (the bot that sent the message). Result `jm8.io`: 1 TalkException only. The call carries no `reqSeq`.

### Your birthday

`getExtendedProfile` (`jm8.hk`): 1 `syncReason` i32 (`jm8.nh`, USER_INITIATED = 8). Result `jm8.ik`: 0 `ExtendedProfile` (`jm8.o9`): 1 `birthday` = `ExtendedProfileBirthday` (`jm8.q9`): 1 `year` str, 2 `yearPrivacyLevelType` i32, 3 `yearEnabled` bool, 5 `day` str, 6 `dayPrivacyLevelType` i32, 7 `dayEnabled` bool. `jm8.te` (PrivacyLevelType): PUBLIC 0, PRIVATE 1. `updateExtendedProfileAttribute` (`jm8.hp`, `LegacyTalkServiceClientImpl.g0()`): 1 `reqSeq` i32, 2 `attr` i32 (`jm8.p9`: BIRTHDAY 0), 3 `extendedProfile`. Result `jm8.ip`: 1 TalkException only. The app's birthday editor (`qh8.b.b()`) sends only `year` (the year as decimal digits, or unset for none), `yearPrivacyLevelType`, `day` (`String.format("%02d%02d", month, day)`, or unset) and `dayPrivacyLevelType`; it never sets the two `*Enabled` flags. Its reader (`qh8.b`, around `substring(0, 2)` / `substring(2, 4)`) parses the day the same way.

### Friends' birthdays (next)

RelationService `getContactCalendarEvents` (`p97.f5`): 1 `request` = `p97.p2`: 1 `targetUsers` list of `GetContactCalendarEventTarget` (`p97.o2`: 1 `targetUserMid`), 2 `syncReason`, 3 `requiredContactCalendarEvents` set (`jm8.i7`: BIRTHDAY 0). Result `p97.g5`: 0 `p97.q2` (1 `responses` list of `p97.n2`: 1 `targetUserMid`, 2 `userType`, 3 `ContactCalendarEvents` `jm8.j7` (1 `events` map), 4 `snapshotTimeMillis`); exceptions 1 RejectedException, 2 ServerFailureException, 3 TalkException, 4 `ExcessiveRequestItemException` (`p97.s1`: 1 `max_size`). The last one means the server caps the list; the client must send at most `max_size` targets per call and not loop over the whole directory at once.

### Note photos (still unbuilt)

What the app shows: `fz3.g` names an upload `timeline_<yyyyMMdd_HHmmss>.jpg` (`.gif` for GIFs), takes the upload address from a server-provided config entry (`ue8.a.v(ue8.a.b.NOTE)`), and hands it to the generic OBS uploader (`v44.r`), which sends `x-obs-params` as base64 JSON from `r44.g`: `{"ver": "1.0"}` plus `name` and a `type`. The object ID is made on the device (`gf8.q.a()`). `gz3.b` adds `X-Line-ChannelToken` and, in some cases, `X-Line-Access`. `w44.a` lists the possible OBS keys (`ver`, `userid`, `name`, `lang`, `cat`, `quality`, `type`, `tomid`, `attr`, `duration`, `oid`, `reqseq`). The address in that config entry is not in the APK, and the exact `type` value for note photos isn't visible. Uploading on a guessed URL would not match the app, so this waits for a capture of the real request.

### Reporting a person or group chat (still unbuilt)

`com.linecorp.line.abusereport.impl.k0.c()` (decompiled with `jadx -m simple`) builds `ReportAbuseExRequest(AbuseReportEntry.message(AbuseReport(reportSource, applicationType, spammerReasons, abuseMessages, metadata)))`. `applicationType` comes from the app's own config (`bg0.b`), else ANDROID. The metadata pairs come from per-screen providers (`impl.a`): inviter, display name, status message, picture path and selection for chats, and more whose contents run in coroutines jadx does not show. The reported messages' text is attached. Without those providers' output, a report from Avernella would not match the app's, so it stays out.
