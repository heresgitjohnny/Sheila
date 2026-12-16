"""Compares the firmware's sign-in maths and WAV files with independent implementations."""
import base64, datetime, io, os, secrets, subprocess, sys, wave
from unittest import mock
from pycognito import aws_srp

binary = sys.argv[1]
for n in range(40):
    a = secrets.token_bytes(128)
    B = secrets.randbits(3072 - n % 9)
    salt = f"{secrets.randbits(128 - n % 13):x}"
    user, password = f"user{n}", "Pässwörd " + secrets.token_hex(6)
    block = base64.b64encode(secrets.token_bytes(900)).decode()
    when = datetime.datetime(2026, 12, 1 + n % 28, 3, 4, 5)
    stamp = f"{when:%a} {when:%b} {when.day} {when:%H:%M:%S} UTC {when:%Y}"
    with mock.patch.object(aws_srp.AWSSRP, "generate_random_small_a", lambda self: int.from_bytes(a, "big")):
        srp = aws_srp.AWSSRP(user, password, "ap-southeast-2_AbC123", "client", client=object())
    with mock.patch.object(aws_srp.AWSSRP, "get_cognito_formatted_timestamp", lambda *_: stamp):
        want = srp.process_challenge({"USER_ID_FOR_SRP": user, "SALT": salt, "SRP_B": f"{B:x}", "SECRET_BLOCK": block},
                                     {"USERNAME": user})["PASSWORD_CLAIM_SIGNATURE"]
    A, got = subprocess.run([binary, a.hex(), "AbC123", user, password, salt, f"{B:x}", block, stamp],
                            check=True, capture_output=True, text=True).stdout.split()
    assert int(A, 16) == srp.large_a_value and got == want, n
print("sign-in maths: 40 random cases match pycognito")

clip = wave.open(io.BytesIO(subprocess.run([binary, "wav"], check=True, capture_output=True).stdout))
assert clip.getparams()[:4] == (1, 2, 16000, 16000)
print("WAV header: ok")
