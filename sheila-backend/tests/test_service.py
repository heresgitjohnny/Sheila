"""Connects to the real WebSocket server with Transcribe, Bedrock, Polly and Cognito faked."""
import base64
import json
import threading
import time
from types import SimpleNamespace

import boto3
import pytest
from botocore.exceptions import ClientError
from starlette.testclient import TestClient

from agent import session
from agent.server import app
from agent.speech import Sentences, plain
from shared import challenges

MODELS = [
    {"key": "a", "vendor": "V1", "name": "Model A", "modelId": "a-id", "routing": "AU", "logo": "a.png",
     "requestFields": {"x": 1}},
    {"key": "b", "vendor": "V2", "name": "Model B", "modelId": "b-id", "routing": "Global"},
]


def token(age=0, client_id="device"):
    claims = {"sub": "u1", "client_id": client_id, "token_use": "access", "auth_time": int(time.time()) - age}
    return "Bearer h." + base64.urlsafe_b64encode(json.dumps(claims).encode()).decode().rstrip("=") + ".s"


@pytest.fixture
def fake(aws, monkeypatch):
    s3 = boto3.client("s3")
    s3.put_object(Bucket="sheila-config", Key="models.json", Body=json.dumps(MODELS))
    s3.put_object(Bucket="sheila-config", Key="logos/a.png", Body=b"png")
    state = SimpleNamespace(requests=[], spoken=[], fail=None, revoked=False, hold=None)

    def get_user(AccessToken):
        if state.revoked:
            raise ClientError({"Error": {"Code": "NotAuthorizedException", "Message": "revoked"}}, "GetUser")
        return {"UserAttributes": [{"Name": "sub", "Value": "u1"}]}

    def converse_stream(**request):
        state.requests.append(request)
        if state.fail:
            raise ClientError({"Error": {"Code": state.fail, "Message": "x"}}, "ConverseStream")

        def events():
            yield {"contentBlockDelta": {"delta": {"reasoningContent": {"text": "secret thoughts"}}}}
            yield {"contentBlockDelta": {"delta": {"text": "Canberra is the **capital** of Australia. "}}}
            if state.hold:
                state.hold.wait(5)
            yield {"contentBlockDelta": {"delta": {"text": "It was founded in 1913."}}}
        return {"stream": events()}

    def synthesize_speech(**request):
        state.spoken.append(request["Text"])
        assert request["VoiceId"] == "Olivia" and request["OutputFormat"] == "pcm"
        return {"AudioStream": SimpleNamespace(read=lambda: b"\1\0" * 5000)}

    fakes = {"cognito-idp": SimpleNamespace(get_user=get_user),
             "bedrock-runtime": SimpleNamespace(converse_stream=converse_stream),
             "polly": SimpleNamespace(synthesize_speech=synthesize_speech)}
    session.client.cache_clear()
    real = session.client
    monkeypatch.setattr(session, "client", lambda name: fakes.get(name) or real(name))

    async def transcribe(chunks, region, on_text=None):
        size = 0
        async for chunk in chunks:
            size += len(chunk)
            if on_text:
                await on_text("what is the", False)
        if not size:
            return ""
        await on_text("What is the capital?", True)
        return "What is the capital?"

    monkeypatch.setattr(session.stt, "transcribe", transcribe)
    return state


def connect(header):
    return TestClient(app).websocket_connect("/ws", headers={"Authorization": header})


def until(ws, kind):
    """Collect messages up to and including one of this type."""
    seen = []
    while True:
        message = ws.receive()
        if message["type"] == "websocket.close":
            raise AssertionError(f"closed after {seen}")
        data = json.loads(message["text"]) if message.get("text") else {"type": "pcm", "n": len(message["bytes"])}
        seen.append(data)
        if data["type"] == kind:
            return seen


def ask(ws):
    ws.send_json({"type": "audio_start"})
    ws.send_bytes(b"\0" * 3200)
    ws.send_json({"type": "audio_stop"})


def test_full_conversation(fake):
    with connect(token()) as ws:
        menu = until(ws, "models")[-1]["models"]
        assert [m["routing"] for m in menu] == ["AU", "Global"]
        assert menu[0]["logo_url"].startswith("https://") and menu[1]["logo_url"] is None
        assert "modelId" not in menu[0]
        ws.send_json({"type": "select_model", "key": "a"})
        hello = until(ws, "turn_end")
        assert "G'day, I'm Sheila" in hello[0]["text"] and "Model A" in hello[0]["text"]

        ask(ws)
        seen = until(ws, "turn_end")
        kinds = [m["type"] for m in seen]
        assert kinds.index("transcript") < kinds.index("question") < kinds.index("answer_text")
        assert "secret" not in json.dumps(seen)
        assert sum(m["n"] for m in seen if m["type"] == "pcm") == 20000
        assert fake.spoken[1:] == ["Canberra is the capital of Australia.", "It was founded in 1913."]
        assert fake.requests[0]["additionalModelRequestFields"] == {"x": 1}

        ask(ws), until(ws, "turn_end")
        assert len(fake.requests[1]["messages"]) == 3  # remembers the first question

        ws.send_json({"type": "select_model", "key": "b"})
        until(ws, "turn_end")
        ask(ws), until(ws, "turn_end")
        assert len(fake.requests[2]["messages"]) == 1  # a new vendor sees none of it
        assert "additionalModelRequestFields" not in fake.requests[2]


def test_interrupting(fake):
    fake.hold = threading.Event()
    with connect(token()) as ws:
        until(ws, "models")
        ws.send_json({"type": "select_model", "key": "a"})
        until(ws, "turn_end")
        ask(ws)
        until(ws, "answer_text")
        ws.send_json({"type": "cancel"})
        until(ws, "turn_end")
        fake.hold.set()
        ask(ws)
        assert any(m["type"] == "question" for m in until(ws, "turn_end"))
        assert len(fake.requests[-1]["messages"]) == 1  # the cancelled answer isn't remembered


@pytest.mark.parametrize("code,shown", [("ThrottlingException", "busy"), ("ValidationException", "turn_failed")])
def test_model_error_keeps_the_session(fake, code, shown):
    with connect(token()) as ws:
        until(ws, "models")
        ws.send_json({"type": "select_model", "key": "a"})
        until(ws, "turn_end")
        fake.fail = code
        ask(ws)
        assert shown in [m.get("code") for m in until(ws, "turn_end")]
        fake.fail = None
        ask(ws)
        assert any(m["type"] == "answer_text" for m in until(ws, "turn_end"))


def test_bad_messages_are_survivable(fake):
    with connect(token()) as ws:
        until(ws, "models")
        for bad in ("not json", "[]", '"x"'):
            ws.send_text(bad)
            assert until(ws, "error")[-1]["code"] == "bad_message"
        ws.send_json({"type": "audio_start"})
        assert until(ws, "error")[-1]["code"] == "no_model"
        ws.send_json({"type": "select_model", "key": "nope"})
        assert until(ws, "error")[-1]["code"] == "unknown_model"


@pytest.mark.parametrize("header", ["", "Bearer junk", token(client_id="enrolment")])
def test_wrong_token(fake, header):
    with connect(header) as ws:
        assert until(ws, "error")[-1]["code"] == "auth"


def test_revoked_token(fake):
    fake.revoked = True
    with connect(token()) as ws:
        assert until(ws, "error")[-1]["code"] == "auth"


def score_clips(results):
    """Stand in for the speaker Lambda: score each clip as it arrives in S3."""
    s3 = boto3.client("s3")

    def work():
        for passed in results:
            while not (found := s3.list_objects_v2(Bucket="clips").get("Contents")):
                time.sleep(0.02)
            key = found[0]["Key"]
            s3.delete_object(Bucket="clips", Key=key)
            challenges.finish(key.split("/")[1][:-4], passed, "test")
    threading.Thread(target=work, daemon=True).start()


def test_older_sign_in_needs_voice(fake):
    score_clips([False, True])
    with connect(token(age=3600)) as ws:
        first = until(ws, "voice_challenge")[-1]
        ask(ws)
        assert until(ws, "voice_result")[-1]["ok"] is False
        second = until(ws, "voice_challenge")[-1]
        assert second["digits"] != first["digits"] and second["attempt"] == 2
        ask(ws)
        assert until(ws, "voice_result")[-1]["ok"] is True
        until(ws, "models")


def test_three_failed_voice_checks_disconnect(fake):
    score_clips([False] * 3)
    with connect(token(age=3600)) as ws:
        for _ in range(3):
            until(ws, "voice_challenge")
            ask(ws)
        seen = until(ws, "error")
        assert seen[-1]["code"] == "voice" and not any(m["type"] == "models" for m in seen)


def test_locked_user(fake):
    for _ in range(6):
        challenges.record_failure("u1")
    with connect(token(age=3600)) as ws:
        assert until(ws, "error")[-1]["code"] == "locked"


def test_sentences():
    s = Sentences()
    assert s.add("Dr. Smith went to Perth") == []
    assert s.add(" today. Then he") == ["Dr. Smith went to Perth today."]
    assert s.rest() == ["Then he"]
    assert plain("**Bold** and [a link](http://x.y) `code`") == "Bold and a link code"
    assert all(len(x) <= 2000 for x in s.add("word " * 2000))
