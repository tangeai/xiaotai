/* Air780EHV A11. No modem identifiers are written to logs. */
#include "air_port.h"
#include "liot_power.h"
#include "liot_dev.h"
#include "liot_sim.h"
#include "liot_rtc.h"
#include "xt_system.h"
#include <time.h>
#include <stdio.h>

static int calendar(liot_rtc_time_s *out,int offset){
    time_t t=time(NULL);
    if(!out||t<1704067200)return -1;
    struct tm tm={0};t+=offset;
    if(!gmtime_r(&t,&tm)||tm.tm_year<124||tm.tm_year>199)return -1;
    *out=(liot_rtc_time_s){tm.tm_year+1900,tm.tm_mon+1,tm.tm_mday,tm.tm_wday,tm.tm_hour,tm.tm_min,tm.tm_sec};
    return 0;
}
int liot_rtc_get_time(liot_rtc_time_s *t){return calendar(t,0);}
int liot_rtc_get_localtime(liot_rtc_time_s *t){return calendar(t,8*3600);}
int liot_get_powerup_reason(uint8_t *out){if(!out)return -1;*out=xt_reset_reason();return 0;}
int liot_dev_get_firmware_version(char *out,size_t n){
    if(!out||n<24)return -1;
    /* This ABI reports the board model. The AP version is shown separately. */
    snprintf(out,n,"Air780EHV_A11");return 0;
}
int liot_dev_get_imei(char *out,size_t n,int sim){return sim?-1:xt_cell_identity(0,out,n);}
int liot_sim_get_iccid(int sim,char *out,size_t n){return sim?-1:xt_cell_identity(1,out,n);}
