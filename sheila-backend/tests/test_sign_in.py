"""Drives the Cognito triggers the way Cognito does."""
import pytest

from auth import handlers
from shared import challenges

FIRST = [{"challengeName": n, "challengeResult": True}
         for n in ("SRP_A", "PASSWORD_VERIFIER", "SOFTWARE_TOKEN_MFA")]


class FakeLambda:
    def invoke(self, **_):
        return {}


@pytest.fixture(autouse=True)
def quick(aws, monkeypatch):
    real = handlers.boto3.client
    monkeypatch.setattr(handlers.boto3, "client",
                        lambda name, **kw: FakeLambda() if name == "lambda" else real(name, **kw))
    monkeypatch.setattr(handlers, "VERIFY_SECONDS", 0)


def event(session, **request):
    return {"request": {"session": session, "userAttributes": {"sub": "u1"}, **request}, "response": {}}


class Cognito:
    """Keeps the session list between triggers."""

    def __init__(self):
        self.session = list(FIRST)

    def next(self):
        decision = handlers.define(event(self.session), None)["response"]
        if decision["issueTokens"] or decision["failAuthentication"]:
            return "tokens" if decision["issueTokens"] else "failed"
        self.challenge = handlers.create(event(self.session), None)["response"]
        return self.challenge["publicChallengeParameters"]

    def answer(self, result=None):
        challenge_id = self.challenge["privateChallengeParameters"]["challengeId"]
        if result is not None:
            challenges.finish(challenge_id, result, "test")
        request = event(self.session, challengeAnswer="done",
                        privateChallengeParameters={"challengeId": challenge_id})
        ok = handlers.verify(request, None)["response"]["answerCorrect"]
        self.session.append({"challengeName": "CUSTOM_CHALLENGE", "challengeResult": ok,
                             "challengeMetadata": self.challenge["challengeMetadata"]})
        return ok


def enrolled():
    challenges.save_voiceprint("u1", b"\0" * 1024, "m")


@pytest.mark.parametrize("session", [
    [], FIRST[:2], FIRST[1:], [FIRST[0], FIRST[2]], [FIRST[0], FIRST[2], FIRST[1]],
    [*FIRST[:2], {**FIRST[2], "challengeResult": False}],
    [{"challengeName": "CUSTOM_CHALLENGE", "challengeResult": True, "challengeMetadata": "signin:1:x"}],
    [*FIRST[:2], {"challengeName": "CUSTOM_CHALLENGE", "challengeResult": True, "challengeMetadata": "signin:1:x"}],
])
def test_skipping_a_step_never_gets_tokens(session):
    response = handlers.define(event(session), None)["response"]
    assert response["failAuthentication"] and not response["issueTokens"]


def test_starts_with_password():
    assert handlers.define(event(FIRST[:1]), None)["response"]["challengeName"] == "PASSWORD_VERIFIER"


def test_password_and_code_alone_are_not_enough():
    enrolled()
    assert Cognito().next() != "tokens"


def test_sign_in():
    enrolled()
    c = Cognito()
    shown = c.next()
    assert shown["purpose"] == "signin" and len(shown["digits"]) == 8
    assert "clips" in shown["uploadUrl"] and "X-Amz-Signature" in shown["uploadUrl"]
    assert c.answer(True) and c.next() == "tokens"


def test_answering_without_uploading_fails():
    enrolled()
    c = Cognito()
    c.next()
    assert not c.answer()


def test_slow_check_repeats_the_same_digits():
    enrolled()
    c = Cognito()
    first = c.next()
    for _ in range(5):
        assert not c.answer()
        again = c.next()
        assert (again["state"], again["digits"], again["uploadUrl"]) == ("checking", first["digits"], "")
    assert c.answer(True) and c.next() == "tokens"


def test_three_failures_end_the_sign_in():
    enrolled()
    c = Cognito()
    seen = set()
    for _ in range(3):
        seen.add(c.next()["digits"])
        c.answer(False)
    assert c.next() == "failed" and len(seen) == 3


def test_result_works_once_and_only_for_its_user():
    challenge_id, _ = challenges.create("u1", "signin")
    assert challenges.finish(challenge_id, True, "ok")
    assert not challenges.finish(challenge_id, False, "late upload")
    assert not challenges.consume(challenge_id, "someone-else")
    assert challenges.consume(challenge_id, "u1")
    assert not challenges.consume(challenge_id, "u1")


def test_expired_result_is_refused(monkeypatch):
    challenge_id, _ = challenges.create("u1", "signin")
    challenges.finish(challenge_id, True, "ok")
    now = challenges.time.time()
    monkeypatch.setattr(challenges.time, "time", lambda: now + 301)
    assert not challenges.consume(challenge_id, "u1")


def test_enrolment_needs_three_clips():
    challenges.table().put_item(Item={"pk": "ENROL#u1"})
    c = Cognito()
    for step in (1, 2, 3):
        shown = c.next()
        assert (shown["purpose"], shown["step"], shown["steps"]) == ("enrol", str(step), "3")
        assert c.answer(True)
    assert c.next() == "tokens"


def test_failed_enrolment_clip_repeats_that_step():
    challenges.table().put_item(Item={"pk": "ENROL#u1"})
    c = Cognito()
    c.next(), c.answer(True)
    assert c.next()["step"] == "2"
    c.answer(False)
    assert c.next()["step"] == "2"


def test_user_without_voiceprint_is_stopped():
    with pytest.raises(RuntimeError, match="not enrolled"):
        Cognito().next()


def test_lockout():
    for i in range(6):
        assert not challenges.locked("u1")
        challenges.record_failure("u1")
    assert challenges.locked("u1") and not challenges.locked("u2")
    challenges.clear_failures("u1")
    assert not challenges.locked("u1")
