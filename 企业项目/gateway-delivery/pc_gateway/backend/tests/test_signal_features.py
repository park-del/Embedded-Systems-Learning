import math
import struct

import pytest

from app.signal_features import decode_signal_summary
from app.v3_protocol import V3ProtocolError, encode_frame, decode_frame, Frame


def packet():
    data=bytearray(432)
    struct.pack_into('>BBHHHIIIIIfff',data,0,1,1,512,16000,64,1000,1032,512,1,0,.1,1000,.01)
    struct.pack_into('>5f',data,40,0,.01,0,0,0)
    struct.pack_into('>5H',data,60,0,10000,0,0,0)
    for group in range(64):
        struct.pack_into('>Hh',data,72+4*group,4*group+4,-1000 if group==7 else -8000)
    return data


def test_compressed_real_bins_units_timing_and_old_v3_envelope():
    value=decode_signal_summary(packet(),'2026-11-08T00:00:00+00:00')
    spectrum=value['audio_spectrum']
    assert spectrum['magnitudes_dbfs'][7]==-10
    assert spectrum['frequencies_hz'][7]==1000
    assert spectrum['frequencies_hz'][-1]==8000
    assert spectrum['captured_at']=='2026-11-07T23:59:59.968000+00:00'
    assert sum(spectrum['band_energy_pct'])==100
    raw=encode_frame(Frame(0,1,9,0x8017,bytes(packet())))
    assert decode_frame(raw).payload==packet()


def packet_v2():
    data = packet() + bytearray(36)
    data[0] = 2
    data[71] = 7
    struct.pack_into('>IIIIHHBBBBfffI', data, 328, 1, 1000, 2000, 16000, 100, 7,
                     1, 1, 2, 1, 76, 58, 70.6, 30)
    struct.pack_into('>I', data, 12, 2300)
    struct.pack_into('>5f5h6B', data, 432, .002, .004, .003, .001, .001,
                     -75, 900, 700, 25, 10, 80, 70, 15, 2, 4, 0x35)
    return data


def test_v2_keeps_actual_window_band_power_separate_from_fft_snapshot():
    value = decode_signal_summary(packet_v2(), '2026-11-08T00:00:00Z')
    assert value['signal_schema'] == 2
    features = value['signal_features']
    assert features['band_energy'][1] == pytest.approx(.01)
    window = features['fusion']
    assert window['band_energy'][1] == pytest.approx(.004)
    assert window['band_delta_db'] == [-.75, 9, 7, .25, .1]
    assert (window['rms_score'], window['fft_score'], window['audio_hit'], window['vibration_hit']) == (80, 70, True, True)
    assert (window['hit_windows'], window['valid_windows'], window['history_windows'], window['confirm_windows']) == (2, 4, 5, 3)
    assert decode_signal_summary(packet(), '2026-11-08T00:00:00Z')['signal_schema'] == 1


def test_v2_forwards_the_device_red_alarm_only_with_both_valid_hits():
    data = packet_v2()
    assert not decode_signal_summary(data, '2026-11-08T00:00:00Z')['signal_features']['fusion']['red_alarm']
    struct.pack_into('>f', data, 360, 81.0)
    data[464] = 31
    assert decode_signal_summary(data, '2026-11-08T00:00:00Z')['signal_features']['fusion']['red_alarm']
    data[464] = 23
    with pytest.raises(V3ProtocolError):
        decode_signal_summary(data, '2026-11-08T00:00:00Z')


def test_v2_does_not_expose_deltas_without_a_valid_baseline_or_audio_window():
    data = packet_v2()
    data[348] = 0
    data[464] = 10
    window = decode_signal_summary(data, '2026-11-08T00:00:00Z')['signal_features']['fusion']
    assert window['band_delta_db'] is None and window['band_energy'] is None
    assert window['audio_hit'] is None and window['vibration_hit'] is True
    data[464] = 15
    with pytest.raises(V3ProtocolError):
        decode_signal_summary(data, '2026-11-08T00:00:00Z')


@pytest.mark.parametrize('offset,fmt,value',[(0,'B',2),(2,'H',1024),(6,'H',63),(28,'f',float('nan')),
    (40,'f',1),(60,'H',20000),(72,'H',10),(74,'h',-20000),(350,'B',5)])
def test_invalid_summary(offset,fmt,value):
    data=packet();struct.pack_into('>'+fmt,data,offset,value)
    with pytest.raises(V3ProtocolError):decode_signal_summary(data,'2026-11-08T00:00:00Z')


def test_invalid_or_stale_source_does_not_invent_a_spectrum_and_handles_wrap():
    data=packet(); data[1]=0
    assert decode_signal_summary(data,'2026-11-08T00:00:00Z')['audio_spectrum'] is None
    data[1]=1;struct.pack_into('>II',data,8,0xfffffff0,16)
    assert decode_signal_summary(data,'2026-11-08T00:00:00Z')['audio_spectrum'] is not None
    struct.pack_into('>II',data,8,0,20000)
    assert decode_signal_summary(data,'2026-11-08T00:00:00Z')['audio_spectrum'] is None


def test_silence_ratios_and_length():
    data=packet();struct.pack_into('>f',data,36,0)
    struct.pack_into('>5f',data,40,0,0,0,0,0);struct.pack_into('>5H',data,60,0,0,0,0,0)
    spectrum=decode_signal_summary(data,'2026-11-08T00:00:00Z')['audio_spectrum']
    assert spectrum['band_energy_pct']==[0]*5
    with pytest.raises(V3ProtocolError):decode_signal_summary(data[:-1],'2026-11-08T00:00:00Z')


def test_existing_fusion_control_flags_are_forwarded():
    data = packet()
    legacy = decode_signal_summary(data, '2026-11-08T00:00:00Z')['signal_features']['fusion']
    assert legacy['enabled'] is False and legacy['calibrating'] is False
    data[70] = 1
    data[71] = 7
    fusion = decode_signal_summary(data, '2026-11-08T00:00:00Z')['signal_features']['fusion']
    assert fusion['enabled'] is True and fusion['calibrating'] is True
    data[71] = 8
    with pytest.raises(V3ProtocolError):
        decode_signal_summary(data, '2026-11-08T00:00:00Z')
