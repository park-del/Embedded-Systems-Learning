"""Read-only PCM progress from durable chunk lengths, excluding retransmissions."""
from __future__ import annotations

import json
import re
from pathlib import Path


def audio_progress(settings, capture, *, durable=None):
    if capture is None:
        return None
    row = dict(capture)
    total = row.get('packet_total')
    seen = row.get('packet_seen_hex')
    count = int(seen, 16).bit_count() if seen else (0 if total else None)
    received = None
    cid, device = str(row['capture_id']), str(row['device_id'])
    try:
        if durable is None:
            if not all(re.fullmatch(r'[A-Za-z0-9_-]+', value) for value in (cid, device)):
                raise ValueError('invalid capture key')
            meta = Path(settings.audio_dir) / f'{device}_{cid}_group' / 'received.json'
            if meta.is_file():
                obj = json.loads(meta.read_text(encoding='utf-8'))
                total = obj['total']
                durable = obj['received']
            else:
                chunks = Path(settings.audio_dir) / f'{cid}_chunks'
                durable = {int(p.stem): [p.stat().st_size] for p in chunks.glob('*.pcm')
                           if p.stem.isdecimal()}
        if durable:
            lengths = [int(info[0]) for seq, info in durable.items()
                       if int(seq) >= 0 and (total is None or int(seq) < total)]
            if len(lengths) != len(durable) or any(n <= 0 or n % 2 for n in lengths):
                raise ValueError('invalid durable PCM lengths')
            count, received = len(lengths), sum(lengths)
        elif not count:
            received = 0
    except (OSError, ValueError, TypeError, KeyError, IndexError):
        # Missing evidence is unknown, not an invented zero or a preallocated file size.
        received = None
    if row.get('status') == 'READY' and row.get('pcm_bytes', 0) > 0:
        received = row['pcm_bytes']
    row.update(received_pcm_packets=count, received_pcm_bytes=received, packet_total=total)
    return row
