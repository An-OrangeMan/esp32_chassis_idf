#include "command.h"
#include <stdint.h>
#include <limits.h>

static bool space(char c) { return c == ' ' || c == '\t'; }

static bool integer(const char **p, int *out)
{
    if (!space(**p)) return false;
    while (space(**p)) ++*p;
    bool negative = **p == '-';
    if (**p == '-' || **p == '+') ++*p;
    if (**p < '0' || **p > '9') return false;
    int64_t value = 0;
    while (**p >= '0' && **p <= '9') {
        value = value * 10 + (*(*p)++ - '0');
        if (value > (int64_t)INT_MAX + (negative ? 1 : 0)) return false;
    }
    *out = (int)(negative ? -value : value);
    return true;
}

bool command_parse(const char *line, command_t *command)
{
    if (!line || !command || !*line) return false;
    command_t parsed = { .kind = *line++ };
    if (parsed.kind >= 'a' && parsed.kind <= 'z') parsed.kind -= 'a' - 'A';
    switch (parsed.kind) {
    case 'J': case 'W':
        if (!integer(&line, &parsed.first) || !integer(&line, &parsed.second)) return false;
        break;
    case 'T':
        if (!integer(&line, &parsed.first) || parsed.first < 50 || parsed.first > 5000) return false;
        break;
    case 'S': case '?': break;
    default: return false;
    }
    while (space(*line)) ++line;
    if (*line) return false;
    *command = parsed;
    return true;
}
