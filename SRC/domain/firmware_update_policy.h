#pragma once

#include <stdbool.h>
#include <stddef.h>

/**
 * @brief Match a fixed-width app descriptor project name exactly.
 *
 * The candidate must contain a NUL terminator within candidate_capacity.
 * Prefix, suffix, and unterminated values are rejected.
 */
bool firmware_update_policy_project_name_matches(
    const char *candidate,
    size_t candidate_capacity,
    const char *expected);
