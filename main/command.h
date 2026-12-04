#pragma once
#include <stdbool.h>

typedef struct {
    char kind;
    int first;
    int second;
} command_t;

bool command_parse(const char *line, command_t *command);
