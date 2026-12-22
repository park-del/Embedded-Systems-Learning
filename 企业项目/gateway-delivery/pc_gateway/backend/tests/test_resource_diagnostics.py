import struct
import pytest
from app.v3_protocol import decode_heartbeat, V3ProtocolError


def payload():
    return bytes(16) + struct.pack('>14I14H', 0x44470108, *([0] * 27))


def test_old_and_extended_heartbeat():
    assert 'heap_free' not in decode_heartbeat(payload())
    values = [0x44520108, 15360, 12000, 11000, 10, 123, 122, 1, 20000, 8, 2, 16, 532, 30] + [4096] * 8
    result = decode_heartbeat(payload() + struct.pack('>22I', *values))
    assert result['heap_free'] == 12000
    assert result['dma_half_interrupts'] == 123
    assert result['watchdog_enabled'] == 1
    assert result['stack_capacity_bytes'] == [4096] * 8


def test_rejects_truncated_or_unknown_extension():
    with pytest.raises(V3ProtocolError):
        decode_heartbeat(payload() + bytes(88))
    with pytest.raises(V3ProtocolError):
        decode_heartbeat(payload() + bytes(87))
