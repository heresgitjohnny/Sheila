"""Cognito custom authentication: password, then authenticator code, then voice.

Cognito itself runs the password and authenticator-code steps. These triggers add
the voice step and refuse to issue tokens unless all three passed, in that order.
"""
import json
import os
import time
from functools import lru_cache

import boto3
from botocore.config import Config

from shared import challenges

MAX_ATTEMPTS = 3      # different sets of digits that may fail in one sign-in
MAX_ROUNDS = 20       # includes "still checking" rounds
VERIFY_SECONDS = 3.2  # Cognito allows a trigger 5 seconds in total


@lru_cache(maxsize=1)
def _s3():
    region = os.environ["AWS_REGION"]
    return boto3.client("s3", region_name=region, endpoint_url=f"https://s3.{region}.amazonaws.com",
                        config=Config(signature_version="s3v4", s3={"addressing_style": "virtual"}))


def _split(metadata):
    purpose, step, challenge_id = (metadata or "::").split(":")
    return purpose, int(step or 0), challenge_id


def _voice_rounds(session):
    return [r for r in session if r["challengeName"] == "CUSTOM_CHALLENGE"]


def define(event, _context):
    """Decide what comes next. Anything unexpected ends the sign-in."""
    session = event["request"].get("session") or []
    response = event["response"]
    response.update(issueTokens=False, failAuthentication=False)

    def fail():
        response["failAuthentication"] = True
        return event

    names = [r["challengeName"] for r in session]
    if names == ["SRP_A"]:
        response["challengeName"] = "PASSWORD_VERIFIER"
        return event

    # Cognito adds the authenticator-code step after PASSWORD_VERIFIER by itself.
    first_steps = session[:3]
    if (names[:3] != ["SRP_A", "PASSWORD_VERIFIER", "SOFTWARE_TOKEN_MFA"]
            or not all(r["challengeResult"] is True for r in first_steps)
            or event["request"].get("userNotFound")):
        print(json.dumps({"outcome": "refused", "steps": names}))
        return fail()

    rounds = session[3:]
    if any(r["challengeName"] != "CUSTOM_CHALLENGE" for r in rounds) or len(rounds) > MAX_ROUNDS:
        return fail()
    if rounds:
        purpose, step, challenge_id = _split(rounds[-1].get("challengeMetadata"))
        if rounds[-1]["challengeResult"] is True:
            if purpose == "signin" or (purpose == "enrol" and step == challenges.ENROL_STEPS):
                response["issueTokens"] = True
                return event
        else:
            item = challenges.get(challenge_id)
            still_checking = item and item["status"] == challenges.PENDING
            passed = {r["challengeMetadata"] for r in rounds if r["challengeResult"] is True}
            failed = {r["challengeMetadata"] for r in rounds} - passed
            if len(failed) >= MAX_ATTEMPTS and not still_checking:
                return fail()
    response["challengeName"] = "CUSTOM_CHALLENGE"
    return event


def create(event, _context):
    """Issue digits to read and a one-off upload link, or repeat the pending challenge."""
    request = event["request"]
    sub = request["userAttributes"]["sub"]
    rounds = _voice_rounds(request.get("session") or [])
    step, purpose = 1, None

    if rounds:
        purpose, step, challenge_id = _split(rounds[-1].get("challengeMetadata"))
        if rounds[-1]["challengeResult"] is True:
            step += 1
        else:
            item = challenges.get(challenge_id)
            if item and item["status"] == challenges.PENDING:
                return _respond(event, purpose, step, challenge_id, item["digits"], "checking")
    else:
        if challenges.enrolment_open(sub):
            purpose = "enrol"
            challenges.restart_enrolment(sub)
        elif challenges.voiceprint(sub):
            purpose = "signin"
        else:
            raise RuntimeError("Voice not enrolled. Ask an administrator to open enrolment.")

    # Load the speaker model now, while the user reads the digits.
    boto3.client("lambda").invoke(FunctionName=os.environ["SPEAKER_FUNCTION"],
                                  InvocationType="Event", Payload=b'{"warmup": true}')
    challenge_id, digits = challenges.create(sub, purpose, step)
    upload_url = _s3().generate_presigned_url(
        "put_object",
        Params={"Bucket": os.environ["CLIPS_BUCKET"], "Key": challenges.clip_key(challenge_id),
                "ContentType": "audio/wav"},
        ExpiresIn=challenges.CHALLENGE_SECONDS,
    )
    return _respond(event, purpose, step, challenge_id, digits, "read", upload_url)


def _respond(event, purpose, step, challenge_id, digits, state, upload_url=""):
    event["response"].update(
        publicChallengeParameters={
            "purpose": purpose,
            "state": state,
            "step": str(step),
            "steps": str(challenges.ENROL_STEPS if purpose == "enrol" else 1),
            "digits": digits,
            "uploadUrl": upload_url,
        },
        privateChallengeParameters={"challengeId": challenge_id},
        challengeMetadata=f"{purpose}:{step}:{challenge_id}",
    )
    return event


def verify(event, _context):
    """The device answers "done" after uploading. The answer itself proves nothing:
    only the speaker check's stored result counts."""
    started = time.monotonic()
    request = event["request"]
    sub = request["userAttributes"]["sub"]
    challenge_id = request["privateChallengeParameters"]["challengeId"]
    status = challenges.wait(challenge_id, VERIFY_SECONDS - (time.monotonic() - started))
    event["response"]["answerCorrect"] = (
        status == challenges.PASSED and challenges.consume(challenge_id, sub))
    return event
