# One-to-one call records

Chats show a call record (Message content type 6, CALL) after every one-to-one call: "Voice call · 0:42", "Video call · Busy" and so on. This page records who creates that message. Evidence comes from LINE for Android 26.19 (jadx output and `libandromeda.so`), LINEJS 3.6.5, and the Liney 0.1.36 desktop client. No personal data is included.

## The client never sends the record

- **LINE for Android.** The metadata keys of a call record are declared in the content-metadata key enum `eh8.b$b`: `SESSION_ID`, `DURATION` (`voipDuration`), `RESULT` (`voipResult`), `TYPE` (`voipType`), `PHONE`, `GC_EVT_TYPE`, `GC_MEDIA_TYPE` and `GC_CHAT_MID`. The only users are readers: `me8.u` (message-to-model conversion), `n35.c` (the list of keys kept on copy) and `rd8.b` (group-call events). Every use of `ContentType.CALL` (`jm8.p7.CALL`, `ee6.b.CALL`) maps or renders a received message. No code path builds a CALL message for `sendMessage`.
- **No call-log RPC.** The Thrift method names in the app include `acquireCallRoute` and `acquireGroupCallRoute`, but nothing that reports a finished call to the talk server.
- **Liney.** `engine/call-history.ts` only parses records (`parseCallHistory()`, with a fallback for the old text form "Call history : N millisecs, Result: X"). Its call manager (`engine/call-manager.ts`) ends a call with the LINEJS Cassini `rel_req` and creates no message.
- **LINEJS.** The PLANET transport sends `cc_rel_req` on hang-up and nothing else.

So LINE's server creates the record from the call. A record for a call the other person placed belongs to that person: it reaches us as RECEIVE_MESSAGE (26). A record for a call we placed would reach us as SEND_MESSAGE (25) from our own MID. Avernella already handles both in `message_operation()` (`main.c`) and draws them with `call_record()` (`messaging.c`).

## Cassini messages around a call

Field lists from the protobuf-c descriptors in `libandromeda.so` (26.16/26.19):

| Message | Fields |
| ------- | ------ |
| `cc_setup_req` | 1 initiator, 2 responder, 3 i_zone, 4 r_zone, 5 ua, 6 dev_id, 7 comm_type_flags, 8 capas (repeated), 9 offer, 10 credential, 11 fake_call, 12 svc_key, 13 crt, 14 net_type, 21 stid, 22 ccp, 23 ue_data, 24 ue_data_comp_type, 25 features (repeated), 26 voip_stat_eligible, 51 svc_id, 52 tgt_svc_id, 53 req_rec, 54 app_svr_data_id, 101 ue_public_addr, 102 i_visited_zone, 103 r_token, 104 i_mercury_ip, 105 path_check, 106 i_mercury_ipv6, 107 r_gcall_zone, 151 inter_domain, 152 app_svr_data |
| `cc_rel_req` | 1 rel_code, 2 rel_phrase, 3 releaser, 4 comm_media_flags, 5 user_rel_code, 6 data_svcs (repeated), 7 last_ka_ts (sfixed64), 51 room_destroy, 101 dev_id |
| `cc_rel_rsp` | 1 result, 2 rel_code, 3 rel_phrase |
| `cc_rel_rpt` | 1–7 as `cc_rel_req`, 51 room_destroy, 151 svc_id, 152 tgt_svc_id, 153 inter_domain |
| `cc_crel_rpt` | 1 rel_code, 2 rel_phrase, 3 releaser, 4 comm_media_flags, 151 svc_id, 152 tgt_svc_id, 153 inter_domain |

`pln_cassini_send_setup` (`0x6bce88`) fills these in this order: comm_type_flags, offer, fake_call, svc_key, crt (only when set), ccp (from string config 314), initiator, responder, both zones, ua, dev_id, net_type, capas, req_rec, voip_stat_eligible (when given), path_check = 0, then stid, svc_id, tgt_svc_id and app_svr_data_id only when non-empty.

- `req_rec` comes from a byte in the call object (offset `0x2a8b`). An accepted call copies it from the accept parameters (`jup_call_accept_call`). It looks like a recording request, not a history switch.
- `svc_id`, `tgt_svc_id` and `app_svr_data_id` are copied into the PLANET session by `pln_cassini_mgr_create_cassini` from the session-creation parameters. They also appear in `cc_participate_req`. The Java side has a receiver for them only in LiveTalk (`receiveAppServerDataEvent`). No evidence shows a one-to-one freecall setting them.
- The Java `SessionParam` passes `commParam` (the route's communication config), `voipStatEligibility` (default INELIGIBLE), media, network, protocol, `regAppType` and tone settings. The native config table that reads `commParam` has no key about records or history.

## What is still open

Records are missing only for calls Avernella places. Calls the other person places, including ones Avernella answers or reports busy, get their record. So the server decides from the caller's side of the call, but the data above doesn't show which input it uses. Candidates to try in live calls, one at a time:

1. **The PLANET user agent.** LINEJS always sends user-agent field 7 (`app_release_info`, for example `ANDROID\t26.6.2\tAndroid OS\t16`) and field 5 (app version). Avernella sent only fields 1–3. *Applied:* `call_user_agent()` now sends `WINDOWS`, the OS version, `DESKTOPWIN`, the app version and, in field 7, the `x-line-application` value, all from the `LINE_APP_*` macros in `line.h`.
2. **`fromEnvInfo` in `acquireCallRoute`.** LINEJS sends `{"devname": "Windows"}` for a DESKTOPWIN device. Avernella sent `"Avernella"`. *Applied:* Avernella now sends `"Windows"`.
3. **The release.** For example, whether the relay confirms our `cc_rel_req` (message `0x2145`) before the socket closes. Not changed. With `LINE_CALL_DEBUG=1` the `line-call release` line prints `confirmed=`.

Leads 1 and 2 have not been tried in a live call yet. If the record appears with both applied, revert one at a time to find which one the server needs.

With `LINE_DEBUG_SYNC=1`, a SEND_MESSAGE (25) operation with content type 6 right after a call we placed shows that the server created the record.
