import threading

import logging

from app import mqtt_service as module
from app.v3_protocol import AUDIO_END, Frame, decode_frame, decode_ack, encode_frame
from test_audio_group_commit import service, chunk, end
from types import SimpleNamespace


def test_slow_end_does_not_block_mqtt_or_ack_before_wav_commit(tmp_path, monkeypatch, caplog):
    caplog.set_level(logging.INFO, logger='uvicorn.error')
    svc = service(tmp_path, False)
    pcm = b'\x00\x01' * 16000
    for seq in range(80):
        svc._handle_v3_frame('F407_1', chunk(seq, pcm, 80))
    svc._client.published.clear()
    entered, release, returned = threading.Event(), threading.Event(), threading.Event()
    original = module.assemble_wav_if_complete
    assemblies = []
    def slow(*args, **kwargs):
        assemblies.append(1)
        entered.set()
        assert release.wait(5)
        return original(*args, **kwargs)
    monkeypatch.setattr(module, 'assemble_wav_if_complete', slow)
    def request():
        svc._on_message(None, None, SimpleNamespace(topic='gateway/F407_1/up', payload=end(pcm, 80)))
        returned.set()
    caller = threading.Thread(target=request)
    try:
        caller.start()
        assert entered.wait(3)
        assert returned.wait(1), 'MQTT callback blocked on WAV assembly'
        assert not svc._client.published
        # Another END can be received while the first one is still processing.
        original_end = decode_frame(end(pcm, 80))
        retransmitted = encode_frame(Frame(original_end.flags | 8, original_end.device_id,
            original_end.sequence, original_end.command, original_end.payload))
        svc._on_message(None, None, SimpleNamespace(topic='gateway/F407_1/up', payload=retransmitted))
        assert not svc._client.published
        release.set()
        svc._audio_writer.jobs.join()
        assert len(assemblies) == 1
        assert svc.database.get_audio_capture('123')['status'] == 'READY'
        acks = [decode_ack(decode_frame(raw).payload) for raw in svc._client.published]
        assert [a['original_command'] for a in acks] == [AUDIO_END, AUDIO_END]
        assert [a['original_sequence'] for a in acks] == [200, 200]
        assert [a['result_code'] for a in acks] == [0, 1]
        assert any('AUDIO END device=F407_1 capture=123' in message and 'wav=' in message
                   for message in caplog.messages)
    finally:
        release.set()
        caller.join(3)
        svc._audio_writer.close()


def test_failed_wav_commit_never_sends_successful_end_ack(tmp_path, monkeypatch):
    svc = service(tmp_path, False)
    pcm = b'\x00\x01' * 16000
    for seq in range(80):
        svc._handle_v3_frame('F407_1', chunk(seq, pcm, 80))
    svc._client.published.clear()
    def fail(*args, **kwargs):
        raise OSError('injected WAV fsync failure')
    monkeypatch.setattr(module, 'assemble_wav_if_complete', fail)
    try:
        svc._on_message(None, None, SimpleNamespace(topic='gateway/F407_1/up', payload=end(pcm, 80)))
        svc._audio_writer.jobs.join()
        assert not svc._client.published
        assert svc.database.get_audio_capture('123')['status'] != 'READY'
        assert 'injected WAV fsync failure' in svc.state.last_error
    finally:
        svc._audio_writer.close()
