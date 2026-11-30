# Media, stickers, emoji and rich content

[Index](README.md) · Previous: [Letter Sealing](letter-sealing.md) · Next: [Friends, profiles and groups](social.md)

This page covers everything that isn't plain text: encrypted attachments, profile pictures, stickers, LINE emoji, official accounts' Flex and rich messages, and albums and notes.

## Encrypted attachments

Photos, videos, audio and files live on LINE's **object storage** (OBS) at `obs.line-apps.com`. The message itself carries only a reference to the stored object and, sealed with Letter Sealing, the key to decrypt it. The code is in [`media.c`](../../src/media.c) (the flow), [`media_crypto.c`](../../src/media_crypto.c) (the cipher) and [`obs_http.c`](../../src/obs_http.c) (the HTTP calls).

### Kinds

| Kind | Content type | OBS namespace (`SID`) | Uploaded name |
| ---- | ------------ | --------------------- | ------------- |
| Image | 1 | `emi` | `<uuid>.jpg`, `.png`, `.gif` or `.webp` |
| Video | 2 | `emv` | `<uuid>.mp4` |
| Audio | 3 | `ema` | `<uuid>.m4a` |
| File | 14 | `emf` | `<uuid>.bin` |

The `e` stands for "encrypted". Old, unencrypted media live in namespace `m` under the message ID.

Limits: 64 MiB per attachment (`LINE_MEDIA_LIMIT`), 2 MiB for a preview. Images must really be JPEG, PNG, GIF or WebP: `image_format()` checks the magic bytes.

### The cipher

`line_media_encrypt()` and `line_media_decrypt()`:

1. A random 32-byte **key material** is generated per attachment.
2. **HKDF-SHA256** with no salt and the info string `"FileEncryption"` expands it to 76 bytes: a 32-byte AES key, a 32-byte HMAC key and a 12-byte nonce. The 16-byte AES-CTR counter block is the nonce followed by four zero bytes.
3. The file is encrypted with **AES-256-CTR**.
4. A 32-byte **HMAC-SHA256** tag is appended:
   - for images, audio and files, over the whole ciphertext;
   - for videos, over the concatenated **SHA-256 digests of each 128 KiB chunk** of the ciphertext. The digest list is uploaded too, so a player can verify a video piece by piece.

For a full video, the receiver checks the tag over the chunk digests. For an image, file, audio attachment or video poster, it checks the tag over the ciphertext. Letter Sealing v2 authenticates the message type used to choose the check. Legacy v1 supports text only. The receiver compares tags in constant time before decrypting and checks the original byte count when the message supplies `FILE_SIZE`.

Video posters share the video's MAC key. A poster whose ciphertext is a multiple of 32 bytes could also be a list of SHA-256 digests. Avernella omits that thumbnail. The full video can still be opened.

### Sending an attachment

`send_attachment_bytes()` does these steps, in this order:

0. **Prepare a video.** Any video the desktop can name goes as a video message (content type 2): `.mp4`, `.mov`, `.mkv`, `.webm`, `.avi` and the rest. When **Send** is pressed, `line_video_prepare()` in [`video_poster.c`](../../src/video_poster.c) runs on a `line-poster` thread. It reads the clip with `ffprobe` from a passed descriptor, so no file name is ever read as an FFmpeg protocol URL. Every clip is then written anew as the MP4 that LINE for Android itself sends when the server sets no other limits (`l97.a` and `f87.l` in LINE 26.19.0, see [analysis/video-messages.md](../../analysis/video-messages.md)). That MP4 has one 8-bit H.264 track of at most 960 × 540 pixels, landscape or portrait, 30 frames per second and 1.2 Mbit/s, in Baseline at level 3.1, with square pixels, a phone clip's rotation already applied and a key frame every second. Its sound is AAC with at most two channels and 48 kHz, or there is none, and its `moov` index comes first. A clip already within those limits (H.264 Baseline, Main or High up to level 4.1, 4:2:0, SDR, not rotated, AAC sound) is only copied into the new MP4, whatever its container. Everything else (larger or faster pictures, a rotated phone clip, HEVC, AV1, VP9, MPEG-4 Part 2, Opus or MP3 sound) is converted to H.264 and 96 kbit/s AAC with libx264, NVENC or OpenH264, whichever FFmpeg has, at a bitrate that also keeps a long clip within 64 MiB. HDR (PQ or HLG) is tone-mapped to BT.709 when FFmpeg has the `zscale` and `tonemap` filters, and only tagged as BT.709 when it does not. The new MP4 carries no metadata, such as where a phone recorded it, and is deleted once sent. Some recorders leave an empty track in an MP4 (no time scale, no samples, no sample description, as a sound track that never got any sound), and FFmpeg and libmpv then refuse the whole file. When FFmpeg cannot read a clip, `line_video_repair()` copies it without such tracks: only the `moov` index is rebuilt, the media data is copied in the kernel with `copy_file_range()`, and when `moov` comes before the media data the remaining tracks' chunk offsets move by the bytes removed. The copy is sent, and **Play preview** plays it too; the original file is never changed. The dialog shows "Converting the video… (N%)". `line_video_poster()` then picks a representative frame from the first second or so and writes a JPEG at most 640 pixels wide, which travels base64 in the request's `poster`. The worker checks the codecs again (`h264_video_info()`); a clip FFmpeg cannot prepare, or one without a poster, goes as a file (content type 14) under its own name. **Send as file** sends the original bytes. When the worker still sends a video as a file, its reply carries `sentAsFile` and the status line says "LINE would not play this video, so it went as a file."

1. **Validate** the chat (a user or group) and the kind, and read the file (`read_attachment()`).
2. **Make the key material**, and the sealed payload `{"keyMaterial": "<base64>", "fileName": "<name>"}`. The file name is included for files only.
3. **Seal the payload first** with `line_seal_payload(chat, content type, payload)`. This negotiates the recipient's key *before* any bytes go to OBS. If the contact can't receive Letter Sealing v2, nothing is uploaded.
4. **Encrypt** the file. Videos also produce the chunk-digest list.
5. **Get an OBS token**: `acquireEncryptedAccessToken` on `/S4` with `{2: 2}`. The reply is a string `"<lifetime seconds>\x1e<token>\x1e…"`. `line_obs_token()` caches it in `s->obs_token` until it expires. It is never saved to disk.
6. **Upload** the ciphertext: `POST https://obs.line-apps.com/r/talk/<sid>/reqid-<uuid>` with headers
   - `x-line-access: <OBS token>`
   - `x-line-application: DESKTOPWIN…`
   - `x-obs-params: <base64 of {"type":"FILE","ver":"2.0","name":"<uploaded name>","range":"bytes 0-<n-1>/<n>"}>`
   - `Content-Type: video/mp4` for the video of a video message, `application/octet-stream` for everything else. LINE's apps stream a video from OBS and give up on one stored as an anonymous octet stream.

   The response header `x-obs-oid` gives the real object ID (`OID`).
7. **Upload the side objects.** For images, the **preview at `<OID>__ud-preview` is the same ciphertext as the original**, so no second plaintext shares its key stream. For videos, the poster JPEG is encrypted with the message's own key material and uploaded at `<OID>__ud-preview`, and the digest list at `<OID>__ud-hash`. LINE's clients decrypt a video poster with the message key, as Avernella does when it receives one ([Downloading](#downloading)), so the poster has to share the video's key stream. LINE's servers, which hold both ciphertexts but not the key, could combine them: the poster is then as exposed as the start of the video, which in a camera clip is mostly compressed picture data. That is the protocol's own design; a video without a poster shows as broken on the recipient's phone.
8. **Send the message** with `line_send_sealed()`, content type 1, 2, 3 or 14, the five chunks from step 3, and metadata:

   | Key | Value |
   | --- | ----- |
   | `SID`, `OID` | Where the object is |
   | `FILE_SIZE` | Plaintext size in bytes |
   | `DURATION` | Video length in milliseconds, read from the MP4 header (`video_duration()`) |
   | `MEDIA_CONTENT_INFO` | Images only: JSON `{"category":"original","fileSize":…,"extension":"…","width":…,"height":…,"animated":…}`. A video message carries none, as the LINE app's don't |
   | `e2eeMark`, `contentType` | Videos: `"2"` and `"2"`, as the LINE app marks an encrypted video |
   | `e2eeVersion` | `"2"` |

Uploading doesn't give anyone access. Recipients can find and decrypt the object only after `sendMessage` delivers its location and key.

File cards show the attachment name and the size provided by LINE. Select **Save attachment** to choose where to write it in the desktop's save dialog. Use **Send as file** in the preview to send a photo or clip in its original format as a general attachment. Other documents and archives go through that route automatically.

### Downloading

`line_download_attachment()` (and `line_download_image()`, `line_download_video_preview()`):

1. Open the sealed payload with `line_open_payload()` to get `keyMaterial` (exactly 44 base64 characters) and, for files, `fileName`.
2. Check the metadata's `SID` matches the content type.
3. `GET https://obs.line-apps.com/r/talk/<sid>/<oid>` with the OBS token and an `x-talk-meta` header: the base64 of `{"message": "<base64 of a Thrift Binary Message struct {4: message ID, 27: empty list}>"}` (`download_header()`). It tells OBS which message the request is for.
4. Verify the size and tag, then decrypt (`line_media_decrypt()`).

Video posters come from `<sid>/<oid>/ud-preview` (falling back to `<oid>__ud-preview`), with a 6-second timeout. Legacy unencrypted media use `m/<message ID>` and `/preview`.

An image message from an official account often isn't stored in OBS at all. Its metadata carries `DOWNLOAD_URL` (the picture) and `PREVIEW_URL` (a smaller copy), and asking OBS for `m/<message ID>` returns 404. LINE's phone app loads the thumbnail from `PREVIEW_URL` and the picture from `DOWNLOAD_URL` when they are set. `line_hosted_image_url()` picks the first of the two that passes the [arbitrary-host policy](#pictures-from-arbitrary-hosts), and the worker fetches it with `line_flex_image_download()` for both the thumbnail and **Save**.

If OBS rejects the token (`LINE_OBS_UNAUTHORIZED`), the worker forgets it and tries once more with a new one, as LINE's own OBS client does. A 429 or 503 starts that host's cooldown, and requests to it fail locally until it passes (see [Protocol basics](protocol-basics.md#rate-limits)).

### Getting bytes to the window

Downloaded bytes reach the UI as a [media lease](architecture.md#large-data-media-leases): a sealed memfd the UI opens through `/proc/<worker>/fd/<n>`. The worker methods are:

| Method | Returns |
| ------ | ------- |
| `photo` | A full image (or a sticker picture, for sticker messages) |
| `videoPoster` | A video's preview picture |
| `openVideo` | The whole video, for the in-app player |
| `saveFile` | Writes the attachment to a path the user chose, atomically (`line_save_media()`) |

### Full-window photo viewer

Open a photo to see it at the size of the window. Scroll over the image to zoom around the pointer, then drag to inspect an enlarged area. The floating toolbar provides zoom, fit or actual size, quarter-turn rotation and saving the original. Use **Left** and **Right** or the side arrows to move between photos in the current history page. **Esc** or a click in the backdrop closes the viewer. Reduced Motion applies zoom changes immediately. The anchor and edge calculations adapt Telegram Desktop’s GPL media overlay. [Upstream implementation](https://github.com/telegramdesktop/tdesktop/blob/fca0d08b6852df2195e11db91f7a4e3be2cbc4a4/Telegram/SourceFiles/media/view/media_view_overlay_widget.cpp#L7871)

### Forwarding

`line_forward_attachment()` downloads and decrypts the original, then sends it as a new attachment with a **fresh key** for the destination chat. Keys are never reused between chats.

## Profile pictures

Avatars are public. A contact's profile carries a picture path such as `/0h…`. `line_avatar_download()` fetches `https://profile.line-scdn.net<path>` anonymously (at most 2 MiB) on the worker's image thread, and the UI requests it with `avatar`.

Changing your own picture (`updateMyPicture`, [`profile_image.c`](../../src/profile_image.c)):

1. `line_profile_jpeg()` decodes JPEG, PNG or WebP (up to 20 MiB). JPEG files are reduced in libjpeg-turbo's decoder first, for speed.
2. It crops the centered square and scales it to 640 × 640 by area averaging. Transparent pixels become white.
3. It encodes a baseline JPEG.
4. `line_obs_upload_profile()` posts it to `https://obs.line-apps.com/r/talk/p/<your MID>` with `x-obs-params` `{"name":"profile.jpg","quality":"100","type":"image","ver":"2.0"}`. OBS updates the profile itself; there is no separate RPC.

## Stickers

[`stickers.c`](../../src/stickers.c). Stickers are shop products. You can send only stickers your account owns.

**The catalog** (`stickerCatalog`, `line_sticker_catalog()`): `getOwnedProductSummaries` on `/TSHOP4`, paged by offset, with the shop type and a locale built from your language and region (`shop_request()`). Each summary gives the package ID, version, name, kind and the ranges of sticker IDs. The catalog is cached in memory for a while and cleared if a send fails with code 32 (USER_NOT_STICKER_OWNER). ShopException codes are a separate namespace, so `s->service_code` is reset afterwards.

**Kinds and artwork:**

| Kind | `STKOPT` | Picture file |
| ---- | -------- | ------------ |
| STATIC | — | `sticker.png` |
| ANIMATION | `A` | `sticker_animation.png` (animated PNG) |
| SOUND | `S` | `sticker.png` |
| ANIMATION_SOUND | `AS` | `sticker_animation.png` |
| POPUP | `P` | `sticker_popup.png` |
| POPUP_SOUND | `PS` | `sticker_popup.png` |

Artwork URLs are `https://stickershop.line-scdn.net/stickershop/v1/sticker/<id>/android/<file>`, or `…/v2/sticker/<id>/<hash>/android/<file>` when the pack has a hash. `line_sticker_fetch()` accepts only URLs under that origin. Click a sound sticker to play its M4A clip. The player uses only the supplied file descriptor and disables MOV external track references.

**Sending** (`sendSticker`, `line_send_sticker()`): `sendMessage` with content type 7, **no encryption** and metadata `STKID`, `STKPKGID`, `STKVER`, `STKTXT` (the pack name), `STKOPT` and `STKHASH` when they apply. A reply adds the usual fields 21, 22 and 24.

**Receiving:** `line_sticker_message_asset()` builds the artwork URL from a received message's metadata.

### Free sticker packs

Open a sticker pack link (`https://line.me/S/sticker/<id>`, `https://store.line.me/stickershop/product/<id>` or `line://shop/sticker/detail/<id>`) and Avernella asks LINE about the pack with `stickerProduct` → `line_sticker_product()`: `getProductV2` on `/TSHOP4` with `{2: {1: 1 (STICKER), 2: product ID}}`. ProductDetail gives 11 name, 12 author, 31 owned, 51 onSale, 54 availableForMyself and 62 price. A pack you don't own that is on sale, available to you and priced `"0"` counts as free; the worker remembers it, and only such a pack can be ordered.

After you confirm in a dialog, `stickerGetFree` → `line_sticker_get_free()` reads your region from `getProfile` (field 12) and calls `placePurchaseOrderForFreeProduct` on `/TSHOP4` with the PurchaseOrder the app's `x06.f.i()` builds: `{1: "stickershop", 2: product ID, 5: your MID, 11: {1: "NLC", 2: "0", 3: "0"}, 12: false, 21: {1: language, 2: region}, 31: {}}`. The language follows the app's `util.r0.a()`: the bare code (`th`), except `zh_TW`, `zh_CN`, `zh_HK`, Portuguese with its country, and `es_ES`. LINE decides whether the order goes through; any refusal is shown as is. The sticker catalog reloads afterwards. Paid packs are not offered: buy them in LINE on your phone.

## LINE emoji

[`emoji.c`](../../src/emoji.c). LINE emoji (*sticons*) are small pictures inside text, identified by a **product ID** (24 lowercase hex digits) and an **item ID** (three decimal digits, `001` and up). `line_emoji_id_valid()` checks both forms before they go anywhere near a URL.

**The catalog** (`emojiCatalog`, `line_emoji_catalog_page()`) merges two sources:

1. **The offline index** `emoji_pack_index.inc`: the 45 public packs from LINE's published emoji list, with product IDs, names, versions and item counts (9,175 items in total).
2. **Owned packs**: `getOwnedProductSummaries` on `/TSHOP4` with shop type `"sticonshop"`, 100 per page, stopping on an empty or repeated page.

For a pack's real item list and labels, it fetches the pack manifest at `https://stickershop.line-scdn.net/sticonshop/v1/product/<product>/android/meta.json`. The client accepts one complete UTF-8 JSON document and checks that its full product ID matches the requested pack. Pages of the catalog are returned to the picker with `{productId, emojiId, label, pack, version, resourceType}` entries, and search matches pack names, item numbers and loaded labels.

**Pictures:** `https://stickershop.line-scdn.net/sticonshop/v1/sticon/<product>/android/<item>.png` for the still image, and `<item>_animation.png` for the animated PNG. When the animation returns 404, the still is used. The UI asks with `emoji` (with `resourceType: "ANIMATION"` for animated ones).

**In messages:** see [Messages: LINE emoji in text](messaging.md#line-emoji-in-text).

## Flex Messages

Official accounts send cards described in JSON: bubbles and carousels made of boxes, text, images, icons, buttons, separators and spacers, each with optional actions. See [LINE's Flex Message reference](https://developers.line.biz/en/docs/messaging-api/flex-message-elements/).

- **Reading:** content type 22 with the card in `FLEX_JSON` (at most 64 KiB, limited nesting) and `ALT_TEXT`. The worker's `add_flex()` in `messaging.c` validates it and passes it to the UI.
- **Drawing:** [`ui_flex.c`](../../src/ui_flex.c) builds a layout tree, measures it to the chat width (carousels wrap) and paints it. If a card can't be drawn, the alternative text is shown.
- **Actions:** `line_flex_link_allowed()` in [`flex_asset.c`](../../src/flex_asset.c) accepts HTTPS links, LIFF links and `line://` links. They open through [the in-app browser](liff.md). Postback buttons call `sendPostback` ([messaging](messaging.md#postback-buttons)).

## Rich messages

Rich messages are LINE's **imagemap**: one picture with tappable areas, possibly with several scenes. They are content type 17. [`rich_message.c`](../../src/rich_message.c) reads the same markup LINE for Android reads.

Metadata keys (or the same with a `RICH_` prefix): `DOWNLOAD_URL` (the base picture), `ALT_TEXT`, and `MARKUP_JSON`:

```
canvas  {width, height, initialScene}
images  {name: {x, y, w, h, imageUrl?}}      regions of the base picture
actions {name: {type, text, params}}         web, postback, sendMessage, clipboard, transition, app
scenes  {name: {draws: [{x, y, w, h, image}],
                listeners: [{type: "touch", params: [x, y, w, h], action}],
                video}}
```

`line_rich_parse()` validates all of it and returns a compact layout for the UI:

```
{w, h, scene, scenes: {name: {draws: [{x, y, w, h, url, sx, sy, sw, sh, whole}],
                              areas: [{x, y, w, h, kind, value, label}]}}}
```

where an area's `kind` is `link` (an HTTPS URL), `message` (text to send as you), `copy` (text to copy) or `scene` (switch to another scene, locally). The base picture is requested at `DOWNLOAD_URL/700` (`LINE_RICH_IMAGE_WIDTH`), LINE's imagemap convention, and the downloader falls back to the plain `DOWNLOAD_URL` when the object store rejects the width. Anything malformed shows the alternative text instead.

## Pictures from arbitrary hosts

Flex and rich-message artwork can come from **any HTTPS host** the sender chooses, as on the phone. That means the sender's server sees your IP address. `line_flex_image_download()` in [`flex_asset.c`](../../src/flex_asset.c) keeps the risk small:

- HTTPS only. Requests carry no cookies or credentials.
- A custom socket callback (`asset_socket()`) checks the resolved address and refuses private, loopback, link-local and other non-public IPv4 and IPv6 addresses, so a message can't make the client probe your local network. For IPv6 only global unicast (2000::/3) passes, minus the IANA special-purpose blocks inside it: 2001::/23 (Teredo, benchmarking and other protocol assignments), 2001:db8::/32 and 3fff::/20 (documentation) and 2002::/16 (6to4).
- Redirects are followed only to other allowed HTTPS URLs.
- Only JPEG, PNG or WebP is accepted, up to 64 MiB, a limit that only guards against a server that never stops sending.
- A host that answers 429 or 503 gets no further request until its `Retry-After` passes, and the imagemap plain-URL fallback is skipped.
- `LINE_DEBUG_MEDIA=1` reports the failure stage, attempt number, curl code, HTTP status and bytes received. Image addresses and server-supplied text stay out of these logs.

## Albums, notes and polls

[`shared_content.c`](../../src/shared_content.c). These aren't Thrift services but REST endpoints on `legy.line-apps.com`, authorized by a **channel token**:

1. `approveChannelAndIssueChannelToken` on `/CH4` with `{1: channel ID}`, where the channel is `1375220249` for albums and `1341209850` for notes. Reply field 5 is the token, cached per session.
2. Requests carry `x-line-access`, `x-line-channeltoken`, `x-line-mid` (your MID, or the chat for album requests), `x-line-chat-id` or `x-line-album`, and `x-lhm` with the logical HTTP method.

| Worker method | Endpoint |
| ------------- | -------- |
| `sharedList` (albums) | `GET /ext/album/moa/v2/albums?cursor=…&orderBy=createTimeDesc` |
| `sharedPhotos` | `GET /ext/album/api/v6/albums/<album>/photos?cursor=…&pageSize=50&orderBy=createTimeDesc&include=all` |
| `sharedPhoto` | `GET /oa/r/album/a/<photo>`, a picture returned as a media lease |
| `sharedList` (notes) | `GET /ext/note/nt/api/v57/post/list.json?homeId=<chat>&sourceType=TALKROOM` |
| `sharedPost` | `POST /ext/note/nt/api/v57/post/create.json?homeId=<chat>&sourceType=TALKROOM` |
| poll search | `/mh/api/v46/search/note.json` |

The client can browse albums and open photos, read and post text notes, and list the polls notes refer to. Managing albums, editing notes and voting aren't implemented yet.
