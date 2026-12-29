#include "wayland_capture_internal.h"

#include <stdlib.h>

#include "ext-workspace-v1-client-protocol.h"
#include "hyprland-workspace-image-capture-source-v1-client-protocol.h"

enum { MAX_GROUPS = 32, MAX_SPACES = 256 };

/* A group stands for an output here, and holds the workspaces that it can show. */
typedef struct group {
    struct ext_workspace_group_handle_v1 *handle;
    struct wl_output *output;
} group;

typedef struct space {
    struct ext_workspace_handle_v1 *handle;
    struct ext_workspace_group_handle_v1 *group;
    bool active;
} space;

struct rot_wl_windows {
    struct ext_workspace_manager_v1 *workspaces;
    struct hyprland_workspace_image_capture_source_manager_v1 *sources;
    group groups[MAX_GROUPS];
    space spaces[MAX_SPACES];
    bool overflow;
};

static group *find_group(rot_wl_windows *w, struct ext_workspace_group_handle_v1 *handle) {
    for (size_t i = 0; i < MAX_GROUPS; i++) {
        if (w->groups[i].handle == handle) {
            return &w->groups[i];
        }
    }
    return NULL;
}

static space *find_space(rot_wl_windows *w, struct ext_workspace_handle_v1 *handle) {
    for (size_t i = 0; i < MAX_SPACES; i++) {
        if (w->spaces[i].handle == handle) {
            return &w->spaces[i];
        }
    }
    return NULL;
}

static void group_capabilities(void *data, struct ext_workspace_group_handle_v1 *handle, uint32_t capabilities) {
    (void)data;
    (void)handle;
    (void)capabilities;
}

static void group_output_enter(void *data, struct ext_workspace_group_handle_v1 *handle, struct wl_output *output) {
    group *g = find_group(data, handle);
    if (g != NULL) {
        g->output = output;
    }
}

static void group_output_leave(void *data, struct ext_workspace_group_handle_v1 *handle, struct wl_output *output) {
    group *g = find_group(data, handle);
    if (g != NULL && g->output == output) {
        g->output = NULL;
    }
}

static void group_workspace_enter(void *data, struct ext_workspace_group_handle_v1 *handle,
                                  struct ext_workspace_handle_v1 *workspace) {
    space *s = find_space(data, workspace);
    if (s != NULL) {
        s->group = handle;
    }
}

static void group_workspace_leave(void *data, struct ext_workspace_group_handle_v1 *handle,
                                  struct ext_workspace_handle_v1 *workspace) {
    space *s = find_space(data, workspace);
    if (s != NULL && s->group == handle) {
        s->group = NULL;
    }
}

static void group_removed(void *data, struct ext_workspace_group_handle_v1 *handle) {
    group *g = find_group(data, handle);
    if (g != NULL) {
        *g = (group){0};
    }
    ext_workspace_group_handle_v1_destroy(handle);
}

static const struct ext_workspace_group_handle_v1_listener group_listener = {
    .capabilities = group_capabilities,
    .output_enter = group_output_enter,
    .output_leave = group_output_leave,
    .workspace_enter = group_workspace_enter,
    .workspace_leave = group_workspace_leave,
    .removed = group_removed,
};

static void space_text(void *data, struct ext_workspace_handle_v1 *handle, const char *text) {
    (void)data;
    (void)handle;
    (void)text;
}

static void space_coordinates(void *data, struct ext_workspace_handle_v1 *handle, struct wl_array *coordinates) {
    (void)data;
    (void)handle;
    (void)coordinates;
}

static void space_state(void *data, struct ext_workspace_handle_v1 *handle, uint32_t state) {
    space *s = find_space(data, handle);
    if (s != NULL) {
        s->active = (state & EXT_WORKSPACE_HANDLE_V1_STATE_ACTIVE) != 0U;
    }
}

static void space_capabilities(void *data, struct ext_workspace_handle_v1 *handle, uint32_t capabilities) {
    (void)data;
    (void)handle;
    (void)capabilities;
}

static void space_removed(void *data, struct ext_workspace_handle_v1 *handle) {
    space *s = find_space(data, handle);
    if (s != NULL) {
        *s = (space){0};
    }
    ext_workspace_handle_v1_destroy(handle);
}

static const struct ext_workspace_handle_v1_listener space_listener = {
    .id = space_text,
    .name = space_text,
    .coordinates = space_coordinates,
    .state = space_state,
    .capabilities = space_capabilities,
    .removed = space_removed,
};

static void manager_group(void *data, struct ext_workspace_manager_v1 *mgr,
                          struct ext_workspace_group_handle_v1 *handle) {
    (void)mgr;
    rot_wl_windows *w = data;
    group *g = find_group(w, NULL);
    if (g != NULL) {
        g->handle = handle;
    }
    w->overflow |= g == NULL;
    ext_workspace_group_handle_v1_add_listener(handle, &group_listener, w);
}

static void manager_workspace(void *data, struct ext_workspace_manager_v1 *mgr,
                              struct ext_workspace_handle_v1 *handle) {
    (void)mgr;
    rot_wl_windows *w = data;
    space *s = find_space(w, NULL);
    if (s != NULL) {
        s->handle = handle;
    }
    w->overflow |= s == NULL;
    ext_workspace_handle_v1_add_listener(handle, &space_listener, w);
}

static void manager_nothing(void *data, struct ext_workspace_manager_v1 *mgr) {
    (void)data;
    (void)mgr;
}

static const struct ext_workspace_manager_v1_listener manager_listener = {
    .workspace_group = manager_group,
    .workspace = manager_workspace,
    .done = manager_nothing,
    .finished = manager_nothing,
};

void rot_wl_windows_close(rot_wl_windows *w) {
    if (w == NULL) {
        return;
    }
    for (size_t i = 0; i < MAX_SPACES; i++) {
        if (w->spaces[i].handle != NULL) {
            ext_workspace_handle_v1_destroy(w->spaces[i].handle);
        }
    }
    for (size_t i = 0; i < MAX_GROUPS; i++) {
        if (w->groups[i].handle != NULL) {
            ext_workspace_group_handle_v1_destroy(w->groups[i].handle);
        }
    }
    if (w->sources != NULL) {
        hyprland_workspace_image_capture_source_manager_v1_destroy(w->sources);
    }
    if (w->workspaces != NULL) {
        ext_workspace_manager_v1_destroy(w->workspaces);
    }
    free(w);
}

rot_status rot_wl_windows_open(rot_wl_capture *cap) {
    if (cap->windows != NULL) {
        return ROT_OK;
    }
    if (!rot_wl_capabilities(cap).has_window_source) {
        return ROT_ERR_UNSUPPORTED;
    }
    rot_wl_windows *w = calloc(1, sizeof *w);
    if (w == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    cap->windows = w;
    w->sources = wl_registry_bind(cap->registry, cap->window_source_mgr_name,
                                  &hyprland_workspace_image_capture_source_manager_v1_interface, 1U);
    w->workspaces = wl_registry_bind(cap->registry, cap->workspace_mgr_name, &ext_workspace_manager_v1_interface, 1U);
    rot_status st = w->sources != NULL && w->workspaces != NULL ? ROT_OK : ROT_ERR_WAYLAND;
    if (st == ROT_OK) {
        ext_workspace_manager_v1_add_listener(w->workspaces, &manager_listener, w);
        st = rot_wl_roundtrip(cap->display, -1);
    }
    if (st == ROT_OK && w->overflow) {
        st = ROT_ERR_UNSUPPORTED;
    }
    if (st != ROT_OK) {
        rot_wl_windows_close(w);
        cap->windows = NULL;
    }
    return st;
}

struct ext_image_capture_source_v1 *rot_wl_windows_source(const rot_wl_capture *cap, size_t output, void **workspace) {
    rot_wl_windows *w = cap->windows;
    space *found = *workspace != NULL ? find_space(w, *workspace) : NULL;
    for (size_t i = 0; i < MAX_SPACES && *workspace == NULL && found == NULL; i++) {
        space *s = &w->spaces[i];
        const group *g = s->handle != NULL && s->active && s->group != NULL ? find_group(w, s->group) : NULL;
        if (g != NULL && g->output != NULL && g->output == cap->outputs[output].output) {
            found = s;
        }
    }
    if (found == NULL) {
        return NULL;
    }
    *workspace = found->handle;
    return hyprland_workspace_image_capture_source_manager_v1_create_source(
        w->sources, found->handle, HYPRLAND_WORKSPACE_IMAGE_CAPTURE_SOURCE_MANAGER_V1_CAPTURE_MODE_WINDOWS_ONLY);
}
