// What forgejo-api declares of ix's secrets (ix/secrets' secrets/declare.h; its name on ix/secrets' src/list.c): this
// PC's Forgejo token, devices/<pc>/forgejo-git/token, which a birth brings from the wad (genesis reads OpenBao for it).
#ifndef FORGEJO_SECRETS_H
#define FORGEJO_SECRETS_H

#include <secrets/declare.h>

#define FORGEJO_SECRETS(ONE, EACH) EACH(device, "devices/")
SECRETS_DECLARE(forgejo, "forgejo-api", FORGEJO_SECRETS);

// The rest of the name under this PC's: devices/<pc>/forgejo-git/token.
#define FORGEJO_TOKEN_SECRET "forgejo-git/token"

#endif
