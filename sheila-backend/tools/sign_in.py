#!/usr/bin/env python3
"""Be the device, from a laptop: full sign-in, pick a model, ask a question, hear the answer.

  python tools/sign_in.py jane
  python tools/sign_in.py jane --recheck-voice   also test the voice check used between sign-ins
"""
import argparse
import asyncio
import getpass
import io
import json
import ssl
import sys
import time
import urllib.error
import urllib.request
import uuid
import wave

import boto3
import certifi
import sounddevice as sd
import websockets
import websockets.exceptions  # not loaded by `import websockets` alone
from botocore import UNSIGNED
from botocore.config import Config
from botocore.exceptions import ClientError
from pycognito.aws_srp import AWSSRP

from common import outputs

RATE = 16000
OUT = outputs()
# Python from python.org on a Mac has no root certificates of its own, so use certifi's.
TLS = ssl.create_default_context(cafile=certifi.where())


def record(prompt):
    input(f"{prompt}\nPress Enter to start recording.")
    chunks = []
    with sd.RawInputStream(samplerate=RATE, channels=1, dtype="int16",
                           callback=lambda data, *_: chunks.append(bytes(data))):
        input("Recording. Press Enter to stop.")
    return b"".join(chunks)


def upload(url, pcm):
    out = io.BytesIO()
    with wave.open(out, "wb") as clip:
        clip.setnchannels(1)
        clip.setsampwidth(2)
        clip.setframerate(RATE)
        clip.writeframes(pcm)
    request = urllib.request.Request(url, data=out.getvalue(), method="PUT",
                                     headers={"Content-Type": "audio/wav"})
    urllib.request.urlopen(request, timeout=30, context=TLS).close()


def sign_in(username):
    # Like the device, this uses no AWS credentials.
    cognito = boto3.client("cognito-idp", region_name=OUT["Region"], config=Config(signature_version=UNSIGNED))
    client_id = OUT["DeviceClientId"]
    srp = AWSSRP(username=username, password=getpass.getpass("Password: "), pool_id=OUT["UserPoolId"],
                 client_id=client_id, client=cognito)
    params = srp.get_auth_params()
    step = cognito.initiate_auth(ClientId=client_id, AuthFlow="CUSTOM_AUTH",
                                 AuthParameters={**params, "CHALLENGE_NAME": "SRP_A"})
    user_id = step["ChallengeParameters"].get("USERNAME", username)

    def respond(answers):
        return cognito.respond_to_auth_challenge(
            ClientId=client_id, ChallengeName=step["ChallengeName"], Session=step.get("Session"),
            ChallengeResponses={"USERNAME": user_id, **answers})

    while "AuthenticationResult" not in step:
        name, details = step["ChallengeName"], step["ChallengeParameters"]
        print(f"[{name}]")
        if name == "PASSWORD_VERIFIER":
            step = respond(srp.process_challenge(details, params))
        elif name == "SOFTWARE_TOKEN_MFA":
            step = respond({"SOFTWARE_TOKEN_MFA_CODE": input("6-digit code from the authenticator app: ").strip()})
        elif name == "CUSTOM_CHALLENGE":
            if details["state"] == "read":
                print(f"Voice {details['purpose']}, step {details['step']} of {details['steps']}")
                upload(details["uploadUrl"], record(f"Read aloud:  {'  '.join(details['digits'])}"))
            else:
                print("Still checking...")
            step = respond({"ANSWER": "done"})
        else:
            sys.exit(f"Unexpected step: {name}")
    print("Signed in.\n")
    return cognito, step["AuthenticationResult"]


async def receive(ws, until):
    """Print messages and play audio until a message of type `until` arrives."""
    speaker = sd.RawOutputStream(samplerate=RATE, channels=1, dtype="int16")
    with speaker:
        while True:
            message = await ws.recv()
            if isinstance(message, bytes):
                await asyncio.to_thread(speaker.write, message)
                continue
            data = json.loads(message)
            kind = data["type"]
            if kind == "transcript":
                print(f"\r\033[KYou: {data['text']}", end="", flush=True)
            elif kind == "question":
                print(f"\r\033[KYou: {data['text']}\nSheila: ", end="")
            elif kind == "answer_text":
                print(data["text"], end="", flush=True)
            elif kind == "prompt":
                print(f"Sheila: {data['text']}")
            elif kind == "error":
                print(f"\n[{data['code']}] {data['message']}")
            elif kind == "turn_end":
                print()
            if kind in (until, "voice_challenge"):
                return data


async def send_audio(ws, pcm):
    await ws.send(json.dumps({"type": "audio_start"}))
    for i in range(0, len(pcm), 3200):
        await ws.send(pcm[i:i + 3200])
        await asyncio.sleep(0.05)
    await ws.send(json.dumps({"type": "audio_stop"}))


async def stream_question(ws):
    """Send the microphone as it is captured, so the transcript appears live."""
    loop, queue = asyncio.get_running_loop(), asyncio.Queue()
    await asyncio.to_thread(input, "Press Enter, ask your question, then press Enter again.")
    listening = asyncio.create_task(receive(ws, "turn_end"))
    await ws.send(json.dumps({"type": "audio_start"}))

    async def forward():
        while (chunk := await queue.get()) is not None:
            await ws.send(chunk)

    sending = asyncio.create_task(forward())
    with sd.RawInputStream(samplerate=RATE, channels=1, dtype="int16", blocksize=1600,
                           callback=lambda data, *_: loop.call_soon_threadsafe(queue.put_nowait, bytes(data))):
        await asyncio.to_thread(input)
    queue.put_nowait(None)
    await sending
    await ws.send(json.dumps({"type": "audio_stop"}))
    await listening


async def talk(token):
    headers = {"Authorization": f"Bearer {token}",
               "X-Amzn-Bedrock-AgentCore-Runtime-Session-Id": f"laptop-{uuid.uuid4()}"}
    async with websockets.connect(OUT["WebSocketUrl"], additional_headers=headers, open_timeout=60, ssl=TLS) as ws:
        message = await receive(ws, "models")
        while message["type"] == "voice_challenge":
            await send_audio(ws, record(f"Voice check. Read aloud:  {'  '.join(message['digits'])}"))
            message = await receive(ws, "models")
        for i, model in enumerate(message["models"], 1):
            print(f"  {i}. {model['vendor']}: {model['name']} ({model['routing']})")
        choice = int(await asyncio.to_thread(input, "Pick a model number: "))
        await ws.send(json.dumps({"type": "select_model", "key": message["models"][choice - 1]["key"]}))
        await receive(ws, "turn_end")
        while True:
            await stream_question(ws)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("username")
    parser.add_argument("--recheck-voice", action="store_true")
    args = parser.parse_args()
    try:
        cognito, tokens = sign_in(args.username)
        if args.recheck_voice:
            print("Waiting 5 minutes, after which Sheila asks for a voice check again...")
            time.sleep(305)
            tokens = cognito.initiate_auth(
                ClientId=OUT["DeviceClientId"], AuthFlow="REFRESH_TOKEN_AUTH",
                AuthParameters={"REFRESH_TOKEN": tokens["RefreshToken"]})["AuthenticationResult"]
        asyncio.run(talk(tokens["AccessToken"]))
    except ClientError as error:
        sys.exit(f"Sign-in failed: {error.response['Error']['Message']}")
    except urllib.error.HTTPError as error:
        sys.exit(f"The voice clip upload was refused: HTTP {error.code}\n{error.read().decode(errors='replace')[:500]}")
    except urllib.error.URLError as error:
        sys.exit(f"The voice clip couldn't be uploaded: {error.reason}")
    except websockets.exceptions.InvalidStatus as error:
        sys.exit(f"Sheila refused the connection: HTTP {error.response.status_code}")
    except (KeyboardInterrupt, websockets.exceptions.ConnectionClosed):
        print("\nDisconnected.")


if __name__ == "__main__":
    main()
