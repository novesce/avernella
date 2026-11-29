# Encrypted video messages

How LINE's apps send and open an end-to-end encrypted video (Message content type 2, `SID` `emv`), and why recipients could not open the videos Avernella sent before 2026-11-30.

## Evidence

- LINE for Android 26.19.0, the XAPK in the repository root (`base.apk`, `classes8.dex`), decompiled with jadx. In that build:
  - `b54.a` derives the file keys: HKDF-SHA256 over the message's 32-byte key material, an all-zero salt and the info string `FileEncryption`, expanded to 76 bytes: the AES key (0–31), the HMAC key (32–63) and a 12-byte nonce (64–75), which takes a 4-byte big-endian counter to make the 16-byte CTR IV.
  - `a54.f` is the verifying decryption stream. Everything but the last 32 bytes is decrypted with AES-CTR. For a video, each 128 KiB of ciphertext goes to `a54.c`, which keeps the SHA-256 digest of every chunk; when the 32-byte tag arrives, HMAC-SHA256 over the concatenated digests must equal it. For other media and a video's poster, the HMAC covers the ciphertext itself.
  - A separate download path fetches `<sid>/<oid>/ud-hash` before streaming a video, and stops when it is missing (HTTP 404).
- LINEJS 3.6.12 (`packages/linejs/base/obs/mod.ts`, `uploadMediaByE2EE`), issue #291, records what the LINE app sends with a video and what its players need: the video object uploaded under its file name with `Content-Type: video/mp4`; a `__ud-hash` object with the chunk digests of the ciphertext without its tag; a `__ud-preview` only when there is a real preview image, encrypted under the same key material with a whole-file tag; and the metadata `SID`, `OID`, `FILE_SIZE` (the ciphertext length without the tag), `e2eeVersion` `2`, `e2eeMark` `2`, `contentType` `2` and `DURATION`, with no `MEDIA_CONTENT_INFO`.
- The strings `e2eeMark` and the upload's `Content-Type` do not appear as literals in the 26.19.0 dex files searched, so those two points rest on LINEJS, not on code read here.

## What Avernella did differently

The encryption already matched: the chunked tag, the `__ud-hash` digests and `FILE_SIZE`. Three things did not:

1. The video went to OBS as `application/octet-stream`. LINE's players stream a video from OBS and give up on an anonymous octet stream.
2. The message had no `e2eeMark` or `contentType` entries. From 2026-11-29 it also carried a `MEDIA_CONTENT_INFO` like a picture's.
3. Until 2026-11-29 there was no poster, so recipients saw a broken thumbnail.

Avernella now uploads a video as `video/mp4` (`line_obs_upload_typed()` in `obs_http.c`), sends `e2eeMark` and `contentType` and no `MEDIA_CONTENT_INFO` (`send_attachment_bytes()` in `media.c`), and makes a poster frame and, where needed, an H.264 copy of any video (`line_video_prepare()` and `line_video_poster()` in `video_poster.c`). The upload name stays a random `<uuid>.mp4`, so OBS never sees local file names in plaintext; LINEJS's own default name is a generic `line.mp4`.

## Check

`make line-client-check` (`tests/line_client_check.py`) runs LINE 26.19.0's own key derivation, verifying stream and chunk digester, compiled from the XAPK, over what Avernella would upload for H.264 MP4 and MKV, VP9 WebM, MPEG-4 AVI and HEVC MOV clips. On 2026-11-30 all five passed: LINE's stream accepted each tag and decrypted each video to the MP4 that was sent, each `__ud-hash` matched LINE's digests, each poster decrypted to a JPEG, and the metadata matched the list above. A real send to a LINE account has not been part of this check.
