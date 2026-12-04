#include "remote.h"

void remote_stop(remote_t *r, bool lock)
{
    r->token = 0;
    r->pending = false;
    r->stop_pending = true;
    r->locked = lock;
}

void remote_expire(remote_t *r, int64_t now)
{
    if (r->token && now >= r->expires) remote_stop(r, false);
}

bool remote_claim(remote_t *r, uint64_t token, int64_t now)
{
    remote_expire(r, now);
    if (!token || r->token) return false;
    remote_stop(r, false);
    r->token = token;
    r->sequence = 0;
    r->expires = now + REMOTE_LEASE_US;
    return true;
}

remote_result_t remote_submit(remote_t *r, uint64_t token, uint32_t seq, command_t cmd, int64_t now)
{
    remote_expire(r, now);
    if (!token || token != r->token || r->locked) return REMOTE_UNAUTHORIZED;
    if (!seq || seq <= r->sequence) return REMOTE_STALE;
    if (cmd.kind == 'J') {
        if (cmd.first < -100 || cmd.first > 100 || cmd.second < -100 || cmd.second > 100)
            return REMOTE_INVALID;
    } else if (cmd.kind != 'S' && cmd.kind != 'H' && cmd.kind != 'R') return REMOTE_INVALID;
    r->sequence = seq;
    r->expires = now + REMOTE_LEASE_US;
    if (cmd.kind == 'J') {
        r->command = cmd;
        r->pending = true; /* Latest command wins; no stale command backlog. */
    } else if (cmd.kind == 'S') {
        r->pending = false;
        r->stop_pending = true;
    } else if (cmd.kind == 'R') remote_stop(r, false);
    return REMOTE_OK;
}

bool remote_take(remote_t *r, int64_t now, command_t *out)
{
    remote_expire(r, now);
    if (r->stop_pending) {
        r->stop_pending = false;
        *out = (command_t){ .kind = 'S' };
        return true;
    }
    if (!r->pending) return false;
    *out = r->command;
    r->pending = false;
    return true;
}
