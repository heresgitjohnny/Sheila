import os
import sys
from pathlib import Path

import boto3
import pytest
from moto import mock_aws

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "services"))
os.environ.update(
    AWS_REGION="ap-southeast-2", AWS_DEFAULT_REGION="ap-southeast-2", AWS_ACCESS_KEY_ID="test",
    AWS_SECRET_ACCESS_KEY="test", TABLE="t", CLIPS_BUCKET="clips", CONFIG_BUCKET="sheila-config",
    SPEAKER_FUNCTION="speaker", DEVICE_CLIENT_ID="device", POLLY_VOICE="Olivia")


@pytest.fixture
def aws():
    from auth import handlers
    from shared import challenges
    with mock_aws():
        for cached in (challenges.table, handlers._s3):
            cached.cache_clear()
        boto3.client("dynamodb").create_table(
            TableName="t", BillingMode="PAY_PER_REQUEST",
            KeySchema=[{"AttributeName": "pk", "KeyType": "HASH"}],
            AttributeDefinitions=[{"AttributeName": "pk", "AttributeType": "S"}])
        for bucket in ("clips", "sheila-config"):
            boto3.client("s3").create_bucket(
                Bucket=bucket, CreateBucketConfiguration={"LocationConstraint": "ap-southeast-2"})
        yield
