#pragma once
/* Never forward HM's arbitrary printf arguments to the diagnostic serial port.
 * The application emits only allowlisted numeric state transitions. */
#define liot_trace(...) do{}while(0)

#define syslogPrintf(...) do{}while(0)
