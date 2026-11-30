# Friends, profiles and groups

[Index](README.md) · Previous: [Media](media.md) · Next: [LIFF](liff.md)

The people side of LINE: finding and adding friends, managing them, profiles, friend requests, and groups. Friends and profiles are in [`friends.c`](../../src/friends.c), groups in [`groups.c`](../../src/groups.c), and the worker glue in [`main.c`](../../src/main.c) (`friend_directory()`, `find_friend()`, `add_friend()`, `friend_action()`, `profile_card()`, `profile_action()`, `friend_requests()`, `answer_request()`, `change_group()`, `pending_groups()`, `answer_group()`).

## Two services

Most friend operations go to **RelationService** on `/RE4`. Profile, group and request operations go to **TalkService** on `/S4`.

RelationService failures carry their own error enum. `relation()` in `friends.c` turns the common codes into readable messages and then resets `s->service_code`, so they aren't mistaken for TalkService codes:

| Code | Message shown |
| ---- | ------------- |
| 1 | LINE could not find an available account for this request. |
| 2 | LINE requires age verification for this account to use friend search. |
| 3 | LINE's friend limit has been reached. |
| 4 | LINE temporarily limited friend requests. Try again later. |
| 5 | LINE declined the friend request data. |
| 6 | LINE requires this person's QR invitation for this request. |

## The friend directory

`line_friends_page()` and `line_managed_friends_page()`:

1. **IDs:** `getUserFriendIds` on `/RE4` with `{1: {1: cursor, 2: 2}}` (2 = not blocked). The blocked view uses 1. The worker still has a recommendations view (`getUserRecommendIds`), but the UI no longer offers it. Reply field 1 is a page of MIDs and field 2 the next cursor. The worker owns the cursor; the UI only says "next page".
2. **Details:** `getContactsV3` on `/RE4` with `{1: {1: [{1: mid}, …]}}`, falling back to `getContactsV2` on `/S4` for older servers.
3. **Rows:** `{id, profileName, overrideName, avatarKey, favorite, hidden, blocked, canAdd, official, recommended}`. Hidden and blocked friends are left out of the main directory and shown under **Manage**.

## Finding and adding a friend

**Lookup** (`findFriend`, `line_friend_lookup()`) accepts three kinds of input, and `search_value()` checks each strictly:

| Kind | Example | RPC on `/RE4` |
| ---- | ------- | ------------- |
| LINE ID | `alice.1` | `findContactBySearchIdOrTicketV3` with `{1: {1: {1: "alice.1"}}}` |
| Personal link or ticket | `https://line.me/ti/p/AbC_1-xy`, `line://ti/p/…` | the same method with the ticket in field 2: `{1: {1: {2: ticket}}}`. A `~id` link is treated as a LINE ID. |
| Phone | `+12025550123` (international format) | `findContactByPhoneV3` with `{1: {1: "+12025550123"}}` |

The result is remembered by the worker (`lookup_result`, for a limited time). **Adding** (`addFriend`, `line_friend_add()`) is allowed only for that remembered result, and only if `canAdd` was true. It calls `addFriendByMid` with the request sequence, the MID and a *tracking* union that records how the person was found (search by ID, ticket or phone), as LINE's app does.

Adding someone from elsewhere uses other arms of the same tracking union (`line_friend_add_from()`):

| Source | Tracking arm |
| ------ | ------------ |
| From a group's member list | 5 |
| From a stranger's message | 13 |
| From a friend request | 21 |
| From recommendations (`addRecommendation`) | 10, with a `{"screen":"friendAdd:recommend","spec":"native"}` reference |

**QR images.** **Read QR image** decodes a saved picture with ZBar ([`qr_scan.c`](../../src/qr_scan.c), loading `libzbar.so.0` with `dlopen` only when used) and feeds the text into the link lookup.

**Your own invite.** `friendInvite` calls `getUserTicket` on `/S4` and builds your personal `https://line.me/ti/p/<ticket>` link, which the UI shows as a QR code. **Refresh QR** sends `friendInvite` with `refresh`, which calls `generateUserTicket` for a new ticket.

## Pacing searches and adds

Searching many LINE IDs or phone numbers in a short time, or adding many people at once, is what LINE treats as account enumeration or spam, and it is the most likely reason for LINE to restrict an account. The worker therefore paces these actions itself (`line_pace_wait()` and `line_pace_record()` in `friends.c`, applied by `paced()` in `main.c`):

| Action | Rule (`line_lookup_pace`, `line_add_pace`) |
| ------ | ------------------------------------------- |
| `findFriend` (LINE ID, link or phone lookup) | At least 3 seconds apart, and at most 10 in any 10 minutes |
| `addFriend`, `addRecommendation`, `addProfileFriend` | At most 10 in any 10 minutes. Add right after a search is fine. |
| Either, after LINE answers RelationService reason 4 ("temporarily limited") | Nothing more for an hour. `relation()` returns that reason as `LINE_RATE_LIMITED`. |

A refused action tells the user how long to wait ("To keep your account safe, wait 3 minutes before trying again."). The limits are well above what a person does by hand, so ordinary use never meets them. They reset when the app restarts.

## Managing friends

`friend_action()` in `main.c` checks that the friend is in the worker's roster, reserves a sequence, and calls `line_friend_rename()`, `line_friend_favorite()`, `line_friend_visibility()` or `line_friend_block()`. All take `{1: {1: reqSeq, 2: mid, 3: value}}` on `/RE4`:

| Action | Method | Value |
| ------ | ------ | ----- |
| Display name for this friend | `updateUserFriendOverridenName` (LINE's spelling) | the name, or empty to clear |
| Favorite | `updateFriendFavorite` | bool |
| Hide | `updateFriendHidden` | bool |
| Block, unblock | `blockRelation`, `unblockRelation` | none |
| Delete | `deleteFriend`, `deleteFromBlockList` | none (confirmed in UI; blocked friends use `deleteFromBlockList`) |

Unblocking also unhides. **Keep Memo** (`openKeepMemo`) opens your own `s->mid` chat directly from the Friends bar.

## Server-side account settings

`accountSettings` (`line_account_settings()`) calls `getSettings` (`2:i32 8`) on `/S4`, and `updateAccountSetting` (`line_account_settings_update()`) calls `updateSettingsAttributes2` (`1:i32 reqSeq`, `3:obj settings`, `4:set:i32 attributesToUpdate`) on `/S4`. Supported boolean fields: notification enable (`10`), message preview (`14`), mention notifications (`68`), reaction notifications (`95`), phone search (`21`), LINE ID search (`22`), secondary device login (`24`), non-friend messages (`26`), and Letter Sealing (`61`). These appear in **User Settings → Privacy & Safety** and **Notifications**.

## Profile cards

An official account's card shows its friend count, provider and LINE ID from `line_buddy_detail()`: `getBuddyDetail` on `/BUDDY4` with `{4: account MID}`, read when the card opens, as the app's BuddyService client does. BuddyDetail gives 2 memberCount, 12 channelProviderName and 26 searchId; a failed lookup leaves them out.

A friend's card also carries their birthday when they share it. `profile_card()` asks `line_friend_birthday()`: `getContactCalendarEvents` on `/RE4` with `{1: {1: [{1: MID}], 2: 8 (USER_INITIATED), 3: {0 (BIRTHDAY)}}}`, the same call the app's contact sync makes, here for the one friend whose card you opened. The reply's ContactCalendarEvents (field 3) maps the event type to a list of `{1: id, 2: state, 3: year, 4: month, 5: day}`; only state 0 (SHOW) is used. A failed lookup leaves the card without a birthday.

`line_friend_card()` returns one person's card, friend or not: the name, the name you gave them, the picture, the status message (`TargetProfileDetail` field 4, whose field 1 is the text, in V3; `Contact` field 26 in V2) and the relationship flags. The worker remembers opened cards (`remember_card()`), so `openProfileChat`, `addProfileFriend` and `setProfileBlocked` act only on a person the UI actually showed.

## Your own profile

- **Read:** `myProfile` → `line_own_profile()`, from `getProfile` on `/S4` (MID in field 1, name in 20, status in 24, picture in 33).
- **Birthday:** `myBirthday` → `line_my_birthday()` reads `getExtendedProfile` on `/S4` with `{1: 8}` (USER_INITIATED); the reply's field 1 is ExtendedProfileBirthday: 1 year (`"YYYY"`), 2 year privacy, 5 day (`"MMDD"`), 6 day privacy, where PrivacyLevelType 0 is PUBLIC and 1 PRIVATE. `updateMyBirthday` → `line_update_birthday()` takes `MM-DD`, `YYYY-MM-DD` or an empty string (remove) plus `dayPublic` and `yearPublic`, checks the date, and calls `updateExtendedProfileAttribute` with `{1: reqSeq, 2: 0 (BIRTHDAY), 3: {1: {1: year, 2: year privacy, 5: day, 6: day privacy}}}`, leaving out year and day when unset and never sending the `*Enabled` flags, as the app's editor does. The Profiles page of User Settings shows the field and two switches.
- **Edit:** `updateMyProfile` → `line_own_profile_update()`: `updateProfileAttributes` on `/S4` with `{1: reqSeq, 2: {1: {<attribute>: {1: value, 2: {}}}}}`, where attribute 2 is the display name (up to 20 characters) and 16 the status message (up to 500). Only changed attributes are sent.
- **Picture:** `updateMyPicture`, see [Media: profile pictures](media.md#profile-pictures).

## Friend requests

Where LINE offers friend requests:

- **List:** `getFriendRequests` on `/S4` with `{1: 1 (INCOMING), 2: 0 (lastSeenSeqId)}`. Each FriendRequest carries `eMid`, `mid`, direction, method, param, timestamp, seqId, display name and picture path.
- **Accept:** adds the person with the friend-request tracking arm (21).
- **Decline:** `removeFriendRequest` with `{1: 1, 2: eMid or mid}`.

New requests arrive live as OpType 88 and new adds as OpType 5 (see [Sync](sync.md#friend-and-profile-operations)). The UI shows a toast and counts them on the Inbox.

## Groups

Groups are TalkService *chats* of type GROUP (0). The old type ROOM (1) can be read but isn't created. The worker validates every MID a group request names against its friend roster, and each mutation consumes one request sequence just before its only write.

### Reading a group

`getChats` on `/S4` with `{1: {1: [chat], 2: true, 3: true}, 2: 7}` returns the Chat:

| Field | Meaning |
| ----- | ------- |
| 1 | Type (0 group) |
| 2 | Chat MID |
| 4 | Notification disabled for this group or room |
| 6 | Name |
| 7 | Picture path |
| 8 → 1 | Group extra: field 2 "invitation by link disabled", field 3 the invitation ticket, field 4 a map of member MIDs, field 5 a map of pending invitee MIDs |

`groupMembers` (`line_group_members()`) returns the members and pending invitees with their names and pictures.

### Changing a group

| Worker method | RPC on `/S4` | Arguments |
| ------------- | ------------ | --------- |
| `createGroup` | `createChat` | `{1: {1: reqSeq, 2: 0 (GROUP), 3: name, 4: set of friend MIDs}}` |
| `inviteGroup` | `inviteIntoChat` | `{1: {1: reqSeq, 2: chat, 3: set of MIDs}}` |
| `renameGroup` | `updateChat` | `{1: {1: reqSeq, 2: {2: chat, 6: name}, 3: 1 (NAME)}}` |
| `updateGroupPicture` | OBS `/r/talk/g/<chat>` | 640×640 JPEG uploaded via `line_group_picture_update()` |
| `setGroupLink` | `updateChat` | `{1: {1: reqSeq, 2: {2: chat, 8: {1: {2: !enabled}}}, 3: 4 (PREVENTED_JOIN_BY_TICKET)}}` |
| `renewGroupLink` | `reissueChatTicket` | `{1: {1: reqSeq, 2: chat}}`. Reply field 1 is the new ticket. |
| `groupLink` | (read only) | Builds the invitation link from the ticket in the group extra |
| `removeGroupMember` | `deleteOtherFromChat` | `{1: {1: reqSeq, 2: chat, 3: {member}}}` |
| `cancelGroupInvite` | `cancelChatInvitation` | the same, for a pending invitee |
| `leaveGroup` | `deleteSelfFromChat` | `{1: {1: reqSeq, 2: chat}}` |

You must be a current member for every change except answering an invitation (`joined_group()` checks the member map). After leaving, the worker remembers the group in `left_groups` and the UI drops it (`ui_group_left()`).

### Invitations to you

- **List:** `getAllChatMids` with `{1: {1: false, 2: true (invited chats)}, 2: 7}`, then `getChats` for names. The worker keeps the list in `invited_groups` and accepts answers only for those IDs.
- **Join or decline:** `acceptChatInvitation` or `rejectChatInvitation` with `{1: {1: reqSeq, 2: chat}}`.

## What LINE doesn't offer here

LINE's personal-account API has no presence, no typing indicators for desktop clients, no server-side "mutual groups" and no profile banners, so the client doesn't show them. Mobile-only and financial LINE Android services (LINE Pay, Wallet, Points, Coins, BLE Beacon, SIM registration, Google Drive backup, VOOM) are out of scope. [analysis/desktop-features.md](../../analysis/desktop-features.md) tracks remaining gaps.

## OpenChat and LINE links

OpenChat uses `SquareService` on `/SQ1` (`src/square.c`, `src/ui_openchat.c`) with distinct 33-character MID prefixes: `s` for a Square community, `m` for a SquareChat room, and `p` for a per-OpenChat member identity. OpenChat messages and `/r/g2/m/<id>` media attachments are plaintext (not Letter-Sealed), and OpenChat/member avatars load from `profile.line-scdn.net/<obsHash>`.

From the **OpenChat** (`#`) entry in the navigation bar or sidebar, users can browse joined OpenChats, discover public OpenChats via popular keywords (`getPopularKeywords`) and search (`searchSquares`), join by `line://ti/g2/…` or `https://line.me/ti/g2/…` link (open, passcode, or admin-approval), or create a new OpenChat. Inside an OpenChat room, typing `@` queries `searchSquareChatMentionables` for inline mention autocomplete, and the header **Member List** icon opens OpenChat info, per-OpenChat profile and photo editing, invite link and QR code, sub-chat rooms, settings, join-request approval, and member moderation (co-admin, kick, ban, and admin message deletion). Live updates poll `fetchMyEvents`.

Chat messages highlight and open clickable `https://`, `http://`, `line://`, and `lineb://` links, and `data/avernella.desktop` registers `x-scheme-handler/line` and `x-scheme-handler/lineb` so desktop links forward to the running window over the single-instance socket (`src/ui_instance.c`) and route OpenChat (`/ti/g2/`), group (`/ti/g/` via `findChatByTicket` / `acceptChatInvitationByTicket`), friend (`/ti/p/`), chat (`chatId=`), and LIFF (`/app/`) links in-app. Full protocol notes live in [analysis/openchat.md](../../analysis/openchat.md).

### OpenChat actions added from LINE 26.19

Evidence: [analysis/linejs-gap.md](../../analysis/linejs-gap.md). SquareService calls carry no request sequence.

| Action | Worker method | RPC on `/SQ1` | Request |
| --- | --- | --- | --- |
| Mute a room on LINE | `chatMute` | `getSquareChat`, then `updateSquareChatMember` | `{2: {6 (NOTIFICATION_MESSAGE)}, 3: your whole SquareChatMember with 5 notificationForMessage changed}`, as the app's `df6.b.p()` builds it |
| Invite friends into a room | `squareInviteChat` | `inviteIntoSquareChat` | `{1: [friend MIDs], 2: room MID}`; at most 20, all visible friends |
| Delete a room (admin) | `squareDeleteChat` | `getSquareChat`, then `deleteSquareChat` | `{2: room MID, 3: squareChatRevision}`; the main room (type 4, SQUARE_DEFAULT) is refused |
| Delete the OpenChat (admin) | `squareDelete` | `getSquare`, then `deleteSquare` | `{2: OpenChat MID, 3: revision}`; refused unless your role is ADMIN (1) |
| Report a message, member, room or OpenChat | `squareReport` | `reportSquareMessage`, `reportSquareMember`, `reportSquareChat`, `reportSquare` | ReportType 1 advertising, 2 sexual harassment, 3 harassment, 4 other, 5 unrelated content, 6 impersonation, 7 scam |

The worker acts only on rooms in its chat list, OpenChats it has opened, messages in the open room and friends in its directory. In the UI, right-click a room to mute it. The OpenChat info page has **Invite friends**, **Report OpenChat…** and, for the admin, **Delete room…** and **Delete OpenChat…** behind a confirmation. The members page has **Report…** for the selected member, and an OpenChat message menu has **Report…**. Invitations reuse the group friend picker (`ui_groups_invite_openchat()`).

### OpenChat reply threads

A message's SquareMessage carries `threadInfo` (field 6: `1 chatThreadMid`, `2 threadRoot`). `format_square_message()` puts `threadMid` on a history row whose message is a thread root, and the worker remembers every such thread for that room (`remember_threads()`). In an OpenChat room, the message menu has **Reply in thread**. For a message without a thread yet, `squareThreadMid` calls `getSquareThreadMid` `{1: room MID, 2: message ID}` to get one; the message must be in the open room.

`squareThread` → `line_square_thread()` reads the thread as the app's `SquareRemoteDataSourceImpl` does: `getSquareThread` `{1: threadMid, 2: includeRootMessage true}` for the thread (state 1 ALIVE, 2 DELETED; `readOnlyAt`), your thread membership (1 JOINED = following) and the root message, then the replies with the room's own `fetchSquareChatEvents` request plus `9: threadMid`. Older pages use a continuation token the worker keeps per thread. Opening a thread also sends `markThreadsAsRead` `{1: room MID}`. `squareThreadSend` sends a text reply with `sendSquareThreadMessage` `{1: reqSeq, 2: room MID, 3: threadMid, 4: SquareMessage {1: Message, 3: fromType SQUARE (3)}}`, with a fresh `reserve_sequence()`. `squareThreadFollow` calls `joinSquareThread` or `leaveSquareThread` `{1: room MID, 2: threadMid}`. The worker accepts only threads it saw for that room.

The thread page shows the root message, the replies (oldest at the top, newest visible), **Older replies**, a reply field and **Follow** / **Unfollow**. A deleted thread, or one past `readOnlyAt`, takes no replies. Replies are text only, and the page does not update by itself: reopen it to see new replies.

### OpenChat member posts and permissions

**Hide posts.** An OpenChat member's profile card (`line_square_member_card()`, `getSquareMember`) now reports `contentsHidden` from GetSquareMemberResponse field 4 (ContentsAttribute 1 NONE, 2 CONTENTS_HIDDEN). The card's **Hide posts** / **Show posts** button calls `squareHideMember` → `hideSquareMemberContents` or `unhideSquareMemberContents` `{1: member MID}`. The worker accepts only a member whose card it just opened.

**Permissions.** The OpenChat admin's info page has **Permissions…**. It offers the five permissions LINE's own settings screen offers (`SquareManageAuthoritySettingsFragment`), each with the roles that screen allows:

| Permission | SquareAuthority field | Attribute | Roles |
| --- | --- | --- | --- |
| Create rooms | 6 createOpenSquareChat | 5 | admin, co-admins |
| Change room member limits | 13 updateMaxChatMemberCount | 11 | admin, co-admins |
| Create posts | 5 createPost | 4 | admin, co-admins, members |
| Mention everyone with @All | 15 sendAllMention | 13 | admin, co-admins |
| Remove members | 8 removeSquareMember | 7 | admin, co-admins |

`squarePermissions` reads them from the SquareAuthority the worker cached with the OpenChat's details. `squareUpdatePermissions` → `line_square_update_permissions()` sends `updateSquareAuthority` `{2: {changed attributes}, 3: the whole SquareAuthority with the changes}`, which keeps the revision (field 11), and caches the authority LINE returns. Roles are SquareMemberRole values: 1 ADMIN, 2 CO_ADMIN, 10 MEMBER.

**Leaving a room** now sends LeaveSquareChatRequest `{2: room MID, 3: sayGoodbye false, 4: squareChatMemberRevision}` with the revision from SquareChatMember field 3, as the app does. It used to read field 5 (`notificationForMessage`) and send `sayGoodbye` true.
