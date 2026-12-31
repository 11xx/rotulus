/* Only the tray icon needs libsystemd, and most commands show none. */
#include "lazy.h"

#include <stdarg.h>

#include <systemd/sd-bus.h>

const unsigned sd_bus_object_vtable_format = 242;

/* A function with a variable list of arguments goes through the one that takes the list as a value. */
#define LIST(NAME, PARAMS, LAST, ...)                                                                                  \
    int NAME PARAMS {                                                                                                  \
        va_list ap;                                                                                                    \
        va_start(ap, LAST);                                                                                            \
        int r = NAME##v(__VA_ARGS__, ap);                                                                              \
        va_end(ap);                                                                                                    \
        return r;                                                                                                      \
    }

/* clang-format off */
#define INT(...) ROT_LAZY(ROT_SONAME_SYSTEMD, return, int, __VA_ARGS__)
#define BUS(...) ROT_LAZY(ROT_SONAME_SYSTEMD, return, sd_bus *, __VA_ARGS__)
BUS(sd_bus_flush_close_unref, (sd_bus *bus), (bus))
BUS(sd_bus_message_get_bus, (sd_bus_message *m), (m))
ROT_LAZY(ROT_SONAME_SYSTEMD, return, sd_bus_message *, sd_bus_message_unref, (sd_bus_message *m), (m))
ROT_LAZY(ROT_SONAME_SYSTEMD, return, sd_bus_slot *, sd_bus_slot_unref, (sd_bus_slot *slot), (slot))
INT(sd_bus_add_match, (sd_bus *bus, sd_bus_slot **slot, const char *match, sd_bus_message_handler_t callback, void *data), (bus, slot, match, callback, data))
INT(sd_bus_add_object_vtable, (sd_bus *bus, sd_bus_slot **slot, const char *path, const char *interface, const sd_bus_vtable *vtable, void *data), (bus, slot, path, interface, vtable, data))
INT(sd_bus_call, (sd_bus *bus, sd_bus_message *m, uint64_t usec, sd_bus_error *error, sd_bus_message **reply), (bus, m, usec, error, reply))
INT(sd_bus_get_fd, (sd_bus *bus), (bus))
INT(sd_bus_get_unique_name, (sd_bus *bus, const char **unique), (bus, unique))
INT(sd_bus_match_signal, (sd_bus *bus, sd_bus_slot **slot, const char *sender, const char *path, const char *interface, const char *member, sd_bus_message_handler_t callback, void *data), (bus, slot, sender, path, interface, member, callback, data))
INT(sd_bus_message_append_array, (sd_bus_message *m, char type, const void *ptr, size_t size), (m, type, ptr, size))
INT(sd_bus_message_close_container, (sd_bus_message *m), (m))
INT(sd_bus_message_enter_container, (sd_bus_message *m, char type, const char *contents), (m, type, contents))
INT(sd_bus_message_exit_container, (sd_bus_message *m), (m))
INT(sd_bus_message_is_empty, (sd_bus_message *m), (m))
INT(sd_bus_message_new_method_call, (sd_bus *bus, sd_bus_message **ret, const char *destination, const char *path, const char *interface, const char *member), (bus, ret, destination, path, interface, member))
INT(sd_bus_message_new_method_return, (sd_bus_message *m, sd_bus_message **ret), (m, ret))
INT(sd_bus_message_open_container, (sd_bus_message *m, char type, const char *contents), (m, type, contents))
INT(sd_bus_message_read_array, (sd_bus_message *m, char type, const void **ptr, size_t *size), (m, type, ptr, size))
INT(sd_bus_message_read_strv, (sd_bus_message *m, char ***ret), (m, ret))
INT(sd_bus_message_skip, (sd_bus_message *m, const char *types), (m, types))
INT(sd_bus_open_user, (sd_bus **ret), (ret))
INT(sd_bus_process, (sd_bus *bus, sd_bus_message **ret), (bus, ret))
INT(sd_bus_send, (sd_bus *bus, sd_bus_message *m, uint64_t *cookie), (bus, m, cookie))
INT(sd_bus_emit_signalv, (sd_bus *bus, const char *path, const char *interface, const char *member, const char *types, va_list ap), (bus, path, interface, member, types, ap))
INT(sd_bus_message_appendv, (sd_bus_message *m, const char *types, va_list ap), (m, types, ap))
INT(sd_bus_message_readv, (sd_bus_message *m, const char *types, va_list ap), (m, types, ap))
INT(sd_bus_reply_method_errorfv, (sd_bus_message *m, const char *name, const char *format, va_list ap), (m, name, format, ap))
INT(sd_bus_reply_method_returnv, (sd_bus_message *m, const char *types, va_list ap), (m, types, ap))
LIST(sd_bus_emit_signal, (sd_bus *bus, const char *path, const char *interface, const char *member, const char *types, ...), types, bus, path, interface, member, types)
LIST(sd_bus_message_append, (sd_bus_message *m, const char *types, ...), types, m, types)
LIST(sd_bus_message_read, (sd_bus_message *m, const char *types, ...), types, m, types)
LIST(sd_bus_reply_method_errorf, (sd_bus_message *m, const char *name, const char *format, ...), format, m, name, format)
LIST(sd_bus_reply_method_return, (sd_bus_message *m, const char *types, ...), types, m, types)
