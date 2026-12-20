// ix/forgejo-api's doors (kb ix-doors-declared-in-c-generated-at-build; ix/decl's decl_doors.h): the API calls its
// client makes (src/client.c). The build makes the only code that calls them (<forgejo_doors.h>), and ix.exe says them
// in its record. An API anywhere else isn't reached.
#define FORGEJO_DOORS(IN, OUT, KEEPS)                                                                              \
    OUT(forgejo, "https://forgejo.romaine.life", DECL_DOOR_BY_FORGEJO_TOKEN | DECL_DOOR_BOOTSTRAP,                 \
        "the home Forgejo's API: pull requests, their statuses, merges, repos and releases, for the PR tools, "    \
        "menu-save and the phone; while Forgejo leads, until pull requests and landing leave it at crossover "     \
        "(kb absorbed-systems-during-genesis)")                                                                    \
    OUT(source, "https://ix.romaine.life", DECL_DOOR_BY_TOKEN,                                                     \
        "source's API, which answers as Forgejo's does, through the gateway: the pull requests of the repos "      \
        "homed on source, with this PC's token for source")
