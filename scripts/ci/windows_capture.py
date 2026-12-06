"""Read bytes from the owned Windows capture and verify the complete PNG."""
import hashlib
from io import BytesIO
from pathlib import PurePosixPath


def attempt_file(attempt, reference):
    if not isinstance(reference, str):
        raise RuntimeError('Windows screenshot is missing its actual capture')
    relative = PurePosixPath(reference)
    if relative.is_absolute() or any(c in reference for c in '\\:') or any(
            part in ('', '.', '..') for part in reference.split('/')):
        raise RuntimeError(f'Windows screenshot link is outside its attempt: {reference}')
    actual = attempt.joinpath(*relative.parts)
    if actual.resolve() != actual or actual.is_symlink() or actual.is_junction():
        raise RuntimeError(f'Windows screenshot link is redirected: {actual}')
    return actual


def decode_capture(attempt, reference):
    from PIL import Image

    actual = attempt_file(attempt, reference)
    try:
        if not actual.is_file() or actual.stat().st_nlink != 1:
            raise ValueError('Capture is missing or is not a private file')
        capture = actual.read_bytes()
        with Image.open(BytesIO(capture), formats=['PNG']) as image:
            # Metadata access alone does not decode the PNG's pixels.
            image.verify()
        with Image.open(BytesIO(capture), formats=['PNG']) as image:
            image.load()
            size = image.size
    except (OSError, SyntaxError, ValueError, Image.DecompressionBombError) as error:
        raise RuntimeError(f'Windows screenshot could not be fully decoded: {actual}: {error}') from error
    return dict(sha256=hashlib.sha256(capture).hexdigest(), decodedSize=list(size))
