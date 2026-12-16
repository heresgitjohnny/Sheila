"""Runs when a voice clip lands in S3: check the digits, match the voice, delete the clip."""
import asyncio
import json
import os
from urllib.parse import unquote_plus

import boto3

from shared import challenges, stt
from speaker import scoring

THRESHOLD = float(os.environ.get("VOICE_THRESHOLD", "0.55"))
MAX_BYTES = 1_000_000


def handler(event, _context):
    if event.get("warmup"):
        scoring._extractor()
        return
    for record in event.get("Records", []):
        bucket = record["s3"]["bucket"]["name"]
        key = unquote_plus(record["s3"]["object"]["key"])
        try:
            _process(bucket, key, record["s3"]["object"].get("size", 0))
        finally:
            boto3.client("s3").delete_object(Bucket=bucket, Key=key)


def _process(bucket, key, size):
    challenge_id = key.rsplit("/", 1)[-1].removesuffix(".wav")
    item = challenges.get(challenge_id)
    if not item or item["status"] != challenges.PENDING:
        return
    sub, score = item["sub"], None
    try:
        if challenges.locked(sub):
            passed, reason = False, "locked"
        elif size > MAX_BYTES:
            passed, reason = False, "bad_clip"
        else:
            data = boto3.client("s3").get_object(Bucket=bucket, Key=key)["Body"].read()
            passed, reason, score = _check(item, data)
            if passed:
                challenges.clear_failures(sub)
            else:
                challenges.record_failure(sub)
    except scoring.BadClip as error:
        passed, reason = False, "bad_clip"
        print(json.dumps({"challenge": challenge_id, "bad_clip": str(error)}))
    except Exception:
        challenges.finish(challenge_id, False, "error")  # Let the user try again now.
        raise
    challenges.finish(challenge_id, passed, reason)
    # Scores help with tuning the threshold. Digits and audio are never logged.
    print(json.dumps({"challenge": challenge_id, "sub": sub, "purpose": item["purpose"],
                      "passed": passed, "reason": reason,
                      "score": None if score is None else round(score, 3)}))


def _check(item, data):
    pcm, samples = scoring.read_wav(data)

    async def chunks():
        yield pcm

    heard = asyncio.run(stt.transcribe(chunks(), os.environ["AWS_REGION"]))
    if not scoring.digits_match(item["digits"], scoring.spoken_digits(heard)):
        return False, "digits", None
    embedding = scoring.embed(samples)
    if item["purpose"] == "enrol":
        return _enrol(item["sub"], int(item["step"]), embedding)
    stored = challenges.voiceprint(item["sub"])
    if not stored:
        return False, "not_enrolled", None
    score = scoring.similarity(embedding, scoring.from_bytes(stored))
    return score >= THRESHOLD, "ok" if score >= THRESHOLD else "voice", score


def _enrol(sub, step, embedding):
    """Collect matching clips. The last one turns them into the voiceprint."""
    if not challenges.enrolment_open(sub):
        return False, "enrolment_closed", None
    clips = challenges.pending_clips(sub)
    if len(clips) != step - 1:
        return False, "enrolment_order", None
    score = None
    if clips:
        score = scoring.similarity(embedding, scoring.centre([scoring.from_bytes(c) for c in clips]))
        if score < THRESHOLD:
            return False, "voice", score
    clips.append(scoring.to_bytes(embedding))
    if step < challenges.ENROL_STEPS:
        challenges.save_pending(sub, clips)
    else:
        voiceprint = scoring.centre([scoring.from_bytes(c) for c in clips])
        challenges.save_voiceprint(sub, scoring.to_bytes(voiceprint), scoring.MODEL_NAME)
    return True, "ok", score
