"""Speaker check. Tests marked `voices` use the real model and real recordings:

  SPEAKER_MODEL=/path/wespeaker_en_voxceleb_resnet34_LM.onnx
  VOICE_SAMPLES=/path/to/clone/of/github.com/csukuangfj/sr-data
"""
import io
import os
import wave
from pathlib import Path

import boto3
import numpy as np
import pytest

from shared import challenges
from speaker import handler, scoring

SAMPLES = Path(os.environ.get("VOICE_SAMPLES", "/nonexistent"))
voices = pytest.mark.skipif(not SAMPLES.exists() or "SPEAKER_MODEL" not in os.environ,
                            reason="needs SPEAKER_MODEL and VOICE_SAMPLES")


def make_wav(samples, rate=16000):
    out = io.BytesIO()
    with wave.open(out, "wb") as clip:
        clip.setnchannels(1), clip.setsampwidth(2), clip.setframerate(rate)
        clip.writeframes((samples * 32767).astype("<i2").tobytes())
    return out.getvalue()


NOISE = np.random.default_rng(0).normal(0, 0.1, 48000).clip(-1, 1)


@pytest.mark.parametrize("heard,digits", [
    ("Four, eight two nine.", "4829"), ("48 29", "4829"), ("for ate to nine", "4829"),
    ("4-8-2-9 oh", "48290"), ("", ""), ("hello there", ""),
])
def test_spoken_digits(heard, digits):
    assert scoring.spoken_digits(heard) == digits


def test_one_slip_is_allowed():
    assert scoring.digits_match("48290317", "48290317")
    assert scoring.digits_match("48290317", "4829317")
    assert scoring.digits_match("48290317", "48290318")
    assert not scoring.digits_match("48290317", "48290381")
    assert not scoring.digits_match("48290317", "")


@pytest.mark.parametrize("data", [
    b"nonsense", make_wav(NOISE, rate=8000), make_wav(NOISE[:8000]), make_wav(NOISE * 0.0001)])
def test_bad_clips(data):
    with pytest.raises(scoring.BadClip):
        scoring.read_wav(data)


@pytest.fixture
def check(aws, monkeypatch):
    """Upload a clip for a new challenge and return how it was scored."""
    heard = {}

    async def fake_transcribe(chunks, region, on_text=None):
        async for _ in chunks:
            pass
        return heard["text"]

    monkeypatch.setattr(handler.stt, "transcribe", fake_transcribe)

    def run(data, purpose="signin", step=1, say=None, sub="u1"):
        challenge_id, digits = challenges.create(sub, purpose, step)
        heard["text"] = digits if say is None else say
        key = challenges.clip_key(challenge_id)
        s3 = boto3.client("s3")
        s3.put_object(Bucket="clips", Key=key, Body=data)
        handler.handler({"Records": [{"s3": {"bucket": {"name": "clips"},
                                             "object": {"key": key, "size": len(data)}}}]}, None)
        assert "Contents" not in s3.list_objects_v2(Bucket="clips"), "clip must be deleted"
        item = challenges.get(challenge_id)
        return item["status"], item["reason"]
    return run


def test_wrong_digits_fail_and_count(check):
    assert check(make_wav(NOISE), say="one two three") == ("FAILED", "digits")
    assert int(challenges.table().get_item(Key={"pk": "LOCK#u1"})["Item"]["failures"]) == 1


def test_locked_user_fails_even_with_a_good_clip(check):
    for _ in range(6):
        challenges.record_failure("u1")
    assert check(make_wav(NOISE)) == ("FAILED", "locked")


def test_silence_does_not_count_towards_lockout(check):
    assert check(make_wav(NOISE * 0)) == ("FAILED", "bad_clip")
    assert "Item" not in challenges.table().get_item(Key={"pk": "LOCK#u1"})


def test_clip_is_deleted_after_a_crash(aws, monkeypatch):
    monkeypatch.setattr(handler.scoring, "read_wav", lambda _: 1 / 0)
    challenge_id, _ = challenges.create("u1", "signin")
    s3 = boto3.client("s3")
    key = challenges.clip_key(challenge_id)
    s3.put_object(Bucket="clips", Key=key, Body=b"x")
    with pytest.raises(ZeroDivisionError):
        handler.handler({"Records": [{"s3": {"bucket": {"name": "clips"}, "object": {"key": key}}}]}, None)
    assert challenges.get(challenge_id)["status"] == "FAILED"
    assert "Contents" not in s3.list_objects_v2(Bucket="clips")


def clips(name):
    return [p.read_bytes() for p in sorted(SAMPLES.glob(f"*/{name}-*sr-*.wav"))]


@voices
def test_real_voices(check):
    owner, other = clips("fangjun"), clips("leijun")
    challenges.table().put_item(Item={"pk": "ENROL#u1"})
    assert check(owner[0], "enrol", 1)[0] == "PASSED"
    assert check(other[0], "enrol", 2) == ("FAILED", "voice")  # a second person can't join in
    assert check(owner[1], "enrol", 2)[0] == "PASSED"
    assert check(owner[2], "enrol", 3)[0] == "PASSED"
    assert len(challenges.voiceprint("u1")) == 1024
    assert not challenges.enrolment_open("u1")
    for clip in owner[3:]:
        assert check(clip) == ("PASSED", "ok")
    for clip in other + clips("liudehua"):
        challenges.clear_failures("u1")
        assert check(clip) == ("FAILED", "voice")
