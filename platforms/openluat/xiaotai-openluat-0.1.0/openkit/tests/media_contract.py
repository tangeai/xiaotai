"""Select the expected media behaviour independently of public numbering.

Only the replay workload and the expected counters use this mapping.
All ARM images, log version checks and reports use the real version string.
"""
def media_contract(version):
    parsed = tuple(int(part) for part in version.split('.'))
    if len(parsed) != 3:
        raise ValueError('Expected a three-part application version')
    # Public beta numbering restarted at 0.1.0. This release uses all of
    # the adaptive JPEG and queue handling introduced through lab 0.8.7.
    return (0, 8, 7) if parsed == (0, 1, 0) else parsed
