# Sheila backend: deployment guide

This deploys the AWS side of Sheila to Sydney (`ap-southeast-2`). You can test all of it from a laptop before any ESP32 firmware exists.

**Before you rely on it:** the code passes its automated tests and the CloudFormation template is valid, but it hasn't been deployed to a live AWS account yet. Step 7 is the real test. Finish it before you add other users.

## What gets created

| Part | AWS service |
|---|---|
| Users, password, authenticator code | Cognito user pool, with no self sign-up |
| Voice step of the sign-in | 3 Lambda functions called by Cognito |
| Speaker check | Lambda container with a speaker model, plus an S3 bucket for clips |
| Voiceprints and lockouts | DynamoDB table encrypted with its own KMS key |
| Conversation | Bedrock AgentCore Runtime, which calls Transcribe, Bedrock and Polly |
| Model menu and logos | S3 bucket |

## 1. Install the prerequisites

- An AWS account, with a CLI profile that has administrator access
- AWS CLI v2
- Node.js 22 or later
- Python 3.12 or later
- Docker, running, with Buildx

Run the commands in macOS, Linux or WSL on Windows.

Both containers are built for ARM64. Docker Desktop handles that on any computer. On an Intel or AMD computer with Docker Engine for Linux, run this once:

```bash
docker run --privileged --rm tonistiigi/binfmt --install arm64
```

## 2. Set up the project

```bash
cd sheila-backend
npm ci
python3 -m venv .venv && source .venv/bin/activate
pip install -r tools/requirements.txt

export AWS_PROFILE=your-profile
export AWS_REGION=ap-southeast-2
aws sts get-caller-identity      # check that this is the right account
```

On Linux, also install PortAudio for the microphone test: `sudo apt install libportaudio2`.

## 3. Check the models

```bash
python tools/check_models.py
```

This sends one short question to each model in `config/models.json` and checks that its AU or Global label is true. Every line should say `OK`.

If a model fails:

- **Access denied for Claude:** open the model in the Bedrock console and submit Anthropic's one-time use case form.
- **Access denied for another model:** check that your profile can accept AWS Marketplace subscriptions.
- **Not available or not found:** copy the current ID from the model's page in the Bedrock User Guide, or remove the model from the file.

## 4. Choose your settings

These are in `cdk.json`:

| Setting | Default | What it does |
|---|---|---|
| `allowGlobalModels` | `true` | `false` removes every model that can process questions outside Australia |
| `fullSignInDays` | `30` | Days before a device needs the password, code and voice sign-in again |
| `voiceThreshold` | `0.55` | How close a voice must be to match. Higher is stricter. See step 8 |
| `pollyVoice` | `Olivia` | Sheila's voice |

Decide on `allowGlobalModels` now. With the default, Amazon Nova and OpenAI questions can leave Australia.

**Opt out of AWS keeping your audio.** By default, AWS may store the audio that Transcribe processes, including voice checks, to improve its AI services. To stop this, turn on an [AI services opt-out policy](https://docs.aws.amazon.com/organizations/latest/userguide/orgs_manage_policies_ai-opt-out.html) in AWS Organizations. This project can't do it for you, because it's set for the whole organisation. Do it before you enrol anyone.

To show logos, add each vendor's official PNG to `config/logos/` using the file names in `config/models.json`. This is optional.

## 5. Deploy

```bash
npx cdk bootstrap                # once per account and region
npx cdk diff                     # review what will be created
npm run deploy
```

CDK lists the permissions it will create and asks you to confirm. When it finishes, the IDs that the tools and the firmware need are in `outputs.json`. That file holds no passwords or keys.

## 6. Add yourself as the first user

Have an authenticator app ready, such as Google Authenticator, Microsoft Authenticator or 1Password.

```bash
python tools/users.py add yourname --email you@example.com
```

This asks for consent to store a voiceprint, sets a password, shows a QR code for the authenticator app and opens voice enrolment for 24 hours.

Do this in person for every user. Whoever signs in during those 24 hours with the password and code sets the voiceprint.

## 7. Test it from your laptop

```bash
python tools/sign_in.py yourname
```

| Check | Expected result |
|---|---|
| First sign-in | Password, code, then three sets of digits to read, then `Signed in` |
| Second sign-in | Password, code, then one set of digits |
| Pick a model | Sheila greets you aloud in an Australian voice |
| Ask a question | Your words appear as you speak, then a spoken answer |
| Ask a follow-up | She remembers the last question |

Then check that it keeps the wrong people out:

| Check | Expected result |
|---|---|
| Someone else reads the digits | Three failures, then the sign-in ends |
| You read the wrong digits | Same |
| `python tools/sign_in.py yourname --recheck-voice` | After 5 minutes, Sheila asks for your voice again before showing the models |
| The password-only sign-in below | An error saying that the flow isn't enabled |

```bash
aws cognito-idp initiate-auth --auth-flow USER_PASSWORD_AUTH \
  --client-id "$(node -p "require('./outputs.json').SheilaBackend.DeviceClientId")" \
  --auth-parameters USERNAME=yourname,PASSWORD=wrong
```

## 8. Tune the voice match

The default threshold comes from a small set of sample recordings, not your users or the device's microphones. Every check logs its score:

```bash
aws logs tail "$(node -p "require('./outputs.json').SheilaBackend.SpeakerCheckLogGroup")" \
  --since 1d --format short | grep '"score"'
```

Collect about 10 sign-ins from each user, plus attempts by other people reading the digits on their account. Set `voiceThreshold` between the two groups of scores and deploy again. If the groups overlap, lean strict: a real user can retry.

Repeat this on the real device and re-enrol everyone there, because a different microphone changes the scores.

## Day-to-day tasks

| Task | How |
|---|---|
| List users | `python tools/users.py list` |
| Record a voice again | `python tools/users.py reenrol jane`. This also signs them out everywhere |
| Lost device | `aws cognito-idp admin-user-global-sign-out --user-pool-id POOL_ID --username jane` |
| Remove a user and their voiceprint | `python tools/users.py remove jane` |
| Lost phone or forgotten password | Remove the user, then add them again |
| Add or change a model | Edit `config/models.json`, run `python tools/check_models.py`, then `npm run deploy` |
| Service logs | CloudWatch log groups that start with `/aws/bedrock-agentcore/runtimes/sheila` |

## If something goes wrong

| Problem | Likely cause |
|---|---|
| Docker build fails with `exec format error` | ARM64 emulation is missing. See step 1 |
| Docker build can't pull the base image | Run `docker logout public.ecr.aws` and try again |
| Sign-in fails straight after the code | Look at the `DefineAuth` function's log. `"outcome": "refused"` lists the steps that Cognito reported |
| `Voice not enrolled` | Enrolment wasn't opened or ran out. Run `users.py reenrol` |
| `CERTIFICATE_VERIFY_FAILED` on a Mac | Your copy of `tools/sign_in.py` is out of date. The current one uses its own root certificates |
| Sign-in repeats `Still checking` | Look at the `SpeakerCheck` function's log |
| Your own voice is refused | Check the score in the log. `"reason": "digits"` means the numbers were misheard |
| `Too many failed voice checks` | Six failures lock the voice check for 15 minutes |
| HTTP 401 or 403 from the WebSocket | The access token is over an hour old, or came from the wrong app client |
| One model fails and others work | Run `python tools/check_models.py` |

## Costs

Almost everything is billed by use, mainly Bedrock, Polly, Transcribe and AgentCore. The KMS key has a small fixed monthly charge, and stored container images cost a little. Set an alert in AWS Budgets before you share the device.

## Security notes

- **Voice is the third check, never the only one.** A cloned voice could read the random digits. Between full sign-ins, the device's stored refresh token and the voice check are the only two factors, so the firmware must keep that token in encrypted flash.
- **Access tokens last up to an hour.** Removing a user or signing them out blocks new connections at once, but a conversation already open can run for up to 60 minutes.
- **Voice clips** in this project's S3 bucket are deleted as soon as they are scored, and within about a day or two if scoring never runs. Voiceprints stay until you remove the user.
- **Amazon Transcribe can keep audio.** By default, AWS may store what Transcribe processes to improve its services, possibly outside Sydney. Step 4 says how to opt out.
- **Questions and answers** aren't stored by this code. Bedrock model invocation logging would store them if your account has it turned on.

## Remove everything

This permanently deletes every user and voiceprint.

```bash
POOL=$(node -p "require('./outputs.json').SheilaBackend.UserPoolId")
TABLE=$(node -p "require('./outputs.json').SheilaBackend.TableName")
KEY=$(aws dynamodb describe-table --table-name "$TABLE" --query Table.SSEDescription.KMSMasterKeyArn --output text)

aws cloudformation update-termination-protection --stack-name SheilaBackend --no-enable-termination-protection
npx cdk destroy

# Kept on purpose by the step above, so that a mistake can't delete them:
aws cognito-idp update-user-pool --user-pool-id "$POOL" --deletion-protection INACTIVE --mfa-configuration OFF
aws cognito-idp delete-user-pool --user-pool-id "$POOL"
aws dynamodb update-table --table-name "$TABLE" --no-deletion-protection-enabled
aws dynamodb wait table-exists --table-name "$TABLE"
aws dynamodb delete-table --table-name "$TABLE"
aws kms schedule-key-deletion --key-id "$KEY" --pending-window-in-days 7
```

## Running the tests

```bash
pip install -r tests/requirements.txt
npm test
```

The real-voice test is skipped unless you supply the model and sample recordings. `tests/test_speaker.py` says how.
