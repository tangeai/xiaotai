"""RV1106 touch-room triggers and lease renewal, independently of wall-clock time."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest


CORE = Path(__file__).resolve().parents[2] / "firmware/rk/rv1106/luckfox-pico-ultra-w/vendor/device-core/src"


def function(source, name):
    match = re.search(r"^[\w *]+\b" + name + r"\([^;{}]*\)\s*\{", source, re.M)
    if not match:
        raise AssertionError(f"missing {name}")
    return source[match.start():source.index("\n}", match.end()) + 2]


class RoomAssignmentPolicy(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.room = (CORE / "tirtc_room.c").read_text(encoding="utf-8")
        cls.mqtt = (CORE / "device_flow.c").read_text(encoding="utf-8")

    def test_startup_reconnect_and_close_do_not_request_assignment(self):
        self.assertNotIn("on_room_assignment_changed", function(self.mqtt, "_perm_on_connect"))
        message = function(self.mqtt, "_perm_on_message")
        changed = message[message.index('strcmp(t,"room_assignment_changed")'):]
        arm, following = changed.split("} else if", 1)
        self.assertIn("on_room_assignment_changed", arm)
        self.assertNotIn("room_closed", arm)
        self.assertIn("on_room_closed", following)
        self.assertEqual(self.room.count("assignment_requested=1"), 2)
        self.assertNotIn("r->foreground=1", function(self.room, "room_create"))
        main = (CORE / "main.c").read_text(encoding="utf-8")
        self.assertIn("device_product_room_foreground(),0", function(main, "_start_room_with_product_intent"))
        self.assertIn("room view restore", function(self.room, "room_command"))
        self.assertIn("version->valuedouble>=1", following)
        self.assertIn("version->valuedouble<=9007199254740991.0", following)

    def test_idle_recovery_and_presence_have_no_assignment_request(self):
        control = function(self.room, "control_worker")
        self.assertIn("refresh_requested_assignment(r)", control)
        self.assertIn('request_observed(r,"presence",p,1)', control)
        self.assertIn("r->lease_deadline=now_ms()+r->lease_seconds*1000", control)
        self.assertNotIn("read_assignment(", control)
        self.assertNotIn("assignment_requested=1", control)
        self.assertIn("!r->assignment_error", function(self.room, "reconcile"))
        self.assertIn("room_closed_locked(r,id,version)", function(self.room, "read_assignment"))
        self.assertEqual(self.room.count('request_ex(r,"assignment",'), 1)
        self.assertEqual(self.room.count("read_assignment(r)"), 1)
        for entry in ("reconcile", "perform_operation", "scoped_leave_action", "refresh_room"):
            body = function(self.room, entry)
            self.assertNotIn("room_sync(", body)
            self.assertNotIn("read_assignment(", body)

    @unittest.skipUnless(shutil.which("cc"), "requires a host C compiler")
    def test_home_idle_view_notification_failed_read_and_reentry(self):
        # Compile the production trigger and consume code. Each tick is one worker
        # opportunity, including ticks after a failed HTTP read or lease refresh.
        harness = r"""
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef struct {
    pthread_mutex_t lock, queue_lock;
    char room_id[65], closed_room_id[65], connect_message[160];
    int64_t version, closed_assignment_version;
    int assigned, connect_error;
    int foreground, closed, closing, assignment_requested, pause_pending, ptt,
        ptt_deadline, conn, generation, audio_count, audio_head, wake, wake_serial,
        view_generation, action_generation;
} RoomState;
static int reads, notify_during_read, clears;
void room_sync(RoomState *r);
static int read_assignment(RoomState *r) {
    ++reads;
    if (notify_during_read) { notify_during_read=0; room_sync(r); }
    return -1;
}
static void str_copy(char *dst, size_t size, const char *s) { snprintf(dst, size, "%s", s); }
static void room_text(char *dst, size_t size, const char *s) { str_copy(dst,size,s); }
static void clear_assignment_after_leave(RoomState *r) { ++clears; r->assigned=0; }
static int next_action_generation(void) { static int id; return ++id; }
"""
        for entry in (
            "room_sync", "room_set_foreground", "refresh_requested_assignment",
            "record_room_close_locked", "room_closed_locked", "room_notify_closed", "apply_room_close",
        ):
            harness += "\n" + function(self.room, entry)
        harness += r"""
int main(void) {
    RoomState room = {.lock=PTHREAD_MUTEX_INITIALIZER, .queue_lock=PTHREAD_MUTEX_INITIALIZER};
    room_set_foreground(&room, 0, 0);
    for (int i=0; i<100; ++i) refresh_requested_assignment(&room);
    assert(reads == 0);
    /* Re-authentication with this page already visible restores focus only. */
    room_set_foreground(&room, 1, 0);
    refresh_requested_assignment(&room);
    assert(reads == 0);
    room_set_foreground(&room, 1, 1);
    room_set_foreground(&room, 1, 1);
    refresh_requested_assignment(&room);
    assert(reads == 1);
    for (int i=0; i<100; ++i) refresh_requested_assignment(&room);
    assert(reads == 1);
    room_sync(&room); room_sync(&room);
    refresh_requested_assignment(&room);
    assert(reads == 2);
    room_set_foreground(&room, 0, 0);
    refresh_requested_assignment(&room);
    room_sync(&room);
    refresh_requested_assignment(&room);
    assert(reads == 3);
    room_set_foreground(&room, 1, 1);
    refresh_requested_assignment(&room);
    assert(reads == 4);

    /* A notification arriving inside a failed HTTP read survives for the next tick. */
    room_sync(&room);
    notify_during_read=1;
    refresh_requested_assignment(&room);
    refresh_requested_assignment(&room);
    refresh_requested_assignment(&room);
    assert(reads == 6);

    strcpy(room.room_id,"room-B"); room.version=7; room.assigned=1;
    room_notify_closed(&room,"room-A",6);
    apply_room_close(&room);
    room_notify_closed(&room,"room-B",5);
    apply_room_close(&room);
    assert(room.assigned && clears==0);
    room_notify_closed(&room,"room-B",8);
    apply_room_close(&room); apply_room_close(&room);
    refresh_requested_assignment(&room);
    assert(!room.assigned && clears==1 && reads==6);
    assert(room_closed_locked(&room,"room-B",7));
    assert(!room_closed_locked(&room,"room-B",9));
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "room.c"
            binary = Path(tmp) / "room"
            source.write_text(harness, encoding="utf-8")
            subprocess.run(["cc", "-std=c11", "-Wall", "-Werror", "-pthread", str(source), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
