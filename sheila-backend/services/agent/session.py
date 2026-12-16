"""One device connection: voice check, model choice, then questions and answers.

PROTOCOL.md describes the messages.
"""
import asyncio
import base64
import io
import json
import logging
import os
import threading
import time
import wave
from functools import lru_cache

import boto3
from botocore.config import Config
from botocore.exceptions import ClientError
from starlette.websockets import WebSocketDisconnect

from agent.speech import Sentences, synthesise
from shared import challenges, stt

log = logging.getLogger("sheila")

FRESH_SIGN_IN_SECONDS = 300   # a full sign-in this recent already included the voice check
VOICE_ATTEMPTS = 3
MAX_CLIP_BYTES = 12 * 32000   # 12 seconds
MAX_QUESTION_BYTES = 60 * 32000
AUDIO_FRAME = 4096
HISTORY_MESSAGES = 20
MAX_TOKENS = 2048

SYSTEM_PROMPT = """You are Sheila, a friendly, down-to-earth Australian voice assistant on a small desk device.
Your replies are read aloud, so write the way people speak: short sentences, plain words, no Markdown, lists, \
links, code or emoji. Answer in two to four sentences unless the person asks for more detail.
The person's words come from speech recognition. If something looks like a mishearing, use the likely meaning, \
and ask if you can't tell. Say so when you don't know, and say that you can't look up live information.
You are running on {name} by {vendor}; say so if asked which model you are."""


class Refused(Exception):
    """Ends the connection with a message that the device can show."""

    def __init__(self, code, message):
        super().__init__(message)
        self.code, self.message = code, message


@lru_cache(maxsize=None)
def client(name):
    region = os.environ["AWS_REGION"]
    if name == "s3":
        return boto3.client("s3", region_name=region, endpoint_url=f"https://s3.{region}.amazonaws.com",
                            config=Config(signature_version="s3v4", s3={"addressing_style": "virtual"}))
    return boto3.client(name, region_name=region, config=Config(
        connect_timeout=5, read_timeout=60, retries={"max_attempts": 2, "mode": "standard"}))


def authenticate(header):
    """AgentCore has already validated the token. This also rejects tokens that were
    revoked, and users who were disabled or deleted, since the token was issued."""
    token = (header or "").removeprefix("Bearer ").strip()
    try:
        payload = token.split(".")[1]
        claims = json.loads(base64.urlsafe_b64decode(payload + "=" * (-len(payload) % 4)))
        user = client("cognito-idp").get_user(AccessToken=token)
    except (IndexError, ValueError, ClientError) as error:
        raise Refused("auth", "Please sign in again.") from error
    attributes = {a["Name"]: a["Value"] for a in user["UserAttributes"]}
    if (claims.get("client_id") != os.environ["DEVICE_CLIENT_ID"]
            or claims.get("token_use") != "access" or claims.get("sub") != attributes["sub"]):
        raise Refused("auth", "Please sign in again.")
    return attributes["sub"], int(claims.get("auth_time", 0))


def load_models():
    bucket = os.environ["CONFIG_BUCKET"]
    models = json.loads(client("s3").get_object(Bucket=bucket, Key="models.json")["Body"].read())
    listed = client("s3").list_objects_v2(Bucket=bucket, Prefix="logos/").get("Contents", [])
    logos = {item["Key"] for item in listed}
    for model in models:
        key = f"logos/{model.get('logo')}"
        model["logo_url"] = client("s3").generate_presigned_url(
            "get_object", Params={"Bucket": bucket, "Key": key}, ExpiresIn=3600) if key in logos else None
    return {model["key"]: model for model in models}


def wav(pcm):
    out = io.BytesIO()
    with wave.open(out, "wb") as clip:
        clip.setnchannels(1)
        clip.setsampwidth(2)
        clip.setframerate(stt.SAMPLE_RATE)
        clip.writeframes(pcm)
    return out.getvalue()


class Session:
    def __init__(self, websocket):
        self.ws = websocket
        self.sending = asyncio.Lock()
        self.model = None
        self.history = []
        self.audio = None         # queue of microphone chunks while the user is speaking
        self.audio_bytes = 0
        self.turn = None          # task that handles the current question or greeting

    async def send(self, kind, **fields):
        async with self.sending:
            await self.ws.send_text(json.dumps({"type": kind, **fields}))

    async def receive(self):
        """Returns a dict for a control message or bytes for audio."""
        while True:
            message = await self.ws.receive()
            if message["type"] == "websocket.disconnect":
                raise WebSocketDisconnect(message.get("code", 1000))
            if message.get("bytes") is not None:
                return message["bytes"]
            try:
                data = json.loads(message["text"])
            except ValueError:
                data = None
            if isinstance(data, dict):
                return data
            await self.send("error", code="bad_message", message="Expected a JSON object.")

    async def run(self):
        sub = None
        try:
            sub, signed_in = await asyncio.to_thread(authenticate, self.ws.headers.get("authorization"))
            if time.time() - signed_in > FRESH_SIGN_IN_SECONDS:
                await self.check_voice(sub)
            models = await asyncio.to_thread(load_models)
            await self.send("models", models=[
                {k: m.get(k) for k in ("key", "vendor", "name", "routing", "logo_url")}
                for m in models.values()])
            await self.converse(models)
        except WebSocketDisconnect:
            pass
        except Refused as refusal:
            log.info("refused user=%s reason=%s", sub, refusal.code)
            await self.close(refusal.code, refusal.message)
        except Exception:
            log.exception("session failed user=%s", sub)
            await self.close("internal", "Something went wrong. Please try again.")
        finally:
            await self.stop_turn()

    async def close(self, code, message):
        try:
            await self.send("error", code=code, message=message)
            await self.ws.close(code=1008)
        except (RuntimeError, WebSocketDisconnect):
            pass  # The device has already gone.

    # --- voice check -------------------------------------------------------------

    async def check_voice(self, sub):
        for attempt in range(1, VOICE_ATTEMPTS + 1):
            if await asyncio.to_thread(challenges.locked, sub):
                raise Refused("locked", "Too many failed voice checks. Try again in 15 minutes.")
            challenge_id, digits = await asyncio.to_thread(challenges.create, sub, "session")
            await self.send("voice_challenge", digits=digits, attempt=attempt, attempts=VOICE_ATTEMPTS)
            clip = await self.record()
            await asyncio.to_thread(
                client("s3").put_object, Bucket=os.environ["CLIPS_BUCKET"],
                Key=challenges.clip_key(challenge_id), Body=wav(clip), ContentType="audio/wav")
            status = await asyncio.to_thread(challenges.wait, challenge_id, 45)
            ok = status == challenges.PASSED and await asyncio.to_thread(challenges.consume, challenge_id, sub)
            await self.send("voice_result", ok=ok)
            if ok:
                return
        raise Refused("voice", "I couldn't match your voice. Please sign in again.")

    async def record(self):
        clip, recording = bytearray(), False
        while True:
            message = await self.receive()
            if isinstance(message, bytes):
                if recording:
                    clip += message[:MAX_CLIP_BYTES - len(clip)]
            elif message.get("type") == "audio_start":
                clip, recording = bytearray(), True
            elif message.get("type") == "audio_stop" and recording:
                return bytes(clip[:len(clip) // 2 * 2])

    # --- conversation ------------------------------------------------------------

    async def converse(self, models):
        while True:
            message = await self.receive()
            if isinstance(message, bytes):
                if self.audio and self.audio_bytes < MAX_QUESTION_BYTES:
                    self.audio_bytes += len(message)
                    self.audio.put_nowait(message)
                    if self.audio_bytes >= MAX_QUESTION_BYTES:
                        self.audio.put_nowait(None)
                continue
            kind = message.get("type")
            if kind == "select_model":
                model = models.get(message.get("key"))
                if not model:
                    await self.send("error", code="unknown_model", message="That model isn't available.")
                    continue
                await self.stop_turn()
                # A new model starts a new conversation, so one vendor's model
                # never receives what was said to another's.
                self.model, self.history = model, []
                self.start_turn(self.greet())
            elif kind == "audio_start":
                if not self.model:
                    await self.send("error", code="no_model", message="Pick a model first.")
                    continue
                await self.stop_turn()  # Speaking over Sheila interrupts her.
                self.audio, self.audio_bytes = asyncio.Queue(), 0
                self.start_turn(self.answer(self.audio))
            elif kind == "audio_stop":
                if self.audio:
                    self.audio.put_nowait(None)
                    self.audio = None
            elif kind == "cancel":
                await self.stop_turn()
                await self.send("turn_end")

    def start_turn(self, work):
        self.turn = asyncio.create_task(self.guard(work))

    async def stop_turn(self):
        self.audio = None
        if self.turn and not self.turn.done():
            self.turn.cancel()
            await asyncio.gather(self.turn, return_exceptions=True)
        self.turn = None

    async def guard(self, work):
        """One failed question shouldn't end the session."""
        try:
            await work
            await self.send("turn_end")
        except (WebSocketDisconnect, asyncio.CancelledError):
            raise
        except Exception as error:
            log.exception("turn failed model=%s", self.model["key"])
            busy = isinstance(error, ClientError) and "Throttl" in error.response["Error"]["Code"]
            await self.send("error", code="busy" if busy else "turn_failed",
                            message="That model is busy. Try again shortly." if busy
                            else "Sorry, that didn't work. Please ask again.")
            await self.send("turn_end")

    async def greet(self):
        text = f"G'day, I'm Sheila. You're talking to {self.model['name']}. What would you like to know?"
        await self.send("prompt", text=text)
        await self.speak(text)

    async def answer(self, audio):
        async def chunks():
            while (chunk := await audio.get()) is not None:
                yield chunk

        async def on_text(text, final):
            await self.send("transcript", text=text, final=final)

        question = await stt.transcribe(chunks(), os.environ["AWS_REGION"], on_text)
        if not question:
            await self.send("error", code="no_speech", message="I didn't catch that. Please try again.")
            return
        await self.send("question", text=question)

        sentences, speech = Sentences(), asyncio.Queue()
        speaker = asyncio.create_task(self.speak_all(speech))
        reply = []
        try:
            async for text in self.ask(question):
                reply.append(text)
                await self.send("answer_text", text=text)
                for sentence in sentences.add(text):
                    speech.put_nowait(sentence)
            for sentence in sentences.rest():
                speech.put_nowait(sentence)
            speech.put_nowait(None)
            if not "".join(reply).strip():
                raise RuntimeError("the model returned no text")
            # Saved before Sheila finishes speaking, so a follow-up that interrupts her has context.
            self.history += [
                {"role": "user", "content": [{"text": question}]},
                {"role": "assistant", "content": [{"text": "".join(reply)}]},
            ]
            self.history = self.history[-HISTORY_MESSAGES:]
            await speaker
        finally:
            speaker.cancel()

    async def ask(self, question):
        """Stream the model's text. boto3 blocks, so it runs in its own thread."""
        loop, out, stop = asyncio.get_running_loop(), asyncio.Queue(), threading.Event()
        model = self.model
        request = {
            "modelId": model["modelId"],
            "system": [{"text": SYSTEM_PROMPT.format(name=model["name"], vendor=model["vendor"])}],
            "messages": [*self.history, {"role": "user", "content": [{"text": question}]}],
            "inferenceConfig": {"maxTokens": MAX_TOKENS},
        }
        if model.get("requestFields"):
            request["additionalModelRequestFields"] = model["requestFields"]

        def work():
            stream = None
            try:
                stream = client("bedrock-runtime").converse_stream(**request)["stream"]
                for event in stream:
                    if stop.is_set():
                        return
                    text = event.get("contentBlockDelta", {}).get("delta", {}).get("text")
                    if text:  # Reasoning deltas have no "text" and are skipped.
                        loop.call_soon_threadsafe(out.put_nowait, text)
                loop.call_soon_threadsafe(out.put_nowait, None)
            except Exception as error:
                loop.call_soon_threadsafe(out.put_nowait, error)
            finally:
                if hasattr(stream, "close"):
                    stream.close()

        threading.Thread(target=work, daemon=True).start()
        try:
            while (item := await out.get()) is not None:
                if isinstance(item, Exception):
                    raise item
                yield item
        finally:
            stop.set()

    async def speak_all(self, queue):
        while (sentence := await queue.get()) is not None:
            await self.speak(sentence)

    async def speak(self, text):
        pcm = await asyncio.to_thread(synthesise, client("polly"), os.environ["POLLY_VOICE"], text)
        await self.send("audio_begin", sample_rate=stt.SAMPLE_RATE, bytes=len(pcm))
        for i in range(0, len(pcm), AUDIO_FRAME):
            async with self.sending:
                await self.ws.send_bytes(pcm[i:i + AUDIO_FRAME])
        await self.send("audio_end")
