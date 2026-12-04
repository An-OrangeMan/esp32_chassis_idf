#pragma once
#include <stdbool.h>

void web_init(void);
void web_update(void); /* Called only by app_main: owns all actual drive operations. */
bool web_claim_tcp(void);
void web_release_tcp(void);
bool web_tcp_motion_allowed(void);
