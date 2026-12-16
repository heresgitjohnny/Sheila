"""Amazon Transcribe streaming, Australian English, 16 kHz mono 16-bit PCM."""
import asyncio

import boto3
from amazon_transcribe.auth import CredentialResolver, Credentials
from amazon_transcribe.client import TranscribeStreamingClient

SAMPLE_RATE = 16000
CHUNK = 3200  # 100 ms


class _Boto3Credentials(CredentialResolver):
    """Use the same credentials as boto3, wherever the code runs."""

    async def get_credentials(self):
        frozen = boto3.Session().get_credentials().get_frozen_credentials()
        return Credentials(frozen.access_key, frozen.secret_key, frozen.token)


async def transcribe(chunks, region, on_text=None):
    """Transcribe an async iterator of PCM chunks and return the final text.

    on_text(text, final) is awaited each time the running transcript changes.
    """
    client = TranscribeStreamingClient(region=region, credential_resolver=_Boto3Credentials())
    stream = await client.start_stream_transcription(
        language_code="en-AU",
        media_sample_rate_hz=SAMPLE_RATE,
        media_encoding="pcm",
        enable_partial_results_stabilization=True,
        partial_results_stability="medium",
    )

    async def send():
        try:
            async for chunk in chunks:
                for i in range(0, len(chunk), CHUNK):
                    await stream.input_stream.send_audio_event(audio_chunk=chunk[i:i + CHUNK])
        finally:
            await stream.input_stream.end_stream()

    async def receive():
        done = []
        async for event in stream.output_stream:
            for result in getattr(getattr(event, "transcript", None), "results", None) or []:
                if not result.alternatives:
                    continue
                text = result.alternatives[0].transcript
                if not result.is_partial:
                    done.append(text)
                    text = ""
                if on_text:
                    await on_text(" ".join([*done, text]).strip(), not result.is_partial)
        return " ".join(done).strip()

    sender = asyncio.create_task(send())
    try:
        text = await receive()
        await sender
        return text
    finally:
        sender.cancel()
