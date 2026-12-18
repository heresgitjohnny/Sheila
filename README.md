# Sheila

A push-to-talk voice assistant for a small desk device, with your choice of AI model and an Australian voice.

Sign in, tap a model, hold the button and ask. Your words scroll on the screen as you speak, and Sheila answers aloud. She runs on a [Waveshare ESP32-S3-Touch-LCD-3.49](https://docs.waveshare.com/ESP32-S3-Touch-LCD-3.49) and AWS.

![Four device screens: typing a password, reading digits for the voice check, choosing a model, and Sheila on screen as she answers](docs/screens.png)

> **Status: early.** The password and authenticator steps have worked on live AWS. The firmware and the full conversation have been tested in on a real board so everything works end to end.

## How it works

![Architecture diagram: the device signs in through Cognito, then talks to the Sheila service, which uses Transcribe, Bedrock and Polly](docs/architecture.png)

- **Known users only.** Sign-in takes a password, an authenticator code and a voice match, through Amazon Cognito.
- **Several models, one menu.** Claude, Mistral, Amazon Nova and OpenAI models through Amazon Bedrock. Adding one is an edit to a list.
- **She listens only when you press the button.** Press it while she's speaking to interrupt her.
- **You can see her talk.** Sheila appears on screen while she's speaking, and her mouth moves with her voice.
- **No AWS keys on the device.**

[architecture.md](architecture.md) explains each part, the security design, where data goes and why it was built this way.

## What's here

| Folder | Contents |
|---|---|
| [sheila-backend](sheila-backend) | AWS CDK project, sign-in and voice check, conversation service, and admin tools |
| [sheila-firmware](sheila-firmware) | ESP32 firmware, a ready-to-flash build, and a simulator for testing without a board |
| [docs](docs) | Diagram (`.drawio` and `.png`) and screenshots |

## Set it up

You need an AWS account, the Waveshare board, and a computer with Node.js, Python and Docker. AWS charges for what you use.

1. **Deploy the backend:** follow [sheila-backend/DEPLOYMENT.md](sheila-backend/DEPLOYMENT.md). You can test it from a laptop, without the board.
2. **Flash the board:** follow [sheila-firmware/README.md](sheila-firmware/README.md).

## Before you use it with other people

- **Voiceprints are sensitive biometric information.** Get each person's consent, and check the privacy law where you are.
- **AWS may keep audio by default.** Turn on the opt-out described in step 4 of the deployment guide.
- **Voice matching isn't proof of identity.** A good voice clone could pass it, which is why it's never the only check.
- **Flashing makes one permanent change.** The firmware uses one of the chip's six key slots to encrypt its stored settings.

## Licence

No licence has been chosen for this project yet.

It builds on ESP-IDF, `esp_websocket_client` and `esp_codec_dev` (Apache 2.0), LVGL (MIT), and a [WeSpeaker](https://github.com/wenet-e2e/wespeaker) voice model that is downloaded when the backend is built. Model and vendor names belong to their owners.
