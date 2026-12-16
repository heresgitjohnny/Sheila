"""Voice challenges, voiceprints and lockouts, all held in one DynamoDB table.

Item keys:
  CHALLENGE#<id>  one set of digits to read aloud, with its result
  VOICE#<sub>     the enrolled voiceprint
  PENDING#<sub>   clips accepted so far in an unfinished enrolment
  ENROL#<sub>     an admin has opened enrolment for this user
  LOCK#<sub>      recent failed voice checks
"""
import os
import secrets
import time
import uuid
from functools import lru_cache

import boto3
from boto3.dynamodb.conditions import Attr
from botocore.exceptions import ClientError

DIGIT_COUNT = 8
ENROL_STEPS = 3
CHALLENGE_SECONDS = 300
LOCK_SECONDS = 900
LOCK_FAILURES = 6

PENDING, PASSED, FAILED, USED = "PENDING", "PASSED", "FAILED", "USED"


@lru_cache(maxsize=1)
def table():
    return boto3.resource("dynamodb").Table(os.environ["TABLE"])


def _get(pk):
    item = table().get_item(Key={"pk": pk}, ConsistentRead=True).get("Item")
    # DynamoDB can take days to remove expired items, so check here too.
    if item and "ttl" in item and int(item["ttl"]) <= time.time():
        return None
    return item


def clip_key(challenge_id):
    return f"challenges/{challenge_id}.wav"


def random_digits():
    digits = []
    while len(digits) < DIGIT_COUNT:
        digit = str(secrets.randbelow(10))
        if not digits or digits[-1] != digit:  # "double four" is hard to transcribe
            digits.append(digit)
    return "".join(digits)


def create(sub, purpose, step=1):
    item = {
        "pk": f"CHALLENGE#{uuid.uuid4().hex}",
        "sub": sub,
        "purpose": purpose,
        "step": step,
        "digits": random_digits(),
        "status": PENDING,
        "ttl": int(time.time()) + CHALLENGE_SECONDS,
    }
    table().put_item(Item=item)
    return item["pk"].split("#")[1], item["digits"]


def get(challenge_id):
    return _get(f"CHALLENGE#{challenge_id}")


def _move(challenge_id, old, new, condition=None, **extra):
    names = {"#s": "status"}
    values = {":new": new}
    update = "SET #s = :new"
    for i, (name, value) in enumerate(extra.items()):
        names[f"#e{i}"] = name
        values[f":e{i}"] = value
        update += f", #e{i} = :e{i}"
    check = Attr("status").eq(old) & Attr("ttl").gt(int(time.time()))
    try:
        table().update_item(
            Key={"pk": f"CHALLENGE#{challenge_id}"},
            UpdateExpression=update,
            ConditionExpression=check & condition if condition else check,
            ExpressionAttributeNames=names,
            ExpressionAttributeValues=values,
        )
        return True
    except ClientError as error:
        if error.response["Error"]["Code"] == "ConditionalCheckFailedException":
            return False
        raise


def finish(challenge_id, passed, reason):
    """Record a result once. A second upload for the same challenge has no effect."""
    return _move(challenge_id, PENDING, PASSED if passed else FAILED, reason=reason)


def consume(challenge_id, sub):
    """True once only, and only for the user the challenge was issued to."""
    return _move(challenge_id, PASSED, USED, condition=Attr("sub").eq(sub))


def wait(challenge_id, seconds, interval=0.25):
    """Poll until the challenge is scored. Returns its status (PENDING on timeout)."""
    deadline = time.monotonic() + seconds
    while True:
        item = get(challenge_id)
        status = item["status"] if item else FAILED
        if status != PENDING or time.monotonic() >= deadline:
            return status
        time.sleep(interval)


# --- voiceprints and enrolment -------------------------------------------------

def voiceprint(sub):
    item = _get(f"VOICE#{sub}")
    return bytes(item["embedding"]) if item else None


def enrolment_open(sub):
    return _get(f"ENROL#{sub}") is not None


def restart_enrolment(sub):
    table().delete_item(Key={"pk": f"PENDING#{sub}"})


def pending_clips(sub):
    item = _get(f"PENDING#{sub}")
    return [bytes(clip) for clip in item["clips"]] if item else []


def save_pending(sub, clips):
    table().put_item(Item={
        "pk": f"PENDING#{sub}", "clips": clips, "ttl": int(time.time()) + 3600,
    })


def save_voiceprint(sub, embedding, model):
    table().put_item(Item={
        "pk": f"VOICE#{sub}", "embedding": embedding, "model": model, "created": int(time.time()),
    })
    for prefix in ("PENDING", "ENROL", "LOCK"):
        table().delete_item(Key={"pk": f"{prefix}#{sub}"})


# --- lockout -------------------------------------------------------------------

def locked(sub):
    item = _get(f"LOCK#{sub}")
    return bool(item) and int(item["failures"]) >= LOCK_FAILURES


def record_failure(sub):
    fresh = _get(f"LOCK#{sub}") is None
    table().update_item(
        Key={"pk": f"LOCK#{sub}"},
        UpdateExpression="SET failures = :one, #t = :t" if fresh else "SET #t = :t ADD failures :one",
        ExpressionAttributeNames={"#t": "ttl"},
        ExpressionAttributeValues={":one": 1, ":t": int(time.time()) + LOCK_SECONDS},
    )


def clear_failures(sub):
    table().delete_item(Key={"pk": f"LOCK#{sub}"})
