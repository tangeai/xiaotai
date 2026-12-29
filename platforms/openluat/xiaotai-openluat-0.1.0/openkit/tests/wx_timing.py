"""Synthetic timing inputs, real ARM video task. No external I/O."""
if __name__=='__main__':
    import hashlib
    import ui_replay as ui
    import behavior_replay, wx_video_replay
    print('WX scheduling simulation only',hashlib.sha256((ui.work/'dist'/ui.ver/'xiaotai-app.bin').read_bytes()).hexdigest(),flush=True)
    entry=behavior_replay.check(ui.m,ui.sym,ui.hook)
    wx_video_replay.check(ui,entry,timing=True)
