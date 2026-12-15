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

    def test_room_status_and_error_fit_together(self):
        from test_s3_product_regressions import run_c
        ui = (CORE.parents[2] / "src/ui/app_ui.c").read_text(encoding="utf-8")
        refresh = function(ui, "refresh_room")
        message = refresh[refresh.index("    char text["):refresh.index("    text_if_changed(u.message,text)")]
        run_c(r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
struct snapshot { char status[160], error[160]; int error_code; };
#define room_state_text() r->status
#define copy_text(dst,size,value) snprintf(dst,size,"%s",value)
int main(void) {
    struct snapshot storage={0}, *r=&storage;
    memset(r->status, 's', sizeof(r->status)-1);
    memset(r->error, 'e', sizeof(r->error)-1);
''' + message + r'''
    assert(strlen(text)==strlen(r->status)+1+strlen(r->error));
    assert(strcmp(strchr(text, '\n')+1, r->error)==0);
    return 0;
}
''')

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
        self.assertIn("device_protocol_assignment_version(root)", following)
        self.assertIn("version>0", following)

    def test_idle_recovery_and_presence_have_no_assignment_request(self):
        control = function(self.room, "control_worker")
        self.assertIn("refresh_requested_assignment(r)", control)
        self.assertIn('request_observed(r,"presence",p,1)', control)
        self.assertIn("r->lease_deadline=now_ms()+r->lease_seconds*1000", control)
        self.assertNotIn("read_assignment(", control)
        self.assertNotIn("assignment_requested=1", control)
        self.assertIn("!r->assignment_error", function(self.room, "reconcile"))
        self.assertIn("room_closed_locked(r,id,version)", function(self.room, "stale_assignment_locked"))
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
    int64_t version, closed_assignment_version, minimum_assignment_version;
    int assigned, connect_error, assignment_error, sync_pending;
    int foreground, closed, closing, assignment_requested, pause_pending, ptt,
        ptt_deadline, conn, generation, audio_count, audio_head, wake, wake_serial,
        view_generation, action_generation;
} RoomState;
static int reads, notify_during_read, clears;
void room_sync(RoomState *r,int64_t version);
static int read_assignment(RoomState *r) {
    ++reads;
    if (notify_during_read) { notify_during_read=0; room_sync(r,5); }
    return -1;
}
static void str_copy(char *dst, size_t size, const char *s) { snprintf(dst, size, "%s", s); }
static void room_text(char *dst, size_t size, const char *s) { str_copy(dst,size,s); }
static void clear_assignment_after_leave(RoomState *r,int64_t version) { ++clears; r->assigned=0; r->version=version; }
static int next_action_generation(void) { static int id; return ++id; }
"""
        for entry in (
            "room_sync", "room_set_foreground", "refresh_requested_assignment",
            "room_closed_locked", "record_room_close_locked", "room_notify_closed", "apply_room_close",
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
    room_sync(&room,1); room_sync(&room,1);
    refresh_requested_assignment(&room);
    assert(reads == 2);
    room_set_foreground(&room, 0, 0);
    refresh_requested_assignment(&room);
    room_sync(&room,2);
    refresh_requested_assignment(&room);
    assert(reads == 3);
    room_set_foreground(&room, 1, 1);
    refresh_requested_assignment(&room);
    assert(reads == 4);

    /* A notification arriving inside a failed HTTP read survives for the next tick. */
    room_sync(&room,4);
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
    assert(room.version == 8);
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


    @unittest.skipUnless(shutil.which("cc"), "requires a host C compiler")
    def test_assignment_snapshot_preserves_last_valid_relationship(self):
        harness = r"""
#include <assert.h>
#include "device_flow.h"
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
enum { DEVICE_OBS_ROOM_OP_LEAVE = 1 };
typedef struct {
    pthread_mutex_t lock;
    int assigned, assignment_confirmed, assignment_error, operation, operation_error, sync_pending;
    int connect_error, presence_error, suspended, recovering, ptt, ptt_deadline, member_total;
    int assignment_requested, wake, wake_serial;
    cJSON *members;
    char room_id[65], room_code[7], closed_room_id[65], session_id[65];
    char assignment_message[160], operation_message[160], connect_message[160], presence_message[160];
    int64_t version, closed_assignment_version, minimum_assignment_version;
    uint64_t action_generation;
} RoomState;
typedef struct { int code; char message[160]; } RoomRequestError;
static int finishes, leave_requests, reads;
static const char *notice_during_http, *notice_during_finish, *closed_id;
static void notify(RoomState *r, const char *version);
typedef struct { RoomState *room; } DeviceRuntime;
typedef struct { const MqttMsgHandler *handler; void *ctx; const char *device_id; volatile sig_atomic_t *stop_flag; } PermMqttCtx;
struct mosquitto;
struct mosquitto_message { const char *topic; const void *payload; int payloadlen; };
#define LOG_E(...) ((void)0)
#define LOG_W(...) ((void)0)
static int mosquitto_publish(struct mosquitto *mq,int *mid,const char *topic,int len,const void *payload,int qos,int retain) {
    (void)mq; (void)mid; (void)topic; (void)len; (void)payload; (void)qos; (void)retain; return 0;
}
void device_auth_request_restart(void) {}

static const char *next_response;
static void str_copy(char *dst, size_t size, const char *s) { snprintf(dst, size, "%s", s); }
static void finish(RoomState *r) {
    ++finishes;
    if (notice_during_finish) { const char *v=notice_during_finish; notice_during_finish=NULL; notify(r,v); }
}
static uint64_t next_action_generation(void) { static uint64_t id; return ++id; }
static cJSON *request_ex(RoomState *r, const char *path, cJSON *body, RoomRequestError *error) {
    (void)r;
    if (!strcmp(path, "leave")) {
        ++leave_requests;
        if (notice_during_http) { const char *v=notice_during_http; notice_during_http=NULL; notify(r,v); }
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(body, "room_id"));
        const cJSON *version = cJSON_GetObjectItemCaseSensitive(body, "assignment_version");
        if (id && cJSON_IsNumber(version)) {
            assert(!strcmp(id,"A") && version->valuedouble==7);
            if (!next_response) { error->code=40921; return NULL; }
        }
        /* The platform accepts {} as an unconditional leave of the NEW room. */
        return cJSON_Parse(next_response ? next_response : "{\"desired_state\":\"left\",\"assignment_version\":11}");
    }
    assert(!strcmp(path, "assignment") && !body);
    ++reads;
    if (notice_during_http) { const char *v=notice_during_http; notice_during_http=NULL; notify(r,v); }
    if (next_response) {
        cJSON *data = cJSON_Parse(next_response);
        assert(data);
        return data;
    }
    error->code = -ETIMEDOUT;
    str_copy(error->message, sizeof(error->message), "assignment query timed out");
    return NULL;
}
"""
        read_assignment = function(self.room, "read_assignment")
        entries = ["string_field", "room_text", "room_digits", "room_closed_locked",
                   "record_room_close_locked", "room_notify_closed",
                   "room_sync", "clear_assignment_after_leave", "request_leave_assignment", "leave_assignment",
                   "record_join_result", "stale_assignment_locked"]
        if "number_field(" in read_assignment:
            entries.append("number_field")
        for entry in entries:
            harness += "\n" + function(self.room, entry)
        harness += "\n" + read_assignment
        harness += "\n" + function(self.room, "refresh_requested_assignment")
        harness += "\n" + function(self.room, "apply_room_close")
        main = (CORE / "main.c").read_text(encoding="utf-8")
        for entry in ("_mqtt_room_sync", "_mqtt_room_closed"):
            harness += "\n" + function(main, entry)
        harness += "\n" + function(self.mqtt, "_perm_on_message")
        harness += r"""
static void notify(RoomState *r, const char *version) {
    DeviceRuntime rt={r};
    MqttMsgHandler handler={.on_room_assignment_changed=_mqtt_room_sync,.on_room_closed=_mqtt_room_closed};
    PermMqttCtx ctx={.handler=&handler,.ctx=&rt,.device_id="local"};
    char json[200];
    int n=closed_id
        ? snprintf(json,sizeof(json),"{\"type\":\"room_closed\",\"room_id\":\"%s\",\"assignment_version\":%s}",closed_id,version)
        : snprintf(json,sizeof(json),"{\"type\":\"room_assignment_changed\",\"assignment_version\":%s}",version);
    assert(n>0 && n<(int)sizeof(json));
    struct mosquitto_message msg={.topic=closed_id?"device/sn_local/notify":"device/sn_local/cmd",.payload=json,.payloadlen=n};
    _perm_on_message(NULL,&ctx,&msg);
}
#define JOIN_A "{\"desired_state\":\"joined\",\"assignment_version\":7,\"room_id\":\"A\",\"room_code\":\"001234\"}"
#define JOIN_B "{\"desired_state\":\"joined\",\"assignment_version\":8,\"room_id\":\"B\",\"room_code\":\"007654\"}"
#define EMPTY "{\"desired_state\":\"\",\"assignment_version\":0,\"room_id\":\"\",\"room_code\":\"\"}"
#define LEFT "{\"desired_state\":\"left\",\"assignment_version\":9}"
static int read(RoomState *r, const char *response) {
    next_response = response;
    return read_assignment(r);
}
static void expect_assigned(const RoomState *r, int64_t version, const char *id, const char *code) {
    assert(r->assigned && r->version == version);
    assert(!strcmp(r->room_id, id) && !strcmp(r->room_code, code));
}
int main(int argc, char **argv) {
    RoomState room = {.lock=PTHREAD_MUTEX_INITIALIZER};
    assert(argc == 2);
    if (!strcmp(argv[1], "first_invalid")) {
        const char *bad[] = {
            "{}",
            "null",
            "{\"assignment_version\":0,\"room_id\":\"\",\"room_code\":\"\"}",
            "{\"desired_state\":\"left\"}",
            "{\"desired_state\":\"left\",\"assignment_version\":0}",
            "{\"desired_state\":\"\",\"assignment_version\":0}",
            "{\"desired_state\":\"unknown\",\"assignment_version\":0}",
            "{\"desired_state\":\"left\",\"assignment_version\":\"9\"}",
            "{\"desired_state\":\"left\",\"assignment_version\":9.5}",
            "{\"desired_state\":\"left\",\"assignment_version\":9007199254740992}",
            "{\"desired_state\":\"joined\",\"assignment_version\":1,\"room_id\":\"A\"}",
            "{\"desired_state\":\"joined\",\"assignment_version\":1,\"room_id\":\"A\",\"room_code\":\"12a456\"}"
        };
        for (size_t i=0; i<sizeof(bad)/sizeof(bad[0]); ++i) {
            assert(read(&room, bad[i]) < 0);
            assert(room.assignment_error == -EPROTO && !room.assignment_confirmed && !room.assigned && room.version == 0);
            assert(finishes == 0);
        }
        assert(read(&room, EMPTY) == 0 && room.assignment_error == 0);
        assert(room.assignment_confirmed && !room.assigned && room.version == 0);
    } else if (!strcmp(argv[1], "current_unavailable") || !strcmp(argv[1], "current_invalid")) {
        assert(read(&room, JOIN_A) == 0);
        expect_assigned(&room, 7, "A", "001234");
        int before = finishes;
        const int unavailable = !strcmp(argv[1], "current_unavailable");
        assert(read(&room, unavailable ? NULL : "{}") < 0);
        assert(room.assignment_error == (unavailable ? -ETIMEDOUT : -EPROTO) && finishes == before);
        expect_assigned(&room, 7, "A", "001234");
        assert(read(&room, JOIN_A) == 0 && room.assignment_error == 0 && finishes == before);
    } else if (!strcmp(argv[1], "late_joined") || !strcmp(argv[1], "late_unassigned")) {
        assert(read(&room, JOIN_B) == 0);
        const int before = finishes;
        const int joined = !strcmp(argv[1], "late_joined");
        assert(read(&room, joined ? JOIN_A : EMPTY) == 0);
        expect_assigned(&room, 8, "B", "007654");
        assert(finishes == before && room.assignment_error == 0);
        assert(read(&room, LEFT) == 0 && !room.assigned && room.version == 9);
        assert(read(&room, JOIN_B) == 0 && !room.assigned && room.version == 9);
    } else if (!strcmp(argv[1], "conflicting_version")) {
        assert(read(&room, JOIN_B) == 0);
        const int before = finishes;
        assert(read(&room, "{\"desired_state\":\"left\",\"assignment_version\":8}") < 0);
        expect_assigned(&room, 8, "B", "007654");
        assert(finishes == before && room.assignment_error == -EPROTO);
        assert(read(&room, "{\"desired_state\":\"joined\",\"assignment_version\":8,\"room_id\":\"C\",\"room_code\":\"123456\"}") < 0);
        expect_assigned(&room, 8, "B", "007654");
        assert(finishes == before);
        assert(read(&room, JOIN_B) == 0 && room.assignment_error == 0);
    } else if (!strcmp(argv[1], "notice_before_query") || !strcmp(argv[1], "notice_during_query") ||
               !strcmp(argv[1],"notice_during_teardown")) {
        assert(read(&room, JOIN_A)==0);
        const int before=finishes;
        if (!strcmp(argv[1],"notice_before_query")) {
            notify(&room,"9"); notify(&room,"8");
        } else {
            notify(&room,"8");
            if (!strcmp(argv[1],"notice_during_query")) notice_during_http="9";
            else notice_during_finish="9";
        }
        next_response=JOIN_B;
        refresh_requested_assignment(&room);
        expect_assigned(&room,7,"A","001234");
        assert(room.minimum_assignment_version==9 && room.assignment_error==-EAGAIN);
        assert(finishes==before+!strcmp(argv[1],"notice_during_teardown"));
        /* An in-flight notice queues exactly one further read. A stale reply alone
         * does not start periodic polls; a repeated notification can request it. */
        int queued=room.assignment_requested;
        assert(queued==!!strcmp(argv[1],"notice_before_query"));
        if(!queued) {
            for(int i=0;i<10;++i)refresh_requested_assignment(&room);
            assert(reads==2);
            notify(&room,"9");
        }
        next_response=LEFT; refresh_requested_assignment(&room);
        assert(!room.assigned && room.version==9 && !room.assignment_error);
        notify(&room,"8"); notify(&room,"9");
        refresh_requested_assignment(&room);
        assert(reads==3);
    } else if (!strcmp(argv[1],"close_during_query") || !strcmp(argv[1],"close_during_teardown")) {
        assert(read(&room,JOIN_A)==0);
        int before=finishes;
        notify(&room,"8");
        closed_id="C";
        if (!strcmp(argv[1],"close_during_query")) notice_during_http="9";
        else notice_during_finish="9";
        next_response=JOIN_B; refresh_requested_assignment(&room);
        apply_room_close(&room);
        expect_assigned(&room,7,"A","001234");
        assert(room.minimum_assignment_version==9 && room.assignment_error==-EAGAIN);
        assert(finishes==before+!strcmp(argv[1],"close_during_teardown"));
        /* An unrelated close invalidates B without clearing A or causing a GET. */
        notify(&room,"8");
        closed_id=NULL;
        notify(&room,"8"); refresh_requested_assignment(&room);
        assert(reads==2 && !room.assignment_requested);
        notify(&room,"9"); next_response=LEFT; refresh_requested_assignment(&room);
        assert(reads==3 && !room.assigned && room.version==9 && !room.assignment_error);
    } else if (!strcmp(argv[1],"close_current_room")) {
        assert(read(&room,JOIN_A)==0);
        int before=finishes;
        closed_id="A"; notify(&room,"9"); apply_room_close(&room);
        assert(!room.assigned && room.version==9 && room.minimum_assignment_version==9);
        assert(!room.assignment_requested && finishes==before+1);
    } else if (!strcmp(argv[1],"current_close_first") || !strcmp(argv[1],"current_close_last")) {
        assert(read(&room,JOIN_A)==0);
        int before=finishes;
        int first=!strcmp(argv[1],"current_close_first");
        closed_id="C";
        if (!first) notify(&room,"11");
        closed_id="A"; notify(&room,"9");
        closed_id="C";
        if (first) notify(&room,"11");
        apply_room_close(&room); apply_room_close(&room);
        assert(!room.assigned && room.version==9 && room.minimum_assignment_version==11);
        assert(finishes==before+1 && !room.assignment_requested);
    } else if (!strcmp(argv[1],"close_before_join_receipt")) {
        closed_id="C"; notify(&room,"9");
        cJSON *receipt=cJSON_Parse(JOIN_B);
        RoomRequestError error={0};
        record_join_result(&room,receipt,&error); cJSON_Delete(receipt);
        assert(error.code==-ESTALE && !room.sync_pending && !room.assignment_requested);
        assert(room.minimum_assignment_version==9);
    } else if (!strcmp(argv[1],"invalid_close")) {
        closed_id=""; notify(&room,"12");
        closed_id="01234567890123456789012345678901234567890123456789012345678901234";
        notify(&room,"12");
        closed_id="C"; notify(&room,"9.5"); notify(&room,"-1"); notify(&room,"0");
        assert(!room.minimum_assignment_version && !room.closed_assignment_version);
        assert(!room.assignment_requested && read(&room,JOIN_B)==0);
        expect_assigned(&room,8,"B","007654");
    } else if (!strcmp(argv[1],"invalid_notice")) {
        const char *bad[]={"0","-1","null","9.5","\"9\"","9007199254740992"};
        for(size_t i=0;i<sizeof(bad)/sizeof(bad[0]);++i)notify(&room,bad[i]);
        refresh_requested_assignment(&room);
        assert(reads==0 && room.minimum_assignment_version==0);
    } else if (!strcmp(argv[1],"bad_join_receipts")) {
        assert(read(&room,JOIN_A)==0);
        const char *bad[]={"{\"desired_state\":\"joined\",\"assignment_version\":8}",
            "{\"desired_state\":\"joined\",\"assignment_version\":7,\"room_id\":\"B\",\"room_code\":\"007654\"}"};
        for(size_t i=0;i<sizeof(bad)/sizeof(bad[0]);++i) {
            RoomRequestError error={0};
            cJSON *receipt=cJSON_Parse(bad[i]);
            record_join_result(&room,receipt,&error); cJSON_Delete(receipt);
            assert(error.code==-EPROTO && !room.sync_pending && room.minimum_assignment_version==0);
        }
    } else if (!strcmp(argv[1],"switch_notice_during_teardown")) {
        assert(read(&room,JOIN_A)==0);
        RoomRequestError error={0}; next_response=LEFT; notice_during_finish="10";
        /* The leave RPC succeeded. The switch must stop before its join RPC. */
        assert(leave_assignment(&room,&error,1)<0 && error.code==-ESTALE);
        assert(!room.assigned && room.version==9 && room.minimum_assignment_version==10);
    } else if (!strcmp(argv[1],"bad_leave_receipt") || !strcmp(argv[1],"notice_during_leave")) {
        assert(read(&room,JOIN_A)==0);
        RoomRequestError error={0};
        if (!strcmp(argv[1],"notice_during_leave")) {
            next_response=LEFT; notice_during_http="10";
            assert(leave_assignment(&room,&error,0)<0 && error.code==-ESTALE);
        } else {
            next_response="{\"desired_state\":\"left\",\"assignment_version\":7}";
            assert(leave_assignment(&room,&error,0)<0 && error.code==-EPROTO);
            next_response="{\"desired_state\":\"left\",\"assignment_version\":8,\"room_id\":\"B\"}";
            assert(leave_assignment(&room,&error,0)<0 && error.code==-EPROTO);
        }
        expect_assigned(&room,7,"A","001234");
    } else if (!strcmp(argv[1],"already_joined") || !strcmp(argv[1],"repeat_after_http_error")) {
        assert(read(&room,JOIN_B)==0);
        if (!strcmp(argv[1],"already_joined")) {
            RoomRequestError error={0};
            cJSON *receipt=cJSON_Parse(JOIN_B);
            record_join_result(&room,receipt,&error); cJSON_Delete(receipt);
            assert(!error.code && !room.sync_pending && !room.assignment_requested);
        } else {
            assert(read(&room,NULL)<0 && room.assignment_error==-ETIMEDOUT);
            next_response=JOIN_B; notify(&room,"8"); refresh_requested_assignment(&room);
            assert(reads==3 && !room.assignment_error);
        }
    } else if (!strcmp(argv[1],"join_receipt_floor")) {
        cJSON *receipt=cJSON_Parse(JOIN_B);
        RoomRequestError error={0};
        record_join_result(&room,receipt,&error); cJSON_Delete(receipt);
        assert(room.sync_pending && !error.code && !room.assignment_requested);
        assert(read(&room,EMPTY)==0 && room.sync_pending && !room.assignment_confirmed);
        notify(&room,"8"); next_response=JOIN_B; refresh_requested_assignment(&room);
        expect_assigned(&room,8,"B","007654");
        assert(!room.sync_pending && !room.assignment_error);
    } else if (!strcmp(argv[1], "leave_reassigned") || !strcmp(argv[1], "leave_current")) {
        assert(read(&room, JOIN_A)==0);
        int before=finishes;
        RoomRequestError error={0};
        next_response=!strcmp(argv[1],"leave_current") ? LEFT : NULL;
        if (next_response) {
            assert(leave_assignment(&room,&error,0)==0);
            assert(!room.assigned && room.version==9 && finishes==before+1);
        } else {
            assert(leave_assignment(&room,&error,0)<0 && error.code==40921);
            expect_assigned(&room,7,"A","001234");
            assert(finishes==before);
        }
        assert(leave_requests==1);
    } else if (!strcmp(argv[1], "late_closed_room")) {
        assert(read(&room, JOIN_A) == 0);
        const int before = finishes;
        strcpy(room.closed_room_id, "B");
        room.closed_assignment_version = 9;
        assert(read(&room, JOIN_B) == 0);
        expect_assigned(&room, 7, "A", "001234");
        assert(finishes == before);
        assert(read(&room, LEFT) == 0 && !room.assigned && room.version == 9);
    } else {
        return 2;
    }
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "assignment.c"
            binary = Path(tmp) / "assignment"
            source.write_text(harness, encoding="utf-8")
            subprocess.run(
                ["cc", "-std=c11", "-Wall", "-Werror", "-pthread", "-I", str(CORE), str(source),
                 str(CORE / "device_protocol.c"), "-lcjson", "-lm", "-o", str(binary)],
                check=True,
            )
            for scenario in (
                "first_invalid", "current_unavailable", "current_invalid", "late_joined",
                "late_unassigned", "conflicting_version", "late_closed_room", "leave_reassigned", "leave_current",
                "notice_before_query", "notice_during_query", "notice_during_teardown",
                "close_during_query", "close_during_teardown", "close_current_room", "invalid_close",
                "close_before_join_receipt", "current_close_first", "current_close_last",
                "invalid_notice", "join_receipt_floor", "already_joined", "repeat_after_http_error",
                "bad_join_receipts", "bad_leave_receipt", "notice_during_leave", "switch_notice_during_teardown",
            ):
                with self.subTest(scenario=scenario):
                    subprocess.run([str(binary), scenario], check=True)


if __name__ == "__main__":
    unittest.main()
