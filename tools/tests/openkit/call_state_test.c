// SPDX-License-Identifier: MIT
#include "xiaotai/terminal/call_state.h"
#include <assert.h>
#include <stdio.h>

static void test_offer(void)
{
    xt_call_setup_t call = {.stage = XT_RING, .since = UINT32_MAX - 370};
    assert(XT_RING_MS == 45000u);
    call.now = call.since + XT_RING_MS - 1u;
    assert(xt_call_next(&call) == XT_WAIT);
    call.now++;
    assert(xt_call_next(&call) == XT_EXPIRE);
    call.accept = true;
    assert(xt_call_next(&call) == XT_QUERY_ACCESS);
    call.wechat = true;
    assert(xt_call_next(&call) == XT_JOIN);
    call.stage = XT_WAIT_ACCESS;
    call.now = call.since + 29999u;
    assert(xt_call_next(&call) == XT_WAIT);
    call.now++;
    assert(xt_call_next(&call) == XT_EXPIRE);
    call.have_access = true;
    assert(xt_call_next(&call) == XT_JOIN);
}

static void test_connection(void)
{
    xt_call_setup_t call = {.stage = XT_CONNECT, .wechat = true, .now = 10000u};
    assert(xt_call_next(&call) == (XT_TEST_VIDEO ? XT_WAIT : XT_EXPIRE));
    call.wechat = false;
    assert(xt_call_next(&call) == XT_WAIT);
    call.now = 15000u;
    assert(xt_call_next(&call) == XT_EXPIRE);
    call.connect_done = true;
    assert(xt_call_next(&call) == XT_CONFIRM_PEER);
    call.error = -4;
    assert(xt_call_next(&call) == XT_FAIL);
    call.stopping = true;
    assert(xt_call_next(&call) == XT_WAIT);
}

static void test_confirmation(void)
{
    xt_call_setup_t call = {.stage = XT_WAIT_CONFIRM, .since = UINT32_MAX - 90u};
    call.now = call.since + 29000u;
    call.peer_since = call.now - 2u;
    assert(xt_call_next(&call) == XT_WAIT);
    call.now += 1000u;
    call.same_peer = true;
    assert(xt_call_next(&call) == XT_EXPIRE); /* no live handle */
    call.have_peer = true;
    call.same_peer = false;
    call.answered = true;
    assert(xt_call_next(&call) == (XT_TEST_VIDEO ? XT_EXPIRE : XT_WAIT));
    call.now = call.peer_since + 10000u;
    assert(xt_call_next(&call) == XT_EXPIRE);
    call.same_peer = true;
    assert(xt_call_next(&call) == XT_ACTIVATE);
    call.stopping = true;
    assert(xt_call_next(&call) == XT_WAIT);

    call.now = call.since + 1u;
    call.stopping = false;
    call.same_peer = false;
    call.incoming = true;
    assert(xt_call_next(&call) == XT_ACTIVATE);
    call.wechat = true;
    assert(xt_call_next(&call) == (XT_TEST_VIDEO ? XT_ACTIVATE : XT_WAIT));
    call.answered = false;
    call.now = call.since + 15000u;
    assert(xt_call_next(&call) == (XT_TEST_VIDEO ? XT_WAIT : XT_EXPIRE));
    call.now = call.since + 30000u;
    assert(xt_call_next(&call) == XT_EXPIRE);
    call.same_peer = true;
    call.answered = true;
    assert(xt_call_next(&call) == XT_ACTIVATE);
}

int main(void)
{
    test_offer();
    test_connection();
    test_confirmation();
    puts("call progress OK");
    return 0;
}
