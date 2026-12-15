#ifndef APP_CONFIG_H
#define APP_CONFIG_H

/* Static local-file checks only; no network or media resources are opened.
 * Returns 0 on success, -1 with a value-free diagnostic on stderr on failure.
 * This checks syntax and required AEC/reference settings, not acoustic tuning. */
int app_config_validate(const char *ca_file, const char *vqe_file);

#endif