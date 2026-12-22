#ifndef XIAOTAI_UPLINK_COARSE143_H
#define XIAOTAI_UPLINK_COARSE143_H
/* Called ONLY by the microphone task, including start/final summaries.
 * Never called by control/RTC/IRQ. No shared-task lookup or synchronization. */
void uc143_capture_start(unsigned now);
void uc143_emit(unsigned now, unsigned group, unsigned produced,
                unsigned read, unsigned hz, unsigned valid_samples,
                unsigned encoded_samples, unsigned stop);
#endif
