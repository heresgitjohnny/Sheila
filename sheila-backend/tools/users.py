#!/usr/bin/env python3
"""Manage who can use Sheila. Run it with the new user sitting beside you.

  python tools/users.py add jane --email jane@example.com
  python tools/users.py reenrol jane     record the voice again
  python tools/users.py remove jane      delete the user and their voiceprint
  python tools/users.py list
"""
import argparse
import getpass
import sys
import time
from urllib.parse import quote

import boto3
import qrcode
from botocore.exceptions import ClientError

from common import outputs

OUT = outputs()
POOL = OUT["UserPoolId"]
cognito = boto3.client("cognito-idp", region_name=OUT["Region"])
table = boto3.resource("dynamodb", region_name=OUT["Region"]).Table(OUT["TableName"])


def sub_of(username):
    user = cognito.admin_get_user(UserPoolId=POOL, Username=username)
    return next(a["Value"] for a in user["UserAttributes"] if a["Name"] == "sub")


def open_enrolment(username):
    table.put_item(Item={"pk": f"ENROL#{sub_of(username)}", "ttl": int(time.time()) + 24 * 3600})
    print(f"Voice enrolment is open for {username} for 24 hours. They finish it on the device,"
          " or with tools/sign_in.py.")


def new_password():
    while True:
        password = getpass.getpass("User: choose a password (14+ characters, with a letter and a number): ")
        if password != getpass.getpass("Repeat it: "):
            print("Those don't match.")
            continue
        return password


def add(args):
    print("Sheila stores a voiceprint, which is sensitive biometric information. It is used only to"
          "\ncheck this person's identity, is encrypted, and is deleted by `users.py remove`."
          "\n\nAmazon Transcribe also processes what they say. Unless your AWS organisation has opted out,"
          "\nAWS may keep that audio to improve its services. See step 4 of DEPLOYMENT.md.\n")
    if input("Has this person agreed to that? Type yes to continue: ").strip().lower() != "yes":
        sys.exit("Stopped. Nothing was created.")
    cognito.admin_create_user(
        UserPoolId=POOL, Username=args.username, MessageAction="SUPPRESS",
        UserAttributes=[{"Name": "email", "Value": args.email}, {"Name": "email_verified", "Value": "true"}])
    try:
        while True:
            password = new_password()
            try:
                cognito.admin_set_user_password(
                    UserPoolId=POOL, Username=args.username, Password=password, Permanent=True)
                break
            except cognito.exceptions.InvalidPasswordException as error:
                print(error.response["Error"]["Message"])
        register_authenticator(args.username, password)
    except BaseException:
        cognito.admin_delete_user(UserPoolId=POOL, Username=args.username)
        print("\nSetup didn't finish, so the user was removed. You can run the command again.")
        raise
    open_enrolment(args.username)


def register_authenticator(username, password):
    client_id = OUT["EnrolmentClientId"]
    challenge = cognito.admin_initiate_auth(
        UserPoolId=POOL, ClientId=client_id, AuthFlow="ADMIN_USER_PASSWORD_AUTH",
        AuthParameters={"USERNAME": username, "PASSWORD": password})
    if challenge.get("ChallengeName") != "MFA_SETUP":
        raise RuntimeError(f"Expected MFA_SETUP, got {challenge.get('ChallengeName')}")
    setup = cognito.associate_software_token(Session=challenge["Session"])
    code = qrcode.QRCode(border=1)
    code.add_data(f"otpauth://totp/Sheila:{quote(username)}?secret={setup['SecretCode']}&issuer=Sheila")
    code.print_ascii(invert=True)
    session = setup["Session"]
    while True:
        digits = input("User: scan this with an authenticator app and enter the 6-digit code: ").strip()
        try:
            done = cognito.verify_software_token(Session=session, UserCode=digits)
            break
        except (cognito.exceptions.EnableSoftwareTokenMFAException,
                cognito.exceptions.CodeMismatchException):
            print("That code didn't work. Wait for the next one and try again.")
    cognito.admin_respond_to_auth_challenge(
        UserPoolId=POOL, ClientId=client_id, ChallengeName="MFA_SETUP",
        Session=done["Session"], ChallengeResponses={"USERNAME": username})
    cognito.admin_set_user_mfa_preference(
        UserPoolId=POOL, Username=username, SoftwareTokenMfaSettings={"Enabled": True, "PreferredMfa": True})
    print("Authenticator app registered.")


def reenrol(args):
    # The old voiceprint stays valid until the new one is complete.
    open_enrolment(args.username)
    cognito.admin_user_global_sign_out(UserPoolId=POOL, Username=args.username)


def remove(args):
    sub = sub_of(args.username)
    if input(f"Permanently delete {args.username} and their voiceprint? Type the username: ") != args.username:
        sys.exit("Stopped. Nothing was deleted.")
    for prefix in ("VOICE", "PENDING", "ENROL", "LOCK"):
        table.delete_item(Key={"pk": f"{prefix}#{sub}"})
    cognito.admin_delete_user(UserPoolId=POOL, Username=args.username)
    print("Deleted.")


def show(_args):
    for page in cognito.get_paginator("list_users").paginate(UserPoolId=POOL):
        for user in page["Users"]:
            sub = next(a["Value"] for a in user["Attributes"] if a["Name"] == "sub")
            enrolled = "Item" in table.get_item(Key={"pk": f"VOICE#{sub}"}, ProjectionExpression="pk")
            print(f"{user['Username']:24} {'enabled' if user['Enabled'] else 'disabled':9}"
                  f" {'voice enrolled' if enrolled else 'voice not enrolled'}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(required=True)
    for name, action in (("add", add), ("reenrol", reenrol), ("remove", remove), ("list", show)):
        command = commands.add_parser(name)
        command.set_defaults(action=action)
        if name != "list":
            command.add_argument("username")
        if name == "add":
            command.add_argument("--email", required=True)
    args = parser.parse_args()
    try:
        args.action(args)
    except ClientError as error:
        sys.exit(f"AWS refused the request: {error}")


if __name__ == "__main__":
    main()
