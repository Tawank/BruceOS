#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "core_sdk/result.h"

/* The cameras: the built-in ones, then the user's own, kept in the app's
 * folder as cameras.txt, one "Name|URL" per line (# starts a comment). */

#define CAMERA_NAME_MAX 48
#define CAMERA_URL_MAX 256
#define CAMERA_USER_MAX 32

typedef struct {
    char name[CAMERA_NAME_MAX];
    char url[CAMERA_URL_MAX];
    const char *place; /* Shown beside the name in the list. */
    bool user;         /* From cameras.txt, so it can be removed. */
} camera_t;

typedef struct {
    camera_t *items;
    size_t count;
    size_t capacity;
} camera_list_t;

/* The built-in cameras plus cameras.txt's. */
bruce_result_t camera_list__load(camera_list_t *list);
void camera_list__free(camera_list_t *list);

/* Adds or removes a user camera and rewrites cameras.txt. */
bruce_result_t camera_list__add(camera_list_t *list, const char *name, const char *url);
bruce_result_t camera_list__remove(camera_list_t *list, size_t index);
