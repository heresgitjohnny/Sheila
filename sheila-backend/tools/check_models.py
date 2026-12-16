#!/usr/bin/env python3
"""Send one short question to every model in config/models.json and check where it can run.

Run this before deploying and after editing the list. Each call costs a fraction of a cent.
"""
import json
import sys
from pathlib import Path

import boto3
from botocore.exceptions import ClientError

REGION = "ap-southeast-2"
AUSTRALIA = {"ap-southeast-2", "ap-southeast-4"}
MODELS = json.loads((Path(__file__).resolve().parent.parent / "config/models.json").read_text())


def destinations(control, model_id):
    if not model_id.startswith(("global.", "au.", "apac.")):
        return {REGION}
    profile = control.get_inference_profile(inferenceProfileIdentifier=model_id)
    return {m["modelArn"].split(":")[3] or "anywhere" for m in profile["models"]}


def main():
    control = boto3.client("bedrock", region_name=REGION)
    runtime = boto3.client("bedrock-runtime", region_name=REGION)
    problems = 0
    for model in MODELS:
        try:
            regions = destinations(control, model["modelId"])
            request = {
                "modelId": model["modelId"],
                "system": [{"text": "Answer in one short sentence."}],
                "messages": [{"role": "user", "content": [{"text": "What is the capital of Australia?"}]}],
                "inferenceConfig": {"maxTokens": 2048},
            }
            if model.get("requestFields"):
                request["additionalModelRequestFields"] = model["requestFields"]
            text = "".join(
                e.get("contentBlockDelta", {}).get("delta", {}).get("text", "")
                for e in runtime.converse_stream(**request)["stream"]).strip()
            if not text:
                raise ValueError("the model returned no text")
            routing = "AU" if regions <= AUSTRALIA else "Global"
            if routing != model["routing"]:
                raise ValueError(f"routing is labelled {model['routing']} but it can run in: "
                                 + ", ".join(sorted(regions)))
            print(f"OK    {model['name']:20} {routing:7} {text[:60]}")
        except (ClientError, ValueError) as error:
            problems += 1
            print(f"FAIL  {model['name']:20} {error}")
    sys.exit(1 if problems else 0)


if __name__ == "__main__":
    main()
