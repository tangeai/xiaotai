// SPDX-License-Identifier: MIT
#include "access_store.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
int main(void)
{
    XtTransportSecret in={.peer="callee",.token="test-token",.role="listener"}, out={0};
    XtAccessRef first,second,other;
    assert(!xt_access_issue(1,5,XT_W_CALL,"room",&in,&first));
    assert(xt_access_take(6,first,XT_W_CALL,"room",&out) && !out.token[0]);
    assert(xt_access_take(5,first,XT_W_AI,"room",&out) && !out.token[0]);
    assert(xt_access_take(5,first,XT_W_CALL,"other",&out) && !out.token[0]);
    assert(!xt_access_issue(2,5,XT_W_CALL,"room",&in,&other));
    assert(!xt_access_issue(1,5,XT_W_CALL,"new",&in,&second));
    assert(xt_access_take(5,first,XT_W_CALL,"room",&out));
    assert(!xt_access_take(5,second,XT_W_CALL,"new",&out) && !strcmp(out.token,"test-token"));
    assert(xt_access_take(5,second,XT_W_CALL,"new",&out) && !out.token[0]);
    assert(!xt_access_issue(1,5,XT_W_WECHAT,"one",&in,&first));
    assert(!xt_access_issue(1,5,XT_W_WECHAT,"two",&in,&second));
    xt_access_revoke(1);
    assert(xt_access_take(5,first,XT_W_WECHAT,"one",&out));
    assert(xt_access_take(5,second,XT_W_WECHAT,"two",&out));
    assert(!xt_access_take(5,other,XT_W_CALL,"room",&out));
    xt_secret_clear(&out);
    assert(!out.peer[0] && !out.token[0] && !out.role[0]);
    puts("access: isolated owner, generation, peer role, room, single use and revocation passed");
    return 0;
}
