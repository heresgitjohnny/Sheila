# Device protocol

What the ESP32 firmware needs to send and receive. `tools/sign_in.py` is a working reference client.

All audio is 16 kHz, mono, 16-bit little-endian PCM.

## 1. Full sign-in (Cognito)

Call `https://cognito-idp.ap-southeast-2.amazonaws.com/` over HTTPS. No AWS credentials are needed.

| Step | Call | Notes |
|---|---|---|
| 1 | `InitiateAuth`, flow `CUSTOM_AUTH`, with `USERNAME`, `SRP_A` and `CHALLENGE_NAME=SRP_A` | Returns `PASSWORD_VERIFIER` |
| 2 | `RespondToAuthChallenge` `PASSWORD_VERIFIER` | Standard Cognito SRP. The password never leaves the device |
| 3 | `RespondToAuthChallenge` `SOFTWARE_TOKEN_MFA` | 6-digit code from the authenticator app |
| 4 | `CUSTOM_CHALLENGE` (voice, below) | Repeats until tokens arrive or the sign-in fails |

Each response carries a new `Session`, which the next call must send back. A session lasts 10 minutes.

`CUSTOM_CHALLENGE` parameters:

| Name | Meaning |
|---|---|
| `state` | `read`: show the digits and record. `checking`: the last clip is still being scored, so answer again without recording |
| `purpose` | `signin` (1 clip) or `enrol` (3 clips) |
| `step`, `steps` | Progress, such as 2 of 3 |
| `digits` | 8 digits for the user to read aloud |
| `uploadUrl` | `PUT` the recording here as a WAV file with the header `Content-Type: audio/wav` |

Recordings must be 1.5 to 20 seconds long. After the upload, answer with `ANSWER=done`. Three failed clips end the sign-in.

The final response holds the tokens. Keep only the refresh token, in encrypted flash.

## 2. Between full sign-ins

Call `InitiateAuth` with flow `REFRESH_TOKEN_AUTH` to get a new access token. It lasts 1 hour.
If this fails, the refresh token has expired or been revoked: delete it and do a full sign-in.

## 3. Conversation (WebSocket)

Connect to `WebSocketUrl` from `outputs.json` with these headers:

```
Authorization: Bearer <access token>
X-Amzn-Bedrock-AgentCore-Runtime-Session-Id: <new random ID, 33 to 256 characters>
```

Use a new session ID for each connection. Text frames hold JSON and binary frames hold audio.
A frame can be up to 64 KB. A connection lasts up to 60 minutes, and 5 idle minutes end the session.

### Device to server

| Message | When |
|---|---|
| `{"type":"audio_start"}` | The user starts speaking. This also interrupts Sheila |
| binary frames | Microphone audio, about every 100 ms (3,200 bytes) |
| `{"type":"audio_stop"}` | The user stops speaking. Questions are cut off at 60 seconds |
| `{"type":"select_model","key":"claude-haiku"}` | A tile is tapped. This starts a new conversation |
| `{"type":"cancel"}` | Stop the current answer |

### Server to device

| Message | Device action |
|---|---|
| `voice_challenge` with `digits`, `attempt`, `attempts` | Show the digits, then send `audio_start`, audio, `audio_stop`. Sent only if the full sign-in was over 5 minutes ago |
| `voice_result` with `ok` | Show the result. Another `voice_challenge` follows a failure |
| `models` with `key`, `vendor`, `name`, `routing`, `logo_url` | Draw the tiles. If `logo_url` is null, show the vendor name. The link lasts 1 hour |
| `prompt` with `text` | Show the greeting. Its audio follows |
| `transcript` with `text`, `final` | Replace the live transcript with `text` and scroll to the end |
| `question` with `text` | The final wording sent to the model |
| `answer_text` with `text` | Append to the answer on screen |
| `audio_begin` with `sample_rate`, `bytes` | Speech follows as binary frames |
| `audio_end` | That sentence is complete. Another `audio_begin` may follow |
| `turn_end` | Ready for the next question |
| `error` with `code`, `message` | Show `message` |

After sending `audio_start`, `select_model` or `cancel`, clear the playback buffer. The last `audio_begin` may never get its `audio_end`.

| Error code | What happens next |
|---|---|
| `auth`, `voice` | The connection closes. Do a full sign-in |
| `locked` | The connection closes. Wait 15 minutes |
| `internal` | The connection closes. Reconnect |
| `busy`, `turn_failed`, `no_speech` | The session continues after `turn_end` |
| `no_model`, `unknown_model`, `bad_message` | The session continues. No `turn_end` follows |
