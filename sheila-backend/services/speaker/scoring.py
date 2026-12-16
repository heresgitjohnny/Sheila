"""Audio checks, spoken-digit matching and speaker embeddings."""
import io
import os
import re
import wave
from functools import lru_cache

import numpy as np

SAMPLE_RATE = 16000
MIN_SECONDS, MAX_SECONDS = 1.5, 20
MODEL_NAME = "wespeaker_en_voxceleb_resnet34_LM"

_WORDS = {
    "zero": "0", "oh": "0", "o": "0", "one": "1", "won": "1", "two": "2", "to": "2", "too": "2",
    "three": "3", "four": "4", "for": "4", "five": "5", "six": "6", "seven": "7",
    "eight": "8", "ate": "8", "nine": "9",
}


class BadClip(ValueError):
    """The recording can't be used. This is not counted as a failed voice match."""


def read_wav(data):
    try:
        with wave.open(io.BytesIO(data)) as clip:
            if (clip.getnchannels(), clip.getsampwidth(), clip.getframerate()) != (1, 2, SAMPLE_RATE):
                raise BadClip("expected 16 kHz mono 16-bit audio")
            pcm = clip.readframes(clip.getnframes())
    except (wave.Error, EOFError) as error:
        raise BadClip("not a WAV file") from error
    seconds = len(pcm) / 2 / SAMPLE_RATE
    if not MIN_SECONDS <= seconds <= MAX_SECONDS:
        raise BadClip(f"clip is {seconds:.1f} s long")
    samples = np.frombuffer(pcm, dtype="<i2").astype(np.float32) / 32768
    if np.sqrt(np.mean(samples ** 2)) < 0.002:
        raise BadClip("clip is silent")
    return pcm, samples


def spoken_digits(text):
    """'Four, eight 29' -> '4829'. Anything that isn't a digit is ignored."""
    out = []
    for token in re.findall(r"[a-z]+|\d", text.lower()):
        out.append(token if token.isdigit() else _WORDS.get(token, ""))
    return "".join(out)


def digits_match(expected, heard):
    """Allow one transcription slip (a wrong, missing or extra digit)."""
    row = list(range(len(heard) + 1))
    for i, want in enumerate(expected, 1):
        previous, row[0] = row[0], i
        for j, got in enumerate(heard, 1):
            previous, row[j] = row[j], min(row[j] + 1, row[j - 1] + 1, previous + (want != got))
    return row[-1] <= 1


@lru_cache(maxsize=1)
def _extractor():
    import sherpa_onnx
    return sherpa_onnx.SpeakerEmbeddingExtractor(sherpa_onnx.SpeakerEmbeddingExtractorConfig(
        model=os.environ.get("SPEAKER_MODEL", "/opt/model.onnx"), num_threads=2))


def embed(samples):
    extractor = _extractor()
    stream = extractor.create_stream()
    stream.accept_waveform(SAMPLE_RATE, samples)
    stream.input_finished()
    return normalise(np.array(extractor.compute(stream), dtype=np.float32))


def normalise(vector):
    return vector / np.linalg.norm(vector)


def to_bytes(vector):
    return vector.astype("<f4").tobytes()


def from_bytes(data):
    return np.frombuffer(data, dtype="<f4")


def centre(vectors):
    return normalise(np.mean(vectors, axis=0))


def similarity(a, b):
    return float(np.dot(a, b))
