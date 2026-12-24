// SPDX-License-Identifier: MIT
#include "xiaotai/runtime.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static char events[32];
static size_t used;
static int phase_fail,rollback_fail;
static void record(char value)
{
    assert(used+1<sizeof(events));
    events[used++]=value;
    events[used]=0;
}
static int first(xiaotai_runtime_t *ctx)
{
    record('A');
    ctx->available_needs=14;
    return 0;
}
static int second(xiaotai_runtime_t *ctx)
{
    assert(ctx->available_needs==14);
    record('B');
    return phase_fail==1?78:0;
}
static int release_a(void) { record('a'); return 0; }
static int release_b(void) { record('b'); return rollback_fail?75:0; }
static int recover(void) { record('R'); return 0; }
static unsigned tick(void) { record('T'); return XIAOTAI_RUNTIME_DONE; }
static bool quit(void) { return false; }
static int command(const char *request,long pid,char *out,size_t size)
{
    (void)request; (void)pid; (void)out; (void)size;
    return 0;
}
static int listen_local(xiaotai_entry_command_t callback)
{
    assert(callback==command);
    record('L');
    return phase_fail==2?75:0;
}
static void stop_local(void) { record('l'); }

int main(void)
{
    static const xiaotai_entry_module_t a={.start=first,.stop=release_a,.recover=recover};
    static const xiaotai_entry_module_t b={.start=second,.poll=tick,.stop=release_b,.command=command};
    static const xiaotai_entry_module_t *const modules[]={&a,&b};
    xiaotai_entry_options_t options={.quit=quit,.listen=listen_local,.disconnect=stop_local};
    assert(!xiaotai_runtime_run(&options,modules,2) && !strcmp(events,"ABLTlba"));
    phase_fail=1; used=0;
    assert(xiaotai_runtime_run(&options,modules,2)==78 && !strcmp(events,"ABa"));
    phase_fail=2; used=0;
    assert(xiaotai_runtime_run(&options,modules,2)==75 && !strcmp(events,"ABLba"));
    phase_fail=0; used=0;
    options.probe=true;
    assert(!xiaotai_runtime_run(&options,modules,2) && !strcmp(events,"ABba"));
    options.probe=false; options.recover=true; used=0;
    assert(!xiaotai_runtime_run(&options,modules,2) && !strcmp(events,"R"));
    options.recover=false; used=0; rollback_fail=1;
    assert(xiaotai_runtime_run(&options,modules,2)==75 && !strcmp(events,"ABLTlb"));
    puts("runtime: ordered start, command admission, probe, recovery and safe rollback passed");
    return 0;
}
