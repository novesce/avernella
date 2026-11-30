# เพื่อน โปรไฟล์ และกลุ่ม

[สารบัญ](README.md) · ก่อนหน้า: [มีเดีย](media.md) · ถัดไป: [LIFF](liff.md)

ด้านผู้คนของ LINE: การค้นหาและเพิ่มเพื่อน การจัดการเพื่อน โปรไฟล์ คำขอเป็นเพื่อน และกลุ่ม เพื่อนและโปรไฟล์อยู่ใน [`friends.c`](../../src/friends.c) กลุ่มอยู่ใน [`groups.c`](../../src/groups.c) และส่วนเชื่อมของ worker อยู่ใน [`main.c`](../../src/main.c) (`friend_directory()`, `find_friend()`, `add_friend()`, `friend_action()`, `profile_card()`, `profile_action()`, `friend_requests()`, `answer_request()`, `change_group()`, `pending_groups()`, `answer_group()`)

## สองบริการ

การจัดการเพื่อนส่วนใหญ่ไปที่ **RelationService** บน `/RE4` ส่วนโปรไฟล์ กลุ่ม และคำขอเป็นเพื่อนไปที่ **TalkService** บน `/S4`

ความล้มเหลวของ RelationService มีชุดรหัสข้อผิดพลาดเป็นของตัวเอง `relation()` ใน `friends.c` แปลงรหัสที่พบบ่อยเป็นข้อความที่อ่านเข้าใจ แล้วตั้ง `s->service_code` กลับ เพื่อไม่ให้ถูกเข้าใจผิดว่าเป็นรหัสของ TalkService

| รหัส | ข้อความที่แสดง |
| ---- | -------------- |
| 1 | LINE could not find an available account for this request. |
| 2 | LINE requires age verification for this account to use friend search. |
| 3 | LINE's friend limit has been reached. |
| 4 | LINE temporarily limited friend requests. Try again later. |
| 5 | LINE declined the friend request data. |
| 6 | LINE requires this person's QR invitation for this request. |

## รายชื่อเพื่อน

`line_friends_page()` และ `line_managed_friends_page()`

1. **รหัส:** `getUserFriendIds` บน `/RE4` ด้วย `{1: {1: cursor, 2: 2}}` (2 = ไม่ถูกบล็อก) มุมมองที่บล็อกใช้ 1 worker ยังมีมุมมองคำแนะนำ (`getUserRecommendIds`) แต่ UI ไม่มีให้เลือกแล้ว ฟิลด์ 1 ของคำตอบคือ MID หนึ่งหน้า ฟิลด์ 2 คือ cursor ถัดไป worker เป็นผู้ถือ cursor UI บอกแค่ "หน้าถัดไป"
2. **รายละเอียด:** `getContactsV3` บน `/RE4` ด้วย `{1: {1: [{1: mid}, …]}}` ถอยไปใช้ `getContactsV2` บน `/S4` สำหรับเซิร์ฟเวอร์รุ่นเก่า
3. **แถว:** `{id, profileName, overrideName, avatarKey, favorite, hidden, blocked, canAdd, official, recommended}` เพื่อนที่ซ่อนและบล็อกไม่อยู่ในรายชื่อหลัก แต่แสดงใต้ **Manage**

## การค้นหาและเพิ่มเพื่อน

**การค้นหา** (`findFriend`, `line_friend_lookup()`) รับอินพุตสามแบบ และ `search_value()` ตรวจแต่ละแบบอย่างเข้มงวด

| แบบ | ตัวอย่าง | RPC บน `/RE4` |
| --- | -------- | ------------- |
| LINE ID | `alice.1` | `findContactBySearchIdOrTicketV3` ด้วย `{1: {1: {1: "alice.1"}}}` |
| ลิงก์ส่วนตัวหรือ ticket | `https://line.me/ti/p/AbC_1-xy`, `line://ti/p/…` | เมธอดเดียวกัน โดยใส่ ticket ในฟิลด์ 2: `{1: {1: {2: ticket}}}` ลิงก์แบบ `~id` ถือเป็น LINE ID |
| เบอร์โทร | `+12025550123` (รูปแบบสากล) | `findContactByPhoneV3` ด้วย `{1: {1: "+12025550123"}}` |

worker จำผลลัพธ์ไว้ (`lookup_result` ช่วงเวลาหนึ่ง) **การเพิ่ม** (`addFriend`, `line_friend_add()`) ทำได้เฉพาะกับผลลัพธ์ที่จำไว้นั้น และเฉพาะถ้า `canAdd` เป็นจริง มันเรียก `addFriendByMid` พร้อมลำดับคำขอ MID และ union *tracking* ที่บันทึกว่าพบคนนี้ได้อย่างไร (ค้นด้วย ID, ticket หรือเบอร์โทร) เหมือนที่แอป LINE ทำ

การเพิ่มคนจากที่อื่นใช้แขนอื่นของ union tracking ตัวเดียวกัน (`line_friend_add_from()`)

| แหล่ง | แขนของ tracking |
| ----- | --------------- |
| จากรายชื่อสมาชิกกลุ่ม | 5 |
| จากข้อความของคนแปลกหน้า | 13 |
| จากคำขอเป็นเพื่อน | 21 |
| จากคำแนะนำ (`addRecommendation`) | 10 พร้อมการอ้างอิง `{"screen":"friendAdd:recommend","spec":"native"}` |

**รูป QR** **Read QR image** ถอดรหัสรูปที่บันทึกไว้ด้วย ZBar ([`qr_scan.c`](../../src/qr_scan.c) ซึ่งโหลด `libzbar.so.0` ด้วย `dlopen` เฉพาะตอนใช้) แล้วส่งข้อความที่ได้เข้าการค้นหาด้วยลิงก์

**ลิงก์เชิญของคุณเอง** `friendInvite` เรียก `getUserTicket` บน `/S4` แล้วสร้างลิงก์ส่วนตัว `https://line.me/ti/p/<ticket>` ซึ่ง UI แสดงเป็น QR code **รีเฟรช QR** ส่ง `friendInvite` พร้อม `refresh` ซึ่งเรียก `generateUserTicket` เพื่อขอตั๋วใหม่

## การเว้นจังหวะการค้นหาและการเพิ่มเพื่อน

การค้นหา LINE ID หรือเบอร์โทรจำนวนมากในเวลาสั้น ๆ หรือการเพิ่มหลายคนพร้อมกัน คือสิ่งที่ LINE มองว่าเป็นการไล่สุ่มหาบัญชีหรือสแปม และเป็นเหตุผลที่เป็นไปได้มากที่สุดที่ LINE จะจำกัดบัญชี worker จึงเว้นจังหวะการกระทำเหล่านี้เอง (`line_pace_wait()` และ `line_pace_record()` ใน `friends.c` ซึ่ง `paced()` ใน `main.c` เป็นผู้ใช้)

| การกระทำ | กฎ (`line_lookup_pace`, `line_add_pace`) |
| -------- | ---------------------------------------- |
| `findFriend` (ค้นด้วย LINE ID ลิงก์ หรือเบอร์โทร) | ห่างกันอย่างน้อย 3 วินาที และไม่เกิน 10 ครั้งในทุกช่วง 10 นาที |
| `addFriend`, `addRecommendation`, `addProfileFriend` | ไม่เกิน 10 ครั้งในทุกช่วง 10 นาที กด Add ทันทีหลังค้นหาได้ |
| ทั้งสองแบบ หลัง LINE ตอบ RelationService เหตุผล 4 ("ถูกจำกัดชั่วคราว") | หยุดทั้งหมดหนึ่งชั่วโมง `relation()` คืนเหตุผลนี้เป็น `LINE_RATE_LIMITED` |

การกระทำที่ถูกปฏิเสธจะบอกผู้ใช้ว่าต้องรอนานเท่าไร ("To keep your account safe, wait 3 minutes before trying again.") ขีดจำกัดเหล่านี้สูงกว่าที่คนทำด้วยมือมาก การใช้งานปกติจึงไม่เจอ และจะรีเซ็ตเมื่อเปิดแอปใหม่

## การจัดการเพื่อน

`friend_action()` ใน `main.c` ตรวจว่าเพื่อนอยู่ในรายชื่อของ worker จองลำดับคำขอ แล้วเรียก `line_friend_rename()`, `line_friend_favorite()`, `line_friend_visibility()` หรือ `line_friend_block()` ทุกตัวใช้ `{1: {1: reqSeq, 2: mid, 3: ค่า}}` บน `/RE4`

| การกระทำ | เมธอด | ค่า |
| -------- | ----- | --- |
| ชื่อที่แสดงสำหรับเพื่อนคนนี้ | `updateUserFriendOverridenName` (สะกดตาม LINE) | ชื่อ หรือว่างเพื่อล้าง |
| รายการโปรด | `updateFriendFavorite` | bool |
| ซ่อน | `updateFriendHidden` | bool |
| บล็อก เลิกบล็อก | `blockRelation`, `unblockRelation` | ไม่มี |
| ลบเพื่อน | `deleteFriend`, `deleteFromBlockList` | ไม่มี (ยืนยันใน UI; เพื่อนที่ถูกบล็อกใช้ `deleteFromBlockList`) |

การเลิกบล็อกจะเลิกซ่อนด้วย และปุ่ม **Keep Memo** (`openKeepMemo`) ในแถบเพื่อนจะเปิดแชทส่วนตัวของ `s->mid` โดยตรง

## การตั้งค่าบัญชีฝั่งเซิร์ฟเวอร์

`accountSettings` (`line_account_settings()`) เรียก `getSettings` (`2:i32 8`) บน `/S4` และ `updateAccountSetting` (`line_account_settings_update()`) เรียก `updateSettingsAttributes2` (`1:i32 reqSeq`, `3:obj settings`, `4:set:i32 attributesToUpdate`) บน `/S4` ฟิลด์บูลีนที่รองรับ ได้แก่ การแจ้งเตือนบัญชี (`10`), แสดงตัวอย่างข้อความ (`14`), แจ้งเตือนเมื่อถูกกล่าวถึง (`68`), แจ้งเตือนรีแอ็กชัน (`95`), ค้นหาด้วยเบอร์โทร (`21`), ค้นหาด้วย LINE ID (`22`), อนุญาตเข้าสู่ระบบอุปกรณ์อื่น (`24`), รับข้อความจากคนที่ไม่ใช่เพื่อน (`26`) และ Letter Sealing (`61`) ซึ่งแสดงใน **User Settings → Privacy & Safety** และ **Notifications**

## การ์ดโปรไฟล์

การ์ดของบัญชีทางการแสดงจำนวนเพื่อน ผู้ให้บริการ และ LINE ID จาก `line_buddy_detail()`: `getBuddyDetail` บน `/BUDDY4` ด้วย `{4: MID ของบัญชี}` อ่านเมื่อเปิดการ์ด เหมือนไคลเอนต์ BuddyService ของแอป BuddyDetail ให้ 2 memberCount, 12 channelProviderName และ 26 searchId ถ้าขอไม่สำเร็จจะไม่แสดงส่วนนี้

การ์ดของเพื่อนแสดงวันเกิดด้วยเมื่อเพื่อนเปิดเผยไว้ `profile_card()` เรียก `line_friend_birthday()`: `getContactCalendarEvents` บน `/RE4` ด้วย `{1: {1: [{1: MID}], 2: 8 (USER_INITIATED), 3: {0 (BIRTHDAY)}}}` ซึ่งเป็นคำขอเดียวกับที่การซิงก์รายชื่อของแอปใช้ แต่ที่นี่ขอเฉพาะเพื่อนคนที่คุณเปิดการ์ด ContactCalendarEvents ในคำตอบ (ฟิลด์ 3) จับคู่ชนิดเหตุการณ์กับรายการ `{1: id, 2: state, 3: ปี, 4: เดือน, 5: วัน}` ใช้เฉพาะ state 0 (SHOW) ถ้าขอไม่สำเร็จ การ์ดจะแสดงโดยไม่มีวันเกิด

`line_friend_card()` คืนการ์ดของคนคนหนึ่ง จะเป็นเพื่อนหรือไม่ก็ได้: ชื่อ ชื่อที่คุณตั้งให้ รูป ข้อความสถานะ (`TargetProfileDetail` ฟิลด์ 4 ซึ่งฟิลด์ 1 ข้างในคือข้อความ ใน V3 และ `Contact` ฟิลด์ 26 ใน V2) และแฟล็กความสัมพันธ์ worker จำการ์ดที่เปิดไว้ (`remember_card()`) `openProfileChat`, `addProfileFriend` และ `setProfileBlocked` จึงทำกับคนที่ UI แสดงจริงเท่านั้น

## โปรไฟล์ของคุณเอง

- **อ่าน:** `myProfile` → `line_own_profile()` จาก `getProfile` บน `/S4` (MID ในฟิลด์ 1 ชื่อใน 20 สถานะใน 24 รูปใน 33)
- **วันเกิด:** `myBirthday` → `line_my_birthday()` อ่าน `getExtendedProfile` บน `/S4` ด้วย `{1: 8}` (USER_INITIATED) ฟิลด์ 1 ของคำตอบคือ ExtendedProfileBirthday: 1 ปี (`"YYYY"`), 2 ความเป็นส่วนตัวของปี, 5 วัน (`"MMDD"`), 6 ความเป็นส่วนตัวของวัน โดย PrivacyLevelType 0 คือ PUBLIC และ 1 คือ PRIVATE `updateMyBirthday` → `line_update_birthday()` รับ `MM-DD`, `YYYY-MM-DD` หรือสตริงว่าง (ลบ) พร้อม `dayPublic` และ `yearPublic` ตรวจวันที่ แล้วเรียก `updateExtendedProfileAttribute` ด้วย `{1: reqSeq, 2: 0 (BIRTHDAY), 3: {1: {1: ปี, 2: ความเป็นส่วนตัวของปี, 5: วัน, 6: ความเป็นส่วนตัวของวัน}}}` โดยไม่ใส่ปีและวันเมื่อไม่ได้ตั้ง และไม่ส่งแฟล็ก `*Enabled` เหมือนตัวแก้ไขของแอป หน้า Profiles ใน User Settings แสดงช่องนี้กับสวิตช์สองตัว
- **แก้ไข:** `updateMyProfile` → `line_own_profile_update()`: `updateProfileAttributes` บน `/S4` ด้วย `{1: reqSeq, 2: {1: {<attribute>: {1: ค่า, 2: {}}}}}` โดย attribute 2 คือชื่อที่แสดง (ไม่เกิน 20 ตัวอักษร) และ 16 คือข้อความสถานะ (ไม่เกิน 500) ส่งเฉพาะ attribute ที่เปลี่ยน
- **รูป:** `updateMyPicture` ดู [มีเดีย](media.md)

## คำขอเป็นเพื่อน

ในที่ที่ LINE มีคำขอเป็นเพื่อน

- **ดูรายการ:** `getFriendRequests` บน `/S4` ด้วย `{1: 1 (INCOMING), 2: 0 (lastSeenSeqId)}` FriendRequest แต่ละตัวมี `eMid`, `mid` ทิศทาง วิธี param เวลา seqId ชื่อที่แสดง และพาธรูป
- **ยอมรับ:** เพิ่มคนนั้นด้วยแขน tracking ของคำขอเป็นเพื่อน (21)
- **ปฏิเสธ:** `removeFriendRequest` ด้วย `{1: 1, 2: eMid หรือ mid}`

คำขอใหม่มาสดเป็น OpType 88 และการเพิ่มใหม่เป็น OpType 5 (ดู [Sync](sync.md)) UI แสดง toast และนับไว้บน Inbox

## กลุ่ม

กลุ่มคือ *แชต* ใน TalkService ชนิด GROUP (0) ชนิด ROOM (1) แบบเก่าอ่านได้แต่ไม่ได้สร้าง worker ตรวจทุก MID ที่คำขอเกี่ยวกับกลุ่มระบุถึง เทียบกับรายชื่อเพื่อนของมัน และการเปลี่ยนแปลงแต่ละครั้งใช้ลำดับคำขอหนึ่งตัวก่อนการเขียนครั้งเดียวของมัน

### การอ่านข้อมูลกลุ่ม

`getChats` บน `/S4` ด้วย `{1: {1: [chat], 2: true, 3: true}, 2: 7}` คืน Chat

| ฟิลด์ | ความหมาย |
| ----- | -------- |
| 1 | ชนิด (0 กลุ่ม) |
| 2 | MID ของแชต |
| 4 | ปิดการแจ้งเตือนของกลุ่มหรือห้องนี้ |
| 6 | ชื่อ |
| 7 | พาธรูป |
| 8 → 1 | ข้อมูลเสริมของกลุ่ม: ฟิลด์ 2 "ปิดการเชิญด้วยลิงก์" ฟิลด์ 3 ticket สำหรับเชิญ ฟิลด์ 4 map ของ MID สมาชิก ฟิลด์ 5 map ของ MID ผู้ที่ถูกเชิญและยังรออยู่ |

`groupMembers` (`line_group_members()`) คืนสมาชิกและผู้ที่ถูกเชิญที่ยังรออยู่ พร้อมชื่อและรูป

### การเปลี่ยนแปลงกลุ่ม

| เมธอดของ worker | RPC บน `/S4` | อาร์กิวเมนต์ |
| --------------- | ------------ | ------------ |
| `createGroup` | `createChat` | `{1: {1: reqSeq, 2: 0 (GROUP), 3: ชื่อ, 4: set ของ MID เพื่อน}}` |
| `inviteGroup` | `inviteIntoChat` | `{1: {1: reqSeq, 2: chat, 3: set ของ MID}}` |
| `renameGroup` | `updateChat` | `{1: {1: reqSeq, 2: {2: chat, 6: ชื่อ}, 3: 1 (NAME)}}` |
| `updateGroupPicture` | OBS `/r/talk/g/<chat>` | อัปโหลด JPEG ขนาด 640×640 ผ่าน `line_group_picture_update()` |
| `setGroupLink` | `updateChat` | `{1: {1: reqSeq, 2: {2: chat, 8: {1: {2: !enabled}}}, 3: 4 (PREVENTED_JOIN_BY_TICKET)}}` |
| `renewGroupLink` | `reissueChatTicket` | `{1: {1: reqSeq, 2: chat}}` ฟิลด์ 1 ของคำตอบคือ ticket ใหม่ |
| `groupLink` | (อ่านอย่างเดียว) | สร้างลิงก์เชิญจาก ticket ในข้อมูลเสริมของกลุ่ม |
| `removeGroupMember` | `deleteOtherFromChat` | `{1: {1: reqSeq, 2: chat, 3: {สมาชิก}}}` |
| `cancelGroupInvite` | `cancelChatInvitation` | เหมือนกัน สำหรับผู้ที่ถูกเชิญและยังรออยู่ |
| `leaveGroup` | `deleteSelfFromChat` | `{1: {1: reqSeq, 2: chat}}` |

คุณต้องเป็นสมาชิกปัจจุบันสำหรับทุกการเปลี่ยนแปลง ยกเว้นการตอบคำเชิญ (`joined_group()` ตรวจ map ของสมาชิก) หลังออกจากกลุ่ม worker จำกลุ่มไว้ใน `left_groups` และ UI ลบกลุ่มออก (`ui_group_left()`)

### คำเชิญถึงคุณ

- **ดูรายการ:** `getAllChatMids` ด้วย `{1: {1: false, 2: true (แชตที่ถูกเชิญ)}, 2: 7}` แล้ว `getChats` เพื่อดึงชื่อ worker เก็บรายการไว้ใน `invited_groups` และรับคำตอบเฉพาะรหัสเหล่านั้น
- **เข้าร่วมหรือปฏิเสธ:** `acceptChatInvitation` หรือ `rejectChatInvitation` ด้วย `{1: {1: reqSeq, 2: chat}}`

## สิ่งที่ LINE ไม่มีให้ตรงนี้

API ของบัญชีส่วนตัวของ LINE ไม่มีสถานะออนไลน์ ไม่มีการแสดงว่ากำลังพิมพ์สำหรับไคลเอนต์เดสก์ท็อป ไม่มี "กลุ่มที่อยู่ร่วมกัน" ฝั่งเซิร์ฟเวอร์ และไม่มีแบนเนอร์โปรไฟล์ ไคลเอนต์จึงไม่แสดงสิ่งเหล่านี้ ส่วนบริการเฉพาะมือถือหรือการเงินของ LINE Android (LINE Pay, Wallet, Points, Coins, BLE Beacon, การลงทะเบียน SIM, การสำรองข้อมูล Google Drive และ VOOM) อยู่นอกขอบเขต [analysis/desktop-features.md](../../analysis/desktop-features.md) ติดตามรายละเอียดทั้งหมด

## โอเพนแชท (OpenChat) และลิงก์ LINE

โอเพนแชทใช้ `SquareService` บน `/SQ1` (`src/square.c`, `src/ui_openchat.c`) โดยมีคำนำหน้า MID ขนาด 33 ตัวอักษรแยกจากแชททั่วไป คือ `s` สำหรับชุมชน Square, `m` สำหรับห้องแชท SquareChat และ `p` สำหรับตัวตนสมาชิกในแต่ละโอเพนแชท ข้อความและไฟล์สื่อบน `/r/g2/m/<id>` ของโอเพนแชทไม่ใช้ Letter Sealing ส่วนรูปโปรไฟล์ของโอเพนแชทและสมาชิกดาวน์โหลดจาก `profile.line-scdn.net/<obsHash>`

จากปุ่ม **โอเพนแชท** (`#`) บนแถบนำทางหรือแถบด้านข้าง ผู้ใช้สามารถดูโอเพนแชทที่เข้าร่วม ค้นพบโอเพนแชทสาธารณะด้วยคำค้นยอดนิยม (`getPopularKeywords`) และการค้นหา (`searchSquares`) เข้าร่วมด้วยลิงก์ `line://ti/g2/…` หรือ `https://line.me/ti/g2/…` (ทั้งแบบเปิดกว้าง รหัสผ่าน และรออนุมัติ) หรือสร้างโอเพนแชทใหม่ได้ เมื่ออยู่ในห้องโอเพนแชท การพิมพ์ `@` จะเรียก `searchSquareChatMentionables` เพื่อแสดงเมนูแนะนำการกล่าวถึง และไอคอนรายชื่อสมาชิกที่ส่วนหัวจะเปิดหน้าข้อมูลโอเพนแชท แก้ไขโปรไฟล์และรูปเฉพาะโอเพนแชท ดูหรือคัดลอกลิงก์เชิญและ QR โค้ด จัดการห้องย่อย ตั้งค่า อนุมัติ/ปฏิเสธคำขอเข้าร่วม และจัดการสมาชิก (แต่งตั้ง/ปลดผู้ช่วยผู้ดูแล เตะ แบน และลบข้อความสำหรับทุกคน) โดยซิงก์เหตุการณ์แบบเรียลไทม์ผ่าน `fetchMyEvents`

ข้อความในแชทจะขีดเส้นใต้และคลิกลิงก์ `https://`, `http://`, `line://` และ `lineb://` ได้โดยตรง และ `data/avernella.desktop` ลงทะเบียน `x-scheme-handler/line` กับ `x-scheme-handler/lineb` เพื่อส่งลิงก์จากเดสก์ท็อปไปยังหน้าต่างที่เปิดอยู่ผ่านซ็อกเก็ต single-instance (`src/ui_instance.c`) แล้วแยกเส้นทางลิงก์โอเพนแชท (`/ti/g2/`), กลุ่ม (`/ti/g/` ผ่าน `findChatByTicket` / `acceptChatInvitationByTicket`), เพื่อน (`/ti/p/`), แชท (`chatId=`) และ LIFF (`/app/`) ภายในแอป ดูรายละเอียดโปรโตคอลเพิ่มเติมได้ที่ [analysis/openchat.md](../../analysis/openchat.md)

### การกระทำใน OpenChat ที่เพิ่มจาก LINE 26.19

หลักฐาน: [analysis/linejs-gap.md](../../analysis/linejs-gap.md) การเรียก SquareService ไม่มี request sequence

| การกระทำ | เมธอดของ worker | RPC บน `/SQ1` | คำขอ |
| --- | --- | --- | --- |
| ปิดเสียงห้องบน LINE | `chatMute` | `getSquareChat` แล้ว `updateSquareChatMember` | `{2: {6 (NOTIFICATION_MESSAGE)}, 3: SquareChatMember ทั้งหมดของคุณโดยเปลี่ยน 5 notificationForMessage}` เหมือนที่ `df6.b.p()` ของแอปสร้าง |
| เชิญเพื่อนเข้าห้อง | `squareInviteChat` | `inviteIntoSquareChat` | `{1: [MID เพื่อน], 2: MID ห้อง}` ไม่เกิน 20 คน ทุกคนต้องเป็นเพื่อนที่มองเห็น |
| ลบห้อง (แอดมิน) | `squareDeleteChat` | `getSquareChat` แล้ว `deleteSquareChat` | `{2: MID ห้อง, 3: squareChatRevision}` ปฏิเสธห้องหลัก (type 4, SQUARE_DEFAULT) |
| ลบ OpenChat (แอดมิน) | `squareDelete` | `getSquare` แล้ว `deleteSquare` | `{2: MID ของ OpenChat, 3: revision}` ปฏิเสธถ้าบทบาทของคุณไม่ใช่ ADMIN (1) |
| รายงานข้อความ สมาชิก ห้อง หรือ OpenChat | `squareReport` | `reportSquareMessage`, `reportSquareMember`, `reportSquareChat`, `reportSquare` | ReportType 1 โฆษณา, 2 การคุกคามทางเพศ, 3 การคุกคาม, 4 อื่นๆ, 5 เนื้อหาไม่เกี่ยวข้อง, 6 การแอบอ้าง, 7 การหลอกลวง |

worker ทำงานเฉพาะกับห้องในรายการแชต OpenChat ที่เปิดแล้ว ข้อความในห้องที่เปิดอยู่ และเพื่อนในรายชื่อ ใน UI คลิกขวาที่ห้องเพื่อปิดเสียง หน้าข้อมูล OpenChat มี **Invite friends**, **Report OpenChat…** และสำหรับแอดมินมี **Delete room…** กับ **Delete OpenChat…** ที่ต้องยืนยันก่อน หน้าสมาชิกมี **Report…** สำหรับสมาชิกที่เลือก และเมนูข้อความใน OpenChat มี **Report…** การเชิญใช้ตัวเลือกเพื่อนของกลุ่ม (`ui_groups_invite_openchat()`)

### เธรดตอบกลับใน OpenChat

SquareMessage ของข้อความมี `threadInfo` (ฟิลด์ 6: `1 chatThreadMid`, `2 threadRoot`) `format_square_message()` ใส่ `threadMid` ในแถวประวัติที่เป็นข้อความต้นเธรด และ worker จำเธรดเหล่านั้นของห้องไว้ (`remember_threads()`) ในห้อง OpenChat เมนูข้อความมี **Reply in thread** สำหรับข้อความที่ยังไม่มีเธรด `squareThreadMid` เรียก `getSquareThreadMid` `{1: MID ห้อง, 2: รหัสข้อความ}` เพื่อขอเธรด ข้อความต้องอยู่ในห้องที่เปิดอยู่

`squareThread` → `line_square_thread()` อ่านเธรดแบบเดียวกับ `SquareRemoteDataSourceImpl` ของแอป: `getSquareThread` `{1: threadMid, 2: includeRootMessage true}` สำหรับตัวเธรด (state 1 ALIVE, 2 DELETED; `readOnlyAt`) สมาชิกภาพของคุณในเธรด (1 JOINED = ติดตาม) และข้อความต้นเธรด จากนั้นอ่านคำตอบด้วยคำขอ `fetchSquareChatEvents` ของห้องโดยเพิ่ม `9: threadMid` หน้าที่เก่ากว่าใช้ continuation token ที่ worker เก็บไว้ต่อเธรด การเปิดเธรดยังส่ง `markThreadsAsRead` `{1: MID ห้อง}` ด้วย `squareThreadSend` ส่งคำตอบแบบข้อความด้วย `sendSquareThreadMessage` `{1: reqSeq, 2: MID ห้อง, 3: threadMid, 4: SquareMessage {1: Message, 3: fromType SQUARE (3)}}` โดยใช้ `reserve_sequence()` ใหม่ `squareThreadFollow` เรียก `joinSquareThread` หรือ `leaveSquareThread` `{1: MID ห้อง, 2: threadMid}` worker รับเฉพาะเธรดที่เห็นแล้วในห้องนั้น

หน้าเธรดแสดงข้อความต้นเธรด คำตอบ (เก่าสุดอยู่บน และเห็นอันล่าสุด) **Older replies** ช่องตอบ และ **Follow** / **Unfollow** เธรดที่ถูกลบหรือเลย `readOnlyAt` แล้วตอบไม่ได้ คำตอบเป็นข้อความเท่านั้น และหน้านี้ไม่อัปเดตเอง ให้เปิดใหม่เพื่อดูคำตอบใหม่

### โพสต์ของสมาชิกและสิทธิ์ใน OpenChat

**ซ่อนโพสต์** การ์ดโปรไฟล์ของสมาชิก OpenChat (`line_square_member_card()`, `getSquareMember`) รายงาน `contentsHidden` จาก GetSquareMemberResponse ฟิลด์ 4 (ContentsAttribute 1 NONE, 2 CONTENTS_HIDDEN) ปุ่ม **Hide posts** / **Show posts** บนการ์ดเรียก `squareHideMember` → `hideSquareMemberContents` หรือ `unhideSquareMemberContents` `{1: MID สมาชิก}` worker รับเฉพาะสมาชิกที่เพิ่งเปิดการ์ด

**สิทธิ์** หน้าข้อมูล OpenChat ของแอดมินมี **Permissions…** แสดงสิทธิ์ห้าข้อที่หน้าตั้งค่าของ LINE เอง (`SquareManageAuthoritySettingsFragment`) มีให้ พร้อมบทบาทที่หน้านั้นอนุญาต:

| สิทธิ์ | ฟิลด์ SquareAuthority | Attribute | บทบาท |
| --- | --- | --- | --- |
| สร้างห้อง | 6 createOpenSquareChat | 5 | แอดมิน, ผู้ช่วยแอดมิน |
| เปลี่ยนจำนวนสมาชิกสูงสุดของห้อง | 13 updateMaxChatMemberCount | 11 | แอดมิน, ผู้ช่วยแอดมิน |
| สร้างโพสต์ | 5 createPost | 4 | แอดมิน, ผู้ช่วยแอดมิน, สมาชิก |
| กล่าวถึงทุกคนด้วย @All | 15 sendAllMention | 13 | แอดมิน, ผู้ช่วยแอดมิน |
| นำสมาชิกออก | 8 removeSquareMember | 7 | แอดมิน, ผู้ช่วยแอดมิน |

`squarePermissions` อ่านจาก SquareAuthority ที่ worker เก็บไว้พร้อมรายละเอียดของ OpenChat `squareUpdatePermissions` → `line_square_update_permissions()` ส่ง `updateSquareAuthority` `{2: {attribute ที่เปลี่ยน}, 3: SquareAuthority ทั้งหมดพร้อมการเปลี่ยนแปลง}` ซึ่งคง revision (ฟิลด์ 11) ไว้ แล้วเก็บ authority ที่ LINE ส่งกลับมา บทบาทเป็นค่า SquareMemberRole: 1 ADMIN, 2 CO_ADMIN, 10 MEMBER

**การออกจากห้อง** ตอนนี้ส่ง LeaveSquareChatRequest `{2: MID ห้อง, 3: sayGoodbye false, 4: squareChatMemberRevision}` โดยใช้ revision จาก SquareChatMember ฟิลด์ 3 เหมือนแอป เดิมอ่านฟิลด์ 5 (`notificationForMessage`) และส่ง `sayGoodbye` เป็น true
