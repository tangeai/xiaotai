"""Fault injection through the room controller and MQTT adapter interfaces."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


def replay(body, signal=False):
    with tempfile.TemporaryDirectory() as directory:
        source = Path(directory) / 'test.c'
        source.write_text('#define main existing_suite\n#include "' +
                          str(ROOT / 'product/tests/test_room_resilience.c') +
                          '"\n#undef main\n' + body)
        executable = Path(directory) / 'test'
        subprocess.run(['cc', '-std=c11', '-Wall', '-Werror',
                        '-I' + str(ROOT / 'product/include'), '-I/usr/include/cjson',
                        str(source), str(ROOT / 'product/src/xiaotai_room.c'),
                        *([str(ROOT / 'product/src/xiaotai_signal.c')] if signal else []),
                        '-lcjson', '-o', str(executable)], check=True, capture_output=True)
        result = subprocess.run([str(executable)], capture_output=True, text=True)
        assert result.returncode == 0, result.stderr


class RoomAsyncRecovery(unittest.TestCase):
    def test_lost_assignment_and_leave_results_expire_without_polling(self):
        replay(r'''
int main(void) {
    fixture_t f={0}; xiaotai_room_t room=active_room(&f);
    room.joined=false; room.runtime_generation=0;
    xiaotai_room_action(&room,XIAOTAI_ROOM_ACTION_SYNC,NULL);
    xiaotai_room_tick(&room); assert(room.request_pending);
    f.now_ms=60000; xiaotai_room_tick(&room);
    assert(!room.request_pending && f.assignment_requests==1);
    assert(xiaotai_room_action(&room,XIAOTAI_ROOM_ACTION_LEAVE,NULL)==0);
    f.now_ms+=60000; xiaotai_room_tick(&room);
    assert(!room.request_pending && !room.leave_pending);
    assert(f.assignment_requests==1);
}
''')

    def test_pending_http_cannot_extend_lease(self):
        replay(r'''
int main(void) {
    fixture_t f={.now_ms=1000}; xiaotai_room_t room=active_room(&f);
    room.lease_deadline_ms=1000; room.request_pending=true;
    xiaotai_room_tick(&room); xiaotai_room_tick(&room);
    assert(f.transport_disconnects==1);
}
''')

    def test_join_timeout_disconnects_once(self):
        replay(r'''
int main(void) {
    fixture_t f={.now_ms=1000}; xiaotai_room_t room=active_room(&f);
    room.joined=false; room.connecting=true;
    xiaotai_room_handle_connected(&room,room.generation);
    f.now_ms=61000; xiaotai_room_tick(&room); xiaotai_room_tick(&room);
    assert(f.transport_disconnects==1);
    xiaotai_room_handle_disconnected(&room,room.generation,-1);
    assert(!room.connecting && f.media_releases==1);
}
''')

    def test_duplicate_and_late_join_do_not_start_media(self):
        replay(r'''
int main(void) {
    fixture_t f={0}; xiaotai_room_t room=active_room(&f);
    const char *join="{\"id\":1,\"result\":{\"session_id\":\"s\","
        "\"input_audio\":{\"codec\":\"g711a\",\"sample_rate\":8000,\"channels\":1},"
        "\"output_audio\":{\"codec\":\"g711a\",\"sample_rate\":8000,\"channels\":1}}}";
    xiaotai_room_handle_command(&room,room.generation,join);
    assert(f.media_starts==0 && f.transport_disconnects==0);
    room.joined=false; room.connecting=true; room.foreground=false;
    xiaotai_room_handle_command(&room,room.generation,join);
    assert(f.media_starts==0);
}
''')


if __name__ == '__main__':
    unittest.main()
