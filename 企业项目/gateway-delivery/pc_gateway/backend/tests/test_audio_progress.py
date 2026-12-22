import json
from types import SimpleNamespace

from app.audio_progress import audio_progress


def row(**kw):
    return dict(capture_id='123', device_id='F407_1', status='UPLOADING',
                pcm_bytes=0, packet_total=3, packet_seen_hex='5', **kw)


def test_durable_group_lengths_not_preallocated_size(tmp_path):
    settings = SimpleNamespace(audio_dir=tmp_path)
    directory = tmp_path / 'F407_1_123_group'
    directory.mkdir()
    (directory / 'capture.pcm').write_bytes(b'\0' * 18)
    (directory / 'received.json').write_text(json.dumps(
        dict(total=3, received={'0': [8, 0], '2': [2, 0]})))
    capture = row()
    result = audio_progress(settings, capture)
    assert (result['received_pcm_packets'], result['received_pcm_bytes']) == (2, 10)
    assert 'received_pcm_bytes' not in capture


def test_in_memory_commit_progress_and_retransmission(tmp_path):
    settings = SimpleNamespace(audio_dir=tmp_path)
    durable = {2: [2, 0], 0: [8, 0]}
    first = audio_progress(settings, row(), durable=durable)
    assert audio_progress(settings, row(), durable=durable) == first
    durable[1] = [8, 0]
    result = audio_progress(settings, row(), durable=durable)
    assert (result['received_pcm_packets'], result['received_pcm_bytes']) == (3, 18)


def test_legacy_files_out_of_order_and_partial_temp(tmp_path):
    directory = tmp_path / '123_chunks'
    directory.mkdir()
    (directory / '000002.pcm').write_bytes(b'12')
    (directory / '000000.pcm').write_bytes(b'12345678')
    (directory / '000001.tmp').write_bytes(b'12345678')
    result = audio_progress(SimpleNamespace(audio_dir=tmp_path), row())
    assert (result['received_pcm_packets'], result['received_pcm_bytes']) == (2, 10)


def test_missing_or_corrupt_evidence_is_unknown(tmp_path):
    settings = SimpleNamespace(audio_dir=tmp_path)
    assert audio_progress(settings, row())['received_pcm_bytes'] is None
    directory = tmp_path / 'F407_1_123_group'
    directory.mkdir()
    (directory / 'received.json').write_text('{bad json')
    assert audio_progress(settings, row())['received_pcm_bytes'] is None
    capture = row()
    capture.update(status='READY', pcm_bytes=18)
    assert audio_progress(settings, capture)['received_pcm_bytes'] == 18
