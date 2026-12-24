# Update files and messages (proposal)

**Status:** proposal, not part of `SPEC.md` yet. The code for the file is in `common/eta_update.h`; the messages are not in `eta_proto.h` yet.

## The file

`<system>-<version>.update`: a header of 180 bytes, then the system file. Nothing follows it: the file is exactly 180 + length bytes.

| Offset | Size | Field |
|---|---|---|
| 0 | 8 | magic `ETAUPD`, `0x00`, then the format version `0x01` |
| 8 | 16 | system, for example `beta-os`: `a`–`z`, `0`–`9` and `-` inside, padded with zeros, at most 15 characters |
| 24 | 16 | board, written the same way |
| 40 | 32 | version, padded with zeros, at most 31 characters |
| 72 | 4 | length of the system file, little-endian, not 0 |
| 76 | 32 | SHA-256 of the system file |
| 108 | 8 | which key: the first 8 bytes of the public key |
| 116 | 64 | Ed25519 signature (RFC 8032) over bytes 0–115 |

- **Versions:** `1.3.0` or `1.3.0-beta.1`: a word of `a`–`z`, a dot and a number. No leading zeros, at most 9 digits. A pre-release is older than its release; `beta.10` is newer than `beta.9`; words go by the alphabet.
- **Another layout** gets another format version, and older receivers refuse it.
- **Making one:** `tools/eta-mkupdate.c`.

## Proposed for SPEC.md, revision 1.17

Free on 2026-12-24, on `main` and on every branch. Taken but not merged: revision 1.13 and tag `0x26` (pull request 1), revision 1.16 (pull request 6).

### 6.3 Tags

| Tag | Name | Value | Kind |
|---|---|---|---|
| `0x27` | SYSTEM | UTF-8: the system the receiver runs, a space and its version: `beta-os 1.2.0` | single |
| `0x28` | UPDATE_STEP | 1 byte: 1 = begin, 2 = piece, 3 = end, 4 = keep | single |
| `0x29` | UPDATE_HEADER | 180 bytes: the header of the update file | single |
| `0x2A` | UPDATE_PLACE | 4 bytes: a place in the system file, in bytes from its start | single |
| `0x2B` | UPDATE_DATA | bytes of the system file | list |
| `0x2C` | UPDATE_RESULT | 2 bytes: state, then the reason (0 unless refused) | single |

### 7.1 and 7.2 Messages

| Type | Name | From → to | Required | Optional |
|---|---|---|---|---|
| `0x19` | UPDATE | sender → receiver | UPDATE_STEP; begin and end: UPDATE_HEADER; piece: UPDATE_PLACE, UPDATE_DATA; keep: SYSTEM | — |
| `0x1A` | UPDATE_STATE | receiver → sender | UPDATE_RESULT; while receiving: UPDATE_PLACE | — |

CAPS gains the optional SYSTEM. A receiver without it can't be updated: the sender MUST NOT send it UPDATE, and tells the user to write the card by hand.

| State | | Reason (`ETA_UPD_E…`) | |
|---|---|---|---|
| 1 | receiving; UPDATE_PLACE is the next place wanted | 1 HEADER, 2 KEY, 3 SIGNATURE | not ours, or damaged |
| 2 | writing and checking the card | 4 SYSTEM, 5 BOARD, 6 OLDER, 7 SIZE | not for this receiver |
| 3 | written; the receiver restarts to try it | 8 DATA, 12 WRITE | the data or the card is bad |
| 4 | kept | 9 TRIAL, 10 BUSY | not now |
| 5 | refused, and why | 11 NOTBEGUN | nothing begun, or given up; nothing to keep |

### 7.5 Updating a receiver

- **Who:** a paired sender. UPDATE from anyone else MUST be ignored, without an answer.
- **One question, one answer:** every UPDATE gets one UPDATE_STATE, sent only to its sender. The sender waits for it before the next step, and repeats the step after 200 ms without one. After 10 s without any answer it tells the user.
- **Begin:** the receiver checks in this order, the cheap things first: itself on trial; a stream open, or another peer updating; the form of the header; the signature; system, board, version and size. It MUST NOT check more than one signature per second (BUSY). Nothing is stored before all of it passes.
- **Piece:** 1 to 1,275 bytes in UPDATE_DATA fields of up to 255, joined in order (`eta_tlv_join`), at most 1,302 bytes in all; less when MAX_PACKET is smaller. Only a piece at exactly the place wanted, that ends within the length in the header, is stored. Any other (repeated, early, overlapping, too long) is dropped whole. Both get the next place wanted, so the sender always goes on from the answer.
- **End:** only when the place wanted is the length, else the answer is "receiving". Then "writing" until the card is written and read back, and "written" or "refused". Repeating "end" asks again and starts nothing twice. After "written" the receiver goes on answering for 1 s, then restarts. When that answer is lost, the new version in CAPS says the same.
- **Carrying on:** "begin" with the same 180 bytes, from the same or another paired peer, gives the place wanted, not 0, as long as the receiver has the pieces: after a pause, a give-up or a restart of its program. Another header starts from 0. A stream opened after a give-up MAY free them.
- **One computer at a time:** from "begin" to "written", refused or given up, the update belongs to that peer, by DEVICE_ID, so also after it restarts or moves. Others get BUSY.
- **Giving up:** 10 s without a new piece while "receiving". A repeated or misplaced piece doesn't count; "begin" with the same header does. This clock doesn't run while "writing".
- **No music meanwhile:** OPEN gets ERROR `BUSY` (`0x0007`), also with TAKEOVER, which senders of any revision already handle. STATUS, HELLO and PROBE go on as always.
- **Keep:** SYSTEM names the version to keep. If it is the running one, the receiver makes it the usual one, if it isn't yet, and answers "kept", every time it is asked. Otherwise it refuses with NOTBEGUN and changes nothing.
- **The sender** MUST NOT switch to another receiver (Section 11.5) between "begin" and "kept". It sends "keep" once CAPS has the new SYSTEM and, if there was a DAC before, a DAC again.

### 14 Security

- Until the signature is checked, every byte is hostile: SYSTEM, header and pieces. Pairing doesn't help: a receiver pairs with whoever asks first, and addresses can be copied. No text or length from a header may be shown, stored or used before `eta_update_verify` passes, and then only its result, never the bytes again.
- The signature covers the header; the pieces are only trusted once the SHA-256 of what is on the card is the one in the header. Whoever writes the card MUST check the signature itself, and not rely on the network program.
- A sender checks `SYSTEM` with `eta_system_parse` before it shows it.

## Weak points in the design

Not changed here; for the owner and the sessions concerned.

1. **Old signed versions.** Anyone the Pi is paired with can install any signed version newer than the running one, also a pre-release that was withdrawn, and nothing can take a signature back. Ways out: sign pre-releases with a key that normal cards don't know, or let a Pi on a release refuse pre-releases unless told otherwise on the Pi.
2. **A version that is too high locks everyone out.** One signed `999.0.0`, by mistake or with a stolen key, and those Pis refuse every later update until the card is written by hand. The signing step should refuse a jump that isn't expected.
3. **The spare key doesn't stop a stolen one.** Cards accept both until an update without the stolen key arrives, and the thief can be first.
4. **"Keep" isn't proof.** It isn't signed: any paired computer can send it, so it can make a bad system permanent. It shows that the network works, not that music plays.
5. **Reading back may not read the card.** Linux and FreeBSD can answer from memory what was just written. The read must go past that cache, or the check proves nothing about the card.
6. **Blocking.** A paired computer that sends one byte every 9 s keeps the music off for as long as it likes. A limit for the whole update (10 minutes, say) would end that, at the cost of very slow networks.
7. **Lyte's variants.** Its tags `v1.1.1-red-beta` and `v1.1.1-pi2aes-beta` aren't versions that can be put in order. If those are different systems for different DAC boards, that belongs in the board field, so a release may need several update files, and each Pi must know its own board exactly.
8. **Piece count.** With pieces that fit every link, 9 MB is about 7,100 pieces, not 6,500.
