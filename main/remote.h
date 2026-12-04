#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "command.h"

#define REMOTE_LEASE_US 600000
typedef struct {
    uint64_t token;
    uint32_t sequence;
    int64_t expires;
    bool stop_pending;
    bool pending;
    bool locked;
    command_t command;
} remote_t;
typedef enum { REMOTE_OK, REMOTE_UNAUTHORIZED, REMOTE_STALE, REMOTE_INVALID } remote_result_t;

void remote_expire(remote_t *r, int64_t now);
bool remote_claim(remote_t *r, uint64_t token, int64_t now);
remote_result_t remote_submit(remote_t *r, uint64_t token, uint32_t seq, command_t cmd, int64_t now);
void remote_stop(remote_t *r, bool lock);
bool remote_take(remote_t *r, int64_t now, command_t *out);
