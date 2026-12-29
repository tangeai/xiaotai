"""Compute independent service rates. No data is an unknown, never 100%."""
COUNTERS = 'ms cam_ms enc_ok wait_poll send_calls send_busy dec_calls dec_ok shown first_take'.split()

def fraction(ok,total):
    return dict(count=ok,total=total,percent=round(100.0*ok/total,2) if total else None)

def speed(frames,ms,target):
    if ms<=0:
        return None
    # A 75.001 s window contains approximately 900 periods at 12 Hz.
    # Round the slot count to nearest, avoiding inflated totals from an
    # incomplete final period. Expose counts as well as unrounded-time FPS.
    nominal=(ms*target+500)//1000
    return dict(**fraction(frames,nominal),fps=round(frames*1000/ms,3),
                target_fps=target,duration_ms=ms)

def summarize(row, *, peer_received=None, duration_ms=None):
    must = ('target rx_target tx rx enc_error pre_skip tx_skip send_error '
            'ms cam_ms enc_ok send_calls dec_calls dec_ok shown').split()
    if any(type(row.get(k)) is not int or row[k]<0 for k in must):
        raise ValueError('missing or invalid counters')
    tx,rx=row['tx'],row['rx']
    enc,calls,dec,shown=(row[k] for k in ('enc_ok','send_calls','dec_ok','shown'))
    ms = row['ms'] if duration_ms is None else duration_ms
    hz,draw=row['target'],row['rx_target']
    if not (ms>0 and hz>0 and draw>0 and row['cam_ms']<=row['ms']
            and tx<=calls<=enc and tx+row['send_error']==calls
            and row['pre_skip']+row['enc_error']+enc==row['tx_skip']+tx
            and shown<=rx<=dec<=row['dec_calls']):
        raise ValueError('inconsistent frame totals')
    if peer_received is not None and not 0<=peer_received<=tx:
        raise ValueError('inconsistent peer count')
    return dict(
        encode=fraction(enc,enc+row['enc_error']),
        sdk_accepted=fraction(tx,calls),
        submitted_per_encoded=fraction(tx,enc),
        peer_received_per_accepted=(None if peer_received is None else fraction(peer_received,tx)),
        decode=fraction(dec,row['dec_calls']),
        published_per_decoded=fraction(rx,dec),
        displayed_per_published=fraction(shown,rx),
        encode_cadence=speed(enc,ms,hz),
        tx_cadence=speed(tx,ms,hz),
        tx_camera_on=speed(tx,row['cam_ms'],hz),
        peer_cadence=(None if peer_received is None else speed(peer_received,ms,hz)),
        decode_cadence=speed(dec,ms,draw),
        display_cadence=speed(shown,ms,draw))
