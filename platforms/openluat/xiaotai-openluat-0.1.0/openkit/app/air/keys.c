/* V1.4 POWER/RESET/BOOT retain their native functions. With edge hotkeys
 * removed, volume is in Settings. Recorder holds belong to the menu tile.
 * Deliver a deliberate tap on an active AI face through the application's
 * existing key poll so the GUI thread never performs audio or RTC work. */
#include "tirtc_keys.h"
#include "air_port.h"
#include "gesture.h"

static uint32_t tap_context;
static unsigned tap_pending;
void air_face_interrupt(void){
    __atomic_store_n(&tap_context,air_action_context(),__ATOMIC_RELAXED);
    __atomic_store_n(&tap_pending,1,__ATOMIC_RELEASE);
}
int tirtc_keys_init(void){return 0;}
void tirtc_keys_init_ai(void){}
int tirtc_keys_poll(uint32_t now){(void)now;return 0;}
bool tirtc_keys_poll_ai_press(uint32_t now){
    (void)now;
    return __atomic_exchange_n(&tap_pending,0,__ATOMIC_ACQUIRE) &&
           __atomic_load_n(&tap_context,__ATOMIC_RELAXED)==air_action_context();
}
bool tirtc_keys_ai_held(uint32_t now){(void)now;return false;}
