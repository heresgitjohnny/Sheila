"""Turning a streamed answer into sentences, and sentences into speech."""
import re

SAMPLE_RATE = 16000
MAX_CHARS = 2000  # Polly accepts up to 3000 per request

_END = re.compile(r"(?<=[.!?])[\"')\]]*\s+|\n+")


def plain(text):
    """Remove Markdown that a model may add, so it isn't read out."""
    text = re.sub(r"\[([^\]]+)\]\([^)]+\)", r"\1", text)
    return re.sub(r"[*_`#|]+", "", text).strip()


class Sentences:
    """Collects streamed text and releases it a sentence at a time."""

    def __init__(self, shortest=25):
        self._buffer = ""
        self._shortest = shortest  # keeps "Dr. " or "1. " attached to what follows

    def add(self, text):
        self._buffer += text
        out, start = [], 0
        for match in _END.finditer(self._buffer):
            if match.end() - start >= self._shortest:
                out.append(self._buffer[start:match.end()])
                start = match.end()
        self._buffer = self._buffer[start:]
        while len(self._buffer) > MAX_CHARS:
            cut = self._buffer.rfind(" ", 0, MAX_CHARS) + 1 or MAX_CHARS
            out.append(self._buffer[:cut])
            self._buffer = self._buffer[cut:]
        return [s for s in map(plain, out) if s]

    def rest(self):
        text, self._buffer = plain(self._buffer), ""
        return [text] if text else []


def synthesise(polly, voice, text):
    """16 kHz mono 16-bit PCM."""
    return polly.synthesize_speech(
        Engine="generative", VoiceId=voice, LanguageCode="en-AU",
        OutputFormat="pcm", SampleRate=str(SAMPLE_RATE), Text=text,
    )["AudioStream"].read()
