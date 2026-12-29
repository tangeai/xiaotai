#ifndef AIR_SIM_H
#define AIR_SIM_H
/* EC71x TiRTC 2.6.3. The carrier-specific IoT option is independent
 * of LTE registration or APN. Leave it off for a normal phone SIM.
 * Only set to 1 for a confirmed operator-restricted IoT SIM. */
#ifndef AIR_TIRTC_RESTRICTED_SIM
#define AIR_TIRTC_RESTRICTED_SIM 0
#endif
#if AIR_TIRTC_RESTRICTED_SIM != 0 && AIR_TIRTC_RESTRICTED_SIM != 1
#error "Invalid SIM policy"
#endif
void air_report_sim_policy(int value, int rc);
#endif
