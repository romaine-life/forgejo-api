// What the client's files share.
#ifndef FORGEJO_INTERNAL_H
#define FORGEJO_INTERNAL_H

#include "forgejo.h"

// A str as printf's "%.*s" takes it.
#define FORGEJO_S(s) (int)(s).len, (s).ptr

// Sets err to kind and the text, and returns status_failed.
STATUS [[gnu::format(printf, 3, 4)]] enum status forgejo_fail(struct forgejo_error *err, enum forgejo_kind kind,
                                                       const char *format, ...);

// Every page of a list, 50 at a time, until one comes back empty, appended to list (items of
// type).
STATUS enum status forgejo_pages(struct forgejo_client *c, str path, const struct decl_type *type, void *list,
                                 struct forgejo_error *err);

// Moves the items of from onto the end of to (both lists of items of type), leaving from empty.
void forgejo_list_append(const struct decl_type *type, void *to, void *from);

// Whether a and b are the same in ASCII, letters in any case.
bool forgejo_same_ascii(str a, str b);
// s lowercased in ASCII, appended to out.
void forgejo_lower(str s, struct buf *out);

#endif
