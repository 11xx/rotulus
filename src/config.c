#define _POSIX_C_SOURCE 200809L

#include "config.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

rot_config rot_config_default(void) {
    return (rot_config){
        .fps = 15.0,
        .confidence = 0.42f,
        .min_shift = 10U,
        .overlay_enabled = true,
        .overlay_color_rgba = 0xF6C177FFU,
        .overlay_width = 4U,
        .output_dir = "",
        .format = ROT_FMT_AUTO,
        .copy = ROT_COPY_PATH,
        .notify = true,
    };
}

bool rot_parse_hex_rgba(const char *hex, uint32_t *out_rgba) {
    if (hex == NULL || out_rgba == NULL) {
        return false;
    }
    if (hex[0] == '#') {
        hex += 1;
    }
    size_t len = strlen(hex);
    if (len != 6U && len != 8U) {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        if (!isxdigit((unsigned char)hex[i])) {
            return false;
        }
    }
    errno = 0;
    char *end = NULL;
    unsigned long val = strtoul(hex, &end, 16);
    if (errno != 0 || end == NULL || *end != '\0') {
        return false;
    }
    if (len == 6U) {
        *out_rgba = ((uint32_t)val << 8U) | 0xFFU;
    } else {
        *out_rgba = (uint32_t)val;
    }
    return true;
}

bool rot_parse_overlay_width(const char *s, uint32_t *out_width) {
    if (s == NULL || out_width == NULL || s[0] == '\0' || !isdigit((unsigned char)s[0])) {
        return false;
    }
    errno = 0;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v < 1 || v > 64) {
        return false;
    }
    *out_width = (uint32_t)v;
    return true;
}

void rot_default_config_path(char *buf, size_t cap) {
    const char *env_cfg = getenv("ROTULUS_CONFIG");
    if (env_cfg != NULL && env_cfg[0] != '\0') {
        snprintf(buf, cap, "%s", env_cfg);
        return;
    }
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg != NULL && xdg[0] != '\0') {
        snprintf(buf, cap, "%s/rotulus/config.toml", xdg);
        return;
    }
    const char *home = getenv("HOME");
    snprintf(buf, cap, "%s/.config/rotulus/config.toml", home != NULL ? home : ".");
}

static char *trim_ws(char *s) {
    while (*s != '\0' && isspace((unsigned char)*s)) {
        s += 1;
    }
    size_t len = strlen(s);
    while (len > 0U && isspace((unsigned char)s[len - 1U])) {
        s[len - 1U] = '\0';
        len -= 1U;
    }
    return s;
}

static bool parse_bool_val(const char *v, bool *out) {
    if (strcmp(v, "true") == 0) {
        *out = true;
        return true;
    }
    if (strcmp(v, "false") == 0) {
        *out = false;
        return true;
    }
    return false;
}

static void unquote_in_place(char *s) {
    size_t len = strlen(s);
    if (len >= 2U && ((s[0] == '"' && s[len - 1U] == '"') || (s[0] == '\'' && s[len - 1U] == '\''))) {
        memmove(s, s + 1, len - 2U);
        s[len - 2U] = '\0';
    }
}

static bool apply_kv(rot_config *cfg, const char *section, const char *key, char *val, char *err_buf, size_t err_cap) {
    unquote_in_place(val);
    if (strcmp(section, "capture") == 0) {
        if (strcmp(key, "fps") == 0) {
            char *end = NULL;
            double v = strtod(val, &end);
            if (end == val || *end != '\0' || v <= 0.0) {
                snprintf(err_buf, err_cap, "invalid capture.fps: %s", val);
                return false;
            }
            cfg->fps = v;
            return true;
        }
        if (strcmp(key, "confidence") == 0) {
            char *end = NULL;
            double v = strtod(val, &end);
            if (end == val || *end != '\0' || v < 0.0 || v > 1.0) {
                snprintf(err_buf, err_cap, "invalid capture.confidence: %s", val);
                return false;
            }
            cfg->confidence = (float)v;
            return true;
        }
        if (strcmp(key, "min_shift") == 0) {
            char *end = NULL;
            long v = strtol(val, &end, 10);
            if (end == val || *end != '\0' || v < 1 || v > 10000) {
                snprintf(err_buf, err_cap, "invalid capture.min_shift: %s", val);
                return false;
            }
            cfg->min_shift = (uint32_t)v;
            return true;
        }
        if (strcmp(key, "mask_cursor") == 0) {
            bool ignored = true;
            if (!parse_bool_val(val, &ignored)) {
                snprintf(err_buf, err_cap, "invalid capture.mask_cursor: %s", val);
                return false;
            }
            return true;
        }
        /* Accept legacy scrollshot capture keys gracefully without failing. */
        if (strcmp(key, "polarity") == 0 || strcmp(key, "storage") == 0 || strcmp(key, "memory_limit_mib") == 0) {
            return true;
        }
        snprintf(err_buf, err_cap, "unknown capture key: %s", key);
        return false;
    }
    if (strcmp(section, "overlay") == 0) {
        if (strcmp(key, "enabled") == 0) {
            return parse_bool_val(val, &cfg->overlay_enabled);
        }
        if (strcmp(key, "color") == 0) {
            if (!rot_parse_hex_rgba(val, &cfg->overlay_color_rgba)) {
                snprintf(err_buf, err_cap, "invalid overlay.color: %s", val);
                return false;
            }
            return true;
        }
        if (strcmp(key, "width") == 0) {
            if (!rot_parse_overlay_width(val, &cfg->overlay_width)) {
                snprintf(err_buf, err_cap, "invalid overlay.width: %s", val);
                return false;
            }
            return true;
        }
        snprintf(err_buf, err_cap, "unknown overlay key: %s", key);
        return false;
    }
    if (strcmp(section, "output") == 0) {
        if (strcmp(key, "directory") == 0) {
            snprintf(cfg->output_dir, sizeof cfg->output_dir, "%s", val);
            return true;
        }
        if (strcmp(key, "format") == 0) {
            if (strcmp(val, "auto") == 0) {
                cfg->format = ROT_FMT_AUTO;
            } else if (strcmp(val, "png") == 0) {
                cfg->format = ROT_FMT_PNG;
            } else if (strcmp(val, "jxl") == 0) {
                cfg->format = ROT_FMT_JXL;
            } else {
                snprintf(err_buf, err_cap, "unknown output.format: %s", val);
                return false;
            }
            return true;
        }
        if (strcmp(key, "copy") == 0) {
            if (strcmp(val, "none") == 0) {
                cfg->copy = ROT_COPY_NONE;
            } else if (strcmp(val, "path") == 0) {
                cfg->copy = ROT_COPY_PATH;
            } else if (strcmp(val, "image") == 0) {
                cfg->copy = ROT_COPY_IMAGE;
            } else {
                snprintf(err_buf, err_cap, "unknown output.copy: %s", val);
                return false;
            }
            return true;
        }
        if (strcmp(key, "notify") == 0) {
            return parse_bool_val(val, &cfg->notify);
        }
        snprintf(err_buf, err_cap, "unknown output key: %s", key);
        return false;
    }
    snprintf(err_buf, err_cap, "unknown configuration section: %s", section);
    return false;
}

static void strip_comment(char *line) {
    char quote = '\0';
    for (char *p = line; *p != '\0'; ++p) {
        if (quote != '\0') {
            if (*p == quote) {
                quote = '\0';
            }
        } else if (*p == '"' || *p == '\'') {
            quote = *p;
        } else if (*p == '#') {
            *p = '\0';
            return;
        }
    }
}

rot_status rot_config_load(const char *path_override, rot_config *out, char *err_buf, size_t err_cap) {
    if (out == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    rot_config cfg = rot_config_default();
    char path[4096];
    if (path_override != NULL && path_override[0] != '\0') {
        snprintf(path, sizeof path, "%s", path_override);
    } else {
        rot_default_config_path(path, sizeof path);
    }
    FILE *fp = fopen(path, "r");
    if (fp == NULL) {
        if (errno == ENOENT) {
            *out = cfg;
            return ROT_OK;
        }
        if (err_buf != NULL && err_cap > 0U) {
            snprintf(err_buf, err_cap, "could not open %s", path);
        }
        return ROT_ERR_IO;
    }

    char section[64] = "";
    char line[1024];
    while (fgets(line, sizeof line, fp) != NULL) {
        strip_comment(line);
        char *trimmed = trim_ws(line);
        if (trimmed[0] == '\0') {
            continue;
        }
        size_t len = strlen(trimmed);
        if (trimmed[0] == '[' && trimmed[len - 1U] == ']') {
            trimmed[len - 1U] = '\0';
            snprintf(section, sizeof section, "%s", trim_ws(trimmed + 1));
            continue;
        }
        char *eq = strchr(trimmed, '=');
        if (eq == NULL) {
            fclose(fp);
            if (err_buf != NULL && err_cap > 0U) {
                snprintf(err_buf, err_cap, "malformed config line: %s", trimmed);
            }
            return ROT_ERR_INVALID_ARG;
        }
        *eq = '\0';
        char *key = trim_ws(trimmed);
        char *val = trim_ws(eq + 1);
        if (!apply_kv(&cfg, section, key, val, err_buf, err_cap)) {
            fclose(fp);
            return ROT_ERR_INVALID_ARG;
        }
    }
    fclose(fp);
    *out = cfg;
    return ROT_OK;
}
