import pytest

from app.main import _parse_target_version
from app.ota_coordinator import _parse_version


@pytest.mark.parametrize('value', ['1.4.0', 'v1.4', 'v1.4.0.0', 'v1.4.0-beta', ' v1.4.0', 'v1.4.0 ', 'v1,4,0', 'v-1.4.0', 'v256.0.0'])
def test_target_version_rejects_invalid_input(value):
    assert _parse_target_version(value) is None


def test_target_survives_job_restore_with_same_binary_identity():
    uploaded = _parse_target_version('v1.4.0')
    restored = _parse_version('v1.4.0')
    assert uploaded is not None and restored is not None
    assert uploaded.packed == restored.packed == 0x01040000
