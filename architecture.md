# Sheila architecture

Sheila is a push-to-talk voice assistant on a small desk device. A known user signs in, taps the AI model they want, holds a button and asks a question. Their words scroll on the screen as they speak, and Sheila answers aloud in an Australian voice.

This document explains the architecture diagram: what each part does, how a question travels through it, how people are kept out, and why it was built this way. It describes the code in `sheila-firmware` and `sheila-backend` as of 17 December 2026.

## The short version

- **The device is kept simple.** It handles the buttons, screen, microphone and speaker. It holds no AWS keys.
- **Cognito decides who gets in.** A full sign-in takes a password, an authenticator code and a voice match, in that order.
- **One service runs the conversation.** It sits between the device and the AWS services for speech, AI models and voice.
- **Everything is deployed in Sydney**, but some data can be handled elsewhere. See [Where data goes](#where-data-goes).

## The parts

![Architecture diagram: the device signs in through Cognito, then talks to the Sheila service, which uses Transcribe, Bedrock and Polly](docs/architecture.png)

The editable version is [docs/architecture.drawio](docs/architecture.drawio).

Below is a text version. It also shows two links that the diagram leaves out to stay readable: the speaker check uses Transcribe to read the spoken digits, and the Sheila service uses DynamoDB for its own voice checks.

```mermaid
flowchart LR
  subgraph device["Device (ESP32-S3)"]
    signin["Sign-in and voice check"]
    talk["Conversation screen"]
    flash[("Encrypted flash")]
  end
  subgraph aws["AWS Sydney"]
    cognito["Cognito user pool"]
    triggers["Sign-in Lambdas"]
    clips[("S3 voice clips")]
    speaker["Speaker check Lambda"]
    db[("DynamoDB")]
    service["Sheila service on AgentCore"]
    menu[("S3 model list")]
    transcribe["Transcribe"]
    bedrock["Bedrock"]
    polly["Polly"]
  end
  signin <-->|"1. sign in"| cognito
  signin -->|"2. voice clip"| clips
  signin --> flash
  talk <-->|"3. WebSocket"| service
  cognito --> triggers
  triggers --> db
  clips --> speaker
  speaker --> db
  speaker -->|"spoken digits"| transcribe
  service -->|"session voice clip"| clips
  service --> db
  service --> menu
  service -->|"4. speech"| transcribe
  service -->|"5. question"| bedrock
  service -->|"6. answer text"| polly
```

| Part | What it does |
|---|---|
| **Device** | Waveshare ESP32-S3-Touch-LCD-3.49. Records only between button presses, shows the transcript and plays the answer |
| **Encrypted flash** | Keeps the Wi-Fi password and the sign-in (refresh) token on the device. The encryption key stays inside the chip. The user's password is never stored |
| **Cognito user pool** | Holds the user accounts. Only an administrator can create one. Checks the password and authenticator code, then issues tokens |
| **Sign-in Lambdas** | Three small functions that add the voice step to Cognito and refuse tokens unless all three steps passed |
| **S3 voice clips** | Short-term drop point for a clip waiting to be checked |
| **Speaker check Lambda** | Confirms that the right digits were read, then compares the voice with the enrolled voiceprint |
| **DynamoDB** | Voiceprints, voice-check results and lockouts, encrypted with the project's own KMS key |
| **Sheila service** | Runs each conversation on Bedrock AgentCore: checks the token, offers the models, and links speech, model and voice |
| **S3 model list** | The menu: model names, logos, and whether each one runs in Australia or globally |
| **Transcribe** | Turns speech into text as the user talks, using Australian English |
| **Bedrock** | Sends the question to whichever model the user picked |
| **Polly** | Speaks the answer with the "Olivia" voice |

An administrator's laptop also connects to Cognito and DynamoDB, to add, re-enrol and remove users.

## How signing in works

```mermaid
sequenceDiagram
  actor U as User
  participant D as Device
  participant C as Cognito and Lambdas
  participant S as Speaker check
  U->>D: User name and password
  D->>C: Proof of password (SRP)
  C-->>D: Ask for authenticator code
  U->>D: 6-digit code
  D->>C: Code
  C-->>D: 8 random digits and upload link
  U->>D: Hold the button, read digits aloud
  D->>S: Voice clip, through S3
  S->>S: Check digits, then voice
  D->>C: Clip sent
  C->>C: Read the stored result
  alt Match
    C-->>D: Access and refresh tokens
  else No match
    C-->>D: New digits, up to 3 tries
  end
```

Three details matter here:

- **The password never leaves the device.** Cognito's SRP method proves that the user knows it without sending it.
- **The digits are random and work once.** An old recording of the user would have the wrong digits.
- **The device can't vouch for itself.** When it says "clip sent", Cognito ignores that claim and reads the result that the speaker check stored.

The first sign-in enrols the voice instead. An administrator opens a 24-hour enrolment window, and the user reads three sets of digits. The three clips must sound like the same person.

### Between full sign-ins

A full sign-in lasts 30 days. Within that time, each new connection needs:

1. the paired device, which holds the refresh token, and
2. a fresh voice check, unless the full sign-in was less than 5 minutes ago.

The Sheila service runs this check through the same speaker check, before it shows any models.

## How a question is answered

1. The device opens a WebSocket to the Sheila service with the user's access token. AgentCore rejects any token that didn't come from the device's own sign-in. The service then asks Cognito whether the token has been revoked or the user disabled.
2. The user taps a model. This starts a new conversation.
3. The user holds the button and speaks. Audio streams to Transcribe, and partial text comes back to the screen straight away.
4. The user lets go. The finished question, with the recent conversation, goes to the chosen model.
5. The answer streams back. The service cuts it into sentences and sends each to Polly as it completes, so Sheila starts speaking before the model has finished.
6. Pressing the button again interrupts her. The service cancels the answer, and the device drops any audio still on its way.

Changing model clears the conversation, so nothing said to one vendor's model is passed to another's.

## How people are kept out

| Threat | What stops it |
|---|---|
| A stranger creates an account | Self sign-up is off |
| A stolen password | The authenticator code and the voice check |
| Skipping the voice step | The device's sign-in route always includes it, and tokens from any other route are rejected |
| Replaying a recording | Random digits, used once and valid for 5 minutes |
| Guessing with many voices | 3 tries in a row, and a 15-minute lockout after 6 failures |
| A stolen device | The voice check on each new connection, and remote sign-out |
| A leaked device image | It contains no AWS keys or passwords |
| A compromised Sheila service | It can call only the models on the menu |

**What remains:** a good clone of someone's voice could read the digits. That is why voice is never the only check. Someone holding the device could also install altered firmware that uses its stored token, so a lost device should be signed out promptly.

## Where data goes

| Data | Where it is kept | For how long |
|---|---|---|
| Password | Cognito only | Until changed or the user is removed |
| Voiceprint | DynamoDB, encrypted | Until the user is removed or re-enrolled |
| Voice-check clips | S3 | Deleted after scoring. A clip that is never scored expires after 1 day |
| Questions and answers | Memory of the Sheila service | Until the conversation ends |
| Refresh token | Device, encrypted | Up to 30 days |

Three things can send data further than this table suggests:

- **Transcribe keeps audio by default.** AWS may store the audio that Transcribe processes to improve its AI services, possibly outside Sydney. This covers questions and the digits read in voice checks. To stop it, turn on an [AI services opt-out policy](https://docs.aws.amazon.com/organizations/latest/userguide/orgs_manage_policies_ai-opt-out.html) in AWS Organizations. **This project doesn't set that up for you.** Do it before other people enrol.
- **Global models can run overseas.** Nova 2 Lite and GPT-5.6 Luna can process a question outside Australia. Claude and Mistral, marked "AU" on the device, stay in Australia. Setting `allowGlobalModels` to `false` removes the global ones.
- **Bedrock logging is an account setting.** If model invocation logging is turned on in the AWS account, it stores questions and answers.

AWS says that Bedrock [doesn't share prompts or answers with model providers](https://repost.aws/knowledge-center/amazon-bedrock-model-data-use), or use them to train models.

## Why it was built this way

| Decision | Reason | What it costs |
|---|---|---|
| Our own speaker check, not AWS Voice ID | AWS ended support for Voice ID on 20 May 2026 | We own the accuracy, and must tune the match threshold |
| A ResNet34 voice model | Small enough to start quickly in Lambda. It replaced the ECAPA-TDNN model in the first design | Like most voice matchers, it doesn't detect cloned voices |
| One service between the device and AWS | No AWS keys on the device. Models can change without new firmware | One more part to run |
| AgentCore for that service | Supports long WebSocket connections and checks Cognito tokens itself | Connections end after 60 minutes |
| One Bedrock interface (Converse) for every model | Adding a model is an edit to a list | Features unique to one model aren't used |
| Push-to-talk, not a wake word | Nothing is recorded until the user chooses | A hand is needed |
| Voice check on every connection, full sign-in every 30 days | Typing a password on a 3.49-inch screen is slow | A device can stay paired for up to 30 days |

## When something fails

| What fails | What the user sees |
|---|---|
| Wi-Fi or internet | A message and a "Try again" button |
| The chosen model is busy or fails | A short message. The conversation stays open |
| The speaker check is slow to start | "Checking" for a few seconds longer. The model is loaded early, while the user reads the digits |
| The speaker check breaks | The voice check fails. Nobody is let in by default |
| The device is idle for 5 minutes | The connection closes and the screen turns off |

## Limits

| Limit | Value |
|---|---|
| One question | About 58 seconds of speech |
| One connection | 60 minutes |
| Conversation memory | The last 20 messages, 10 from each side |
| Access token | 1 hour. Removing a user blocks new connections at once, but an open one can run until it ends |
| Wi-Fi | 2.4 GHz home or office networks, without a user-name login |

## What is proven so far

- **Live on AWS:** the password and authenticator steps, and the hand-over to the voice step.
- **Tested in simulation only:** the voice match within a full sign-in, the conversation, and the firmware. The firmware hasn't been confirmed on a real board.
- **Still to tune:** the voice-match threshold (0.55) comes from a few sample recordings, not real users on the device's microphone.

## Where to look in the code

| Topic | File |
|---|---|
| AWS resources and permissions | `sheila-backend/lib/sheila-backend-stack.ts` |
| Sign-in steps | `sheila-backend/services/auth/handlers.py` |
| Speaker check | `sheila-backend/services/speaker/` |
| Conversation | `sheila-backend/services/agent/session.py` |
| Messages between device and service | `sheila-backend/PROTOCOL.md` |
| Device journey | `sheila-firmware/main/app.c` |
| Sheila's face while she talks | `sheila-firmware/main/face.c`, pictures from `sheila-firmware/art` |
| Deploying and flashing | `sheila-backend/DEPLOYMENT.md`, `sheila-firmware/README.md` |
