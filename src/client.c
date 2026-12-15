#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#include "net.h"
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <inttypes.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <time.h>

typedef struct {
    const char *op, *keys[4], *usage;
    int count;
    bool optional_last;
} Command;
static const Command commands[] = {
    {"REGISTER", {"username", "password"}, "username | password", 2, false},
    {"LOGIN", {"username", "password"}, "username | password", 2, false},
    {"CREATE_EVENT",
     {"starts_at", "location", "description", "creation_key"},
     "starts_at | location | description [| creation_key]",
     4, true},
    {"LIST_PARTICIPANTS", {"event_id", "after"}, "event_id [| after]", 2, true},
    {"LIST_EVENTS", {"after"}, "[after]", 1, true},
    {"INVITE", {"event_id", "username"}, "event_id | username", 2, false},
    {"ACCEPT_INVITE", {"event_id"}, "event_id", 1, false},
    {"JOIN_REQUEST", {"event_id"}, "event_id", 1, false},
    {"APPROVE_JOIN", {"event_id", "username"}, "event_id | username", 2, false},
    {"LIST_PENDING", {"after"}, "[after]", 1, true}};
static const char COLOR_ACCENT[] = "\x1b[36m";
static const char COLOR_SUCCESS[] = "\x1b[32m";
static const char COLOR_WARNING[] = "\x1b[33m";
static const char COLOR_ERROR[] = "\x1b[31m";
static const char COLOR_NOTIFICATION[] = "\x1b[1;35m";
static const char COLOR_RESET[] = "\x1b[0m";

typedef struct {
    const char *op, *label, *success, *prompts[3];
} Action;

static const Action menu[] = {
    {"LOGIN", "Log in", "Logged in successfully.", {"Username", "Password"}},
    {"REGISTER", "Register", "Account created successfully.", {"Username", "Password"}},
    {"CREATE_EVENT", "Create an event", "Event created.",
     {"Start time (e.g. 2026-12-20T19:00:00+07:00)", "Location", "Description"}},
    {"INVITE", "Invite a user to an event", "Invitation sent.", {"Event ID", "Username to invite"}},
    {"ACCEPT_INVITE", "Accept an invitation", "Invitation accepted.", {"Event ID"}},
    {"JOIN_REQUEST", "Request to join an event", "Join request sent.", {"Event ID"}},
    {"APPROVE_JOIN", "Approve a join request", "Join request approved.", {"Event ID", "Requester username"}},
    {"LIST_EVENTS", "View events", NULL, {NULL}},
    {"LIST_PENDING", "View pending invitations and join requests", NULL, {NULL}},
    {"LIST_PARTICIPANTS", "View event participants", NULL, {"Event ID"}}
};

typedef struct {
    int64_t id;
    char *user;
    bool invite;
} PendingEntry;

typedef struct {
    enum { NO_LIST, PENDING_PAGE, EVENT_PAGE, MEMBERS_PAGE } page;
    enum { ALL_EVENTS, OWN_EVENTS, OTHER_EVENTS, INVITATIONS, REQUESTS, ALL_PENDING } filter;
    const char *title;
    int64_t member_event;
    size_t offset, row_count, row_capacity;
    struct ListRow *rows;
    bool selecting;
    PendingEntry *entries;
    size_t count, capacity, position;
    int64_t cursor;

} EventList;

enum { PAGE_SIZE = 5 };

typedef struct ListRow {
    int64_t id;
    cJSON *data;
    const PendingEntry *entry;
    bool owns_data;
} ListRow;

typedef struct {
    Channel channel;
    int next_id, pending;
    bool done, interactive;
    char *account;
    const Action *action;
    const Command *form;
    cJSON *request;
    int step;
    EventList list, parent;
} Client;

static void help(void) {
    for (size_t i = 0; i < sizeof commands / sizeof *commands; i++)
        printf("%-14s %s\n", commands[i].op, commands[i].usage);
    puts("HELP\nQUIT");
}

static char *trim(char *s) {
    while (isspace((unsigned char)*s))
        s++;
    char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1]))
        *--end = 0;
    return s;
}

static bool add_args(cJSON *request, const Command *cmd, char *args) {
    if (!strncmp(args, "--json ", 7)) {
        const char *json = args + 7;
        if (!valid_json_text((const unsigned char *)json, strlen(json)))
            return false;
        cJSON *array = cJSON_ParseWithOpts(json, NULL, true);
        int count = cJSON_GetArraySize(array);
        bool ok = cJSON_IsArray(array) && count >= cmd->count - cmd->optional_last && count <= cmd->count;
        for (int i = 0; ok && i < count; i++) {
            cJSON *value = cJSON_DetachItemFromArray(array, 0);
            ok = cJSON_AddItemToObject(request, cmd->keys[i], value);
            if (!ok)
                cJSON_Delete(value);
        }
        cJSON_Delete(array);
        return ok;
    }
    if (!cmd->count)
        return !*args;
    for (int i = 0; i < cmd->count; i++) {
        if ((!args || !*args) && cmd->optional_last && i == cmd->count - 1)
            return true;
        char *next = strchr(args, '|');
        if ((next && i + 1 == cmd->count) || (!next && i + 1 < cmd->count - cmd->optional_last))
            return false;
        if (next)
            *next++ = 0;
        char *value = trim(args);
        if (!*value)
            return false;
        if ((!strcmp(cmd->keys[i], "event_id") || !strcmp(cmd->keys[i], "after"))) {
            char *end;
            errno = 0;
            long long n = strtoll(value, &end, 10);
            if (*end || errno || n <= 0 || n > MAX_JSON_ID)
                return false;
            cJSON_AddNumberToObject(request, cmd->keys[i], (double)n);
        } else
            cJSON_AddStringToObject(request, cmd->keys[i], value);
        args = next;
    }
    return true;
}

static void prompt(const Client *c) {
    printf("%s > ", c->form && (c->list.page == NO_LIST || c->list.selecting) ? c->action->prompts[c->step] : "Select");
    fflush(stdout);
}

static size_t menu_count(const Client *c) {
    return c->account ? sizeof menu / sizeof *menu - 2 : 2;
}

static void show_menu(const Client *c) {
    printf("\nEVENT MANAGER");
    if (c->account)
        printf("    Account: %s%s%s", COLOR_ACCENT, c->account, COLOR_RESET);
    puts("\n");
    const Action *items = menu + (c->account ? 2 : 0);
    for (size_t i = 0; i < menu_count(c); i++)
        printf("%s%zu%s. %s\n", COLOR_ACCENT, i + 1, COLOR_RESET, items[i].label);
    printf("%s0%s. Quit\n\n", COLOR_ACCENT, COLOR_RESET);
}


static bool send_request(Client *c, const char *op, cJSON *req) {
    if (!req || !cJSON_AddStringToObject(req, "type", "request") ||
        !cJSON_AddStringToObject(req, "op", op) || !cJSON_AddNumberToObject(req, "id", c->next_id) ||
        !queue_json(&c->channel, req))
        return false;
    c->pending = c->next_id;
    c->next_id = c->next_id == INT_MAX ? 1 : c->next_id + 1;
    return true;
}

static void submit(Client *c, const Command *cmd, cJSON *req) {
    if (send_request(c, cmd->op, req)) {
        c->action = NULL;
        for (size_t i = 0; i < sizeof menu / sizeof *menu; i++)
            if (menu[i].success && !strcmp(menu[i].op, cmd->op))
                c->action = &menu[i];
    } else
        fputs("Could not send the command.\n", stderr);
}

static void clear_list(EventList *list) {
    for (size_t i = 0; i < list->count; i++)
        free(list->entries[i].user);
    free(list->entries);
    for (size_t i = 0; i < list->row_count; i++)
        if (list->rows[i].owns_data)
            cJSON_Delete(list->rows[i].data);
    free(list->rows);
    *list = (EventList){0};
}

static bool request_page(Client *c, int64_t after) {
    const char *op = c->list.page == PENDING_PAGE ? "LIST_PENDING" :
                     c->list.page == MEMBERS_PAGE ? "LIST_PARTICIPANTS" : "LIST_EVENTS";
    cJSON *req = cJSON_CreateObject();
    bool ok = req && (!c->list.member_event || cJSON_AddNumberToObject(req, "event_id", (double)c->list.member_event)) &&
              (!after || cJSON_AddNumberToObject(req, "after", (double)after)) &&
              send_request(c, op, req);
    cJSON_Delete(req);
    if (ok)
        c->list.cursor = after;
    return ok;
}

static void print_status(const char *stamp) {
    struct tm start = {0};
    int year, month, off_hour = 0, off_min = 0;
    if (!stamp || strlen(stamp) < 20 ||
        sscanf(stamp, "%4d-%2d-%2dT%2d:%2d:%2d", &year, &month, &start.tm_mday,
               &start.tm_hour, &start.tm_min, &start.tm_sec) != 6)
        return;
    const char *zone = stamp + 19;
    long fraction = 0;
    if (*zone == '.') {
        long place = 100000000;
        while (isdigit((unsigned char)*++zone)) {
            fraction += (*zone - '0') * place;
            place /= 10;
        }
    }
    if (*zone != 'Z' && ((*zone != '+' && *zone != '-') ||
                          sscanf(zone + 1, "%2d:%2d", &off_hour, &off_min) != 2))
        return;
    start.tm_year = year - 1900;
    start.tm_mon = month - 1;
    time_t seconds = timegm(&start) - (*zone == '-' ? -1 : 1) * (off_hour * 3600 + off_min * 60);
    struct timespec now;
    if (clock_gettime(CLOCK_REALTIME, &now) == 0) {
        if (seconds > now.tv_sec || (seconds == now.tv_sec && fraction > now.tv_nsec))
            fputs("   Upcoming", stdout);
        else
            printf("   %sStart time passed%s", COLOR_WARNING, COLOR_RESET);
    }
}

static void show_event(int64_t id, const cJSON *event) {
    printf("\nEvent ID %s%" PRId64 "%s", COLOR_ACCENT, id, COLOR_RESET);
    if (!event) {
        puts("   Event details unavailable.");
        return;
    }
    const char *stamp = field(event, "starts_at");
    printf("   %s\n  Owner: %s\n  Location: %s\n  Start time: %s",
           field(event, "description"), field(event, "owner"), field(event, "location"), stamp);
    print_status(stamp);
    putchar('\n');
}

static int compare_entry(const void *a, const void *b) {
    const PendingEntry *left = a, *right = b;
    if (left->id == right->id)
        return strcmp(left->user, right->user);
    return left->id < right->id ? -1 : 1;
}

static bool collect_pending(EventList *list, const cJSON *rows, bool invite) {
    const cJSON *row;
    cJSON_ArrayForEach(row, rows) {
        if (list->count == list->capacity) {
            size_t capacity = list->capacity ? list->capacity * 2 : 16;
            PendingEntry *entries = realloc(list->entries, capacity * sizeof *entries);
            if (!entries)
                return false;
            list->entries = entries;
            list->capacity = capacity;
        }
        const char *user = field(row, invite ? "from" : "username");
        PendingEntry entry = {.invite = invite, .id = positive_id(row, "event_id"), .user = user ? strdup(user) : NULL};
        if (!entry.user)
            return false;
        list->entries[list->count++] = entry;
    }
    return true;
}

static void close_form(Client *c) {
    cJSON_Delete(c->request);
    c->request = NULL;
    c->form = NULL;
}

static bool cache_row(EventList *list, int64_t id, const cJSON *data, const PendingEntry *entry) {
    if (list->row_count == list->row_capacity) {
        size_t capacity = list->row_capacity ? list->row_capacity * 2 : 16;
        ListRow *rows = realloc(list->rows, capacity * sizeof *rows);
        if (!rows)
            return false;
        list->rows = rows;
        list->row_capacity = capacity;
    }
    bool share = entry && list->row_count && list->rows[list->row_count - 1].id == id;
    cJSON *copy = share ? list->rows[list->row_count - 1].data : cJSON_Duplicate(data, true);
    if (data && !copy)
        return false;
    list->rows[list->row_count++] = (ListRow){id, copy, entry, !share};
    return true;
}

static bool cache_pending_entry(EventList *list, const cJSON *event) {
    const PendingEntry *entry = &list->entries[list->position++];
    return cache_row(list, entry->id, event, entry);
}

static bool can_select(const Client *c) {
    return c->list.row_count && c->list.page != MEMBERS_PAGE &&
           strcmp(c->form->op, "LIST_EVENTS") && strcmp(c->form->op, "LIST_PENDING");
}

static void render_page(const Client *c) {
    const EventList *list = &c->list;
    bool pending_title = list->filter == INVITATIONS || list->filter == REQUESTS;
    printf("\n%s%s%s - Page %zu\n", pending_title ? COLOR_ACCENT : "", list->title,
           pending_title ? COLOR_RESET : "", list->offset / PAGE_SIZE + 1);
    if (!list->row_count)
        puts(list->page == MEMBERS_PAGE ? "No participants." : "No matching entries.");
    // Each request counts toward the page size, even when event details are grouped.
    int sections = list->filter == ALL_PENDING ? 2 : 1;
    for (int section = 0; section < sections; section++) {
        bool heading = true;
        for (size_t i = list->offset; i < list->row_count && i < list->offset + PAGE_SIZE; i++) {
            const ListRow *row = &list->rows[i];
            if (list->page == MEMBERS_PAGE) {
                puts(field(row->data, "username"));
                continue;
            }
            const PendingEntry *entry = row->entry;
            if (sections == 2) {
                if (entry->invite != (section == 0))
                    continue;
                if (heading)
                    printf("%s%s%s\n", COLOR_ACCENT,
                           section == 0 ? "Pending invitations" : "Pending join requests", COLOR_RESET);
                heading = false;
            }
            show_event(row->id, row->data);
            if (entry) {
                printf("  %s: %s", entry->invite ? "Invited by" : "Requested by", entry->user);
                while (i + 1 < list->row_count && i + 1 < list->offset + PAGE_SIZE &&
                       list->rows[i + 1].id == row->id && list->rows[i + 1].entry->invite == entry->invite)
                    printf(", %s", list->rows[++i].entry->user);
                putchar('\n');
            }
        }
    }
    putchar('\n');
    if (can_select(c))
        puts("1. Select an event");
    if (list->offset + PAGE_SIZE < list->row_count)
        puts("2. Next page");
    if (list->offset)
        puts("3. Previous page");
    puts("0. Back");
}

static void back(Client *c) {
    clear_list(&c->list);
    if (c->parent.page != NO_LIST) {
        c->list = c->parent;
        c->parent = (EventList){0};
        render_page(c);
    } else {
        close_form(c);
        show_menu(c);
    }
}

// Fetch another wire page only when the current screen still needs rows or lookahead.
static bool fill_page(Client *c) {
    EventList *list = &c->list;
    if (list->cursor && list->row_count <= list->offset + PAGE_SIZE)
        return request_page(c, list->cursor);
    render_page(c);
    return true;
}

static bool list_response(Client *c, const cJSON *data) {
    EventList *list = &c->list;
    int64_t next = positive_id(data, "next_cursor");
    if (next && next <= list->cursor)
        return false;
    list->cursor = next;
    if (list->page == PENDING_PAGE) {
        if (list->filter != REQUESTS &&
            !collect_pending(list, cJSON_GetObjectItemCaseSensitive(data, "invites"), true))
            return false;
        if (list->filter != INVITATIONS &&
            !collect_pending(list, cJSON_GetObjectItemCaseSensitive(data, "join_requests"), false))
            return false;
        if (next)
            return request_page(c, next);
        if (list->count) {
            qsort(list->entries, list->count, sizeof *list->entries, compare_entry);
            list->page = EVENT_PAGE;
            return request_page(c, 0);
        }
    } else if (list->page == MEMBERS_PAGE) {
        const cJSON *member;
        cJSON_ArrayForEach(member, cJSON_GetObjectItemCaseSensitive(data, "participants"))
            if (!cache_row(list, 0, member, NULL))
                return false;
    } else {
        const cJSON *event;
        cJSON_ArrayForEach(event, cJSON_GetObjectItemCaseSensitive(data, "events")) {
            int64_t id = positive_id(event, "event_id");
            if (list->count) {
                while (list->position < list->count && list->entries[list->position].id <= id)
                    if (!cache_pending_entry(list, list->entries[list->position].id == id ? event : NULL))
                        return false;
            } else {
                bool own = !strcmp(field(event, "owner"), c->account);
                if ((list->filter == ALL_EVENTS || own == (list->filter == OWN_EVENTS)) &&
                    !cache_row(list, id, event, NULL))
                    return false;
            }
        }
        if (list->count && list->position == list->count)
            list->cursor = 0;
        if (!list->cursor)
            while (list->position < list->count)
                if (!cache_pending_entry(list, NULL))
                    return false;
    }
    return fill_page(c);
}

static void navigate(Client *c, char *line) {
    EventList *list = &c->list;
    const char *choice = trim(line);
    if (!strcmp(choice, "0")) {
        back(c);
    } else if (!strcmp(choice, "2") && list->offset + PAGE_SIZE < list->row_count) {
        list->offset += PAGE_SIZE;
        if (!fill_page(c))
            c->done = true;
    } else if (!strcmp(choice, "3") && list->offset) {
        list->offset -= PAGE_SIZE;
        render_page(c);
    } else if (!strcmp(choice, "1") && can_select(c)) {
        list->selecting = true;
    } else {
        printf("%sInvalid selection. Please try again.%s\n", COLOR_ERROR, COLOR_RESET);
    }
}

static void form_input(Client *c, char *line) {
    const char *key = c->form->keys[c->step];
    if (!strcmp(key, "event_id")) {
        char *end;
        char *value = trim(line);
        errno = 0;
        long long id = strtoll(value, &end, 10);
        if (errno || *end || id <= 0 || id > MAX_JSON_ID) {
            printf("%sInvalid event ID.%s\n", COLOR_ERROR, COLOR_RESET);
            return;
        }
        if (!strcmp(c->form->op, "LIST_PARTICIPANTS")) {
            c->list.selecting = false;
            c->parent = c->list;
            c->list = (EventList){.page = MEMBERS_PAGE, .member_event = id, .title = "Participants"};
            if (!request_page(c, 0))
                back(c);
            return;
        }
        clear_list(&c->list);
        cJSON_AddNumberToObject(c->request, key, (double)id);
    } else {
        if (!strcmp(key, "username"))
            line = trim(line);
        if (!*line) {
            printf("%sThis field is required.%s\n", COLOR_ERROR, COLOR_RESET);
            return;
        }
        cJSON_AddStringToObject(c->request, key, line);
    }
    c->step++;
    if (c->step < c->form->count - c->form->optional_last)
        return;
    submit(c, c->form, c->request);
    cJSON_Delete(c->request);
    c->request = NULL;
    c->form = NULL;
}

static void command(Client *c, char *line) {
    char *op = trim(line);
    char *args = op + strcspn(op, " \t");
    if (*args)
        *args++ = 0;
    args = trim(args);
    if (c->interactive && strlen(op) == 1 && !*args && isdigit((unsigned char)*op)) {
        size_t choice = (size_t)(*op - '0');
        if (!choice) {
            c->done = true;
            return;
        }
        if (choice <= menu_count(c)) {
            c->action = &menu[(c->account ? 2 : 0) + choice - 1];
            for (size_t i = 0; i < sizeof commands / sizeof *commands; i++)
                if (!strcmp(commands[i].op, c->action->op)) {
                    c->request = cJSON_CreateObject();
                    if (!c->request) {
                        c->done = true;
                        return;
                    }
                    c->form = &commands[i];
                    c->step = 0;
                    if (c->account && choice >= 2) {
                        static const EventList views[] = {
                            {.page = EVENT_PAGE, .filter = OWN_EVENTS, .title = "Your events"},
                            {.page = PENDING_PAGE, .filter = INVITATIONS, .title = "Pending invitations"},
                            {.page = EVENT_PAGE, .filter = OTHER_EVENTS, .title = "Events"},
                            {.page = PENDING_PAGE, .filter = REQUESTS, .title = "Pending join requests"},
                            {.page = EVENT_PAGE, .filter = ALL_EVENTS, .title = "Events"},
                            {.page = PENDING_PAGE, .filter = ALL_PENDING, .title = "Pending invitations and join requests"},
                            {.page = EVENT_PAGE, .filter = OWN_EVENTS, .title = "Your events"}
                        };
                        c->list = views[choice - 2];
                        if (!request_page(c, 0)) {
                            puts("Could not load the list.");
                            close_form(c);
                            clear_list(&c->list);
                        }
                    }
                    return;
                }
        }
    }
    if (!*op && !c->interactive)
        return;
    if (!strcasecmp(op, "HELP")) {
        help();
        return;
    }
    if (!strcasecmp(op, "QUIT")) {
        c->done = true;
        return;
    }
    for (size_t i = 0; i < sizeof commands / sizeof *commands; i++) {
        const Command *cmd = &commands[i];
        if (strcasecmp(op, cmd->op))
            continue;
        cJSON *req = cJSON_CreateObject();
        if (!add_args(req, cmd, args))
            fprintf(stderr, "Usage: %s %s\n", cmd->op, cmd->usage);
        else
            submit(c, cmd, req);
        cJSON_Delete(req);
        return;
    }
    if (c->interactive)
        printf("%sInvalid selection. Please try again.%s\n", COLOR_ERROR, COLOR_RESET);
    else
        fputs("Invalid command. Type HELP to see the command syntax.\n", stderr);
}

static bool display(void *context, const cJSON *message) {
    Client *client = context;
    const char *type = field(message, "type");
    if (!type)
        return false;
    if (!strcmp(type, "response")) {
        if (!client->pending || positive_id(message, "id") != client->pending)
            return false;
        client->pending = 0;
        if (client->interactive) {
            const cJSON *data = cJSON_GetObjectItemCaseSensitive(message, "data");
            if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(message, "ok"))) {
                const char *error = field(cJSON_GetObjectItemCaseSensitive(message, "error"), "message");
                printf("%s%s%s\n", COLOR_ERROR, error ? error : "Request failed.", COLOR_RESET);
                if (client->list.page != NO_LIST) {
                    if (client->list.count && client->list.page == EVENT_PAGE) {
                        if (!list_response(client, NULL))
                            return false;
                    } else {
                        back(client);
                    }
                    prompt(client);
                    return true;
                }
            } else if (client->list.page != NO_LIST) {
                if (!list_response(client, data))
                    return false;
                if (!client->pending)
                    prompt(client);
                return true;
            } else if (client->action) {
                if (!strcmp(client->action->op, "LOGIN")) {
                    const char *name = field(data, "username");
                    if (!name || !(client->account = strdup(name)))
                        return false;
                    for (char *p = client->account; *p; p++)
                        if (iscntrl((unsigned char)*p))
                            *p = '?';
                }
                printf("%s%s", COLOR_SUCCESS, client->action->success);
                if (!strcmp(client->action->op, "CREATE_EVENT"))
                    printf(" Event ID: %" PRId64 ".", positive_id(data, "event_id"));
                puts(COLOR_RESET);
            } else {
                char *result = cJSON_PrintUnformatted(data);
                if (!result)
                    return false;
                puts(result);
                cJSON_free(result);
            }
            show_menu(client);
            prompt(client);
            return true;
        }
    } else if (strcmp(type, "notification"))
        return false;
    const char *action = NULL;
    const char *sender = field(message, "from");
    int64_t event = positive_id(message, "event_id");
    if (client->interactive) {
        putchar('\n');
        const char *op = field(message, "op");
        if (op && !strcmp(op, "INVITE_RECEIVED"))
            action = "invited you to";
        else if (op && !strcmp(op, "INVITE_ACCEPTED"))
            action = "accepted your invitation to";
        else if (op && !strcmp(op, "JOIN_REQUEST_RECEIVED"))
            action = "requested to join";
        else if (op && !strcmp(op, "JOIN_REQUEST_APPROVED"))
            action = "approved your request to join";
    }
    if (action && sender && event) {
        const char *description = field(message, "description");
        printf("%s%s %s event %" PRId64, COLOR_NOTIFICATION, sender, action, event);
        if (description)
            printf(" (%s)", description);
        printf(".%s\n", COLOR_RESET);
    } else {
        char *json = cJSON_PrintUnformatted(message);
        if (!json)
            return false;
        puts(json);
        cJSON_free(json);
    }
    if (client->interactive && !client->pending)
        prompt(client);
    fflush(stdout);
    return true;
}

static int run(int fd) {
    Client c = {.next_id = 1, .interactive = isatty(STDIN_FILENO) && isatty(STDOUT_FILENO)};
    if (c.interactive) {
        show_menu(&c);
        prompt(&c);
    }
    char line[FRAME_LIMIT + 1];
    size_t length = 0;
    bool overflow = false;
    int status = 0;
    while (!c.done || c.pending) {
        struct pollfd fds[] = {{.fd = fd, .events = POLLIN | (c.channel.queued ? POLLOUT : 0)},
                               {.fd = c.pending || c.done ? -1 : STDIN_FILENO, .events = POLLIN}};
        if (poll(fds, 2, -1) < 0) {
            if (errno == EINTR)
                continue;
            status = 1;
            break;
        }
        if ((fds[0].revents & (POLLERR | POLLNVAL)) ||
            ((fds[0].revents & (POLLIN | POLLHUP)) &&
             !receive_frames(fd, &c.channel, display, &c)) ||
            ((fds[0].revents & POLLOUT) && !flush_frames(fd, &c.channel))) {
            fputs("Connection closed.\n", stderr);
            status = 1;
            break;
        }
        if (fds[1].revents & (POLLERR | POLLNVAL)) {
            status = 1;
            break;
        }
        if (fds[1].revents & (POLLIN | POLLHUP)) {
            char ch;
            ssize_t n = read(STDIN_FILENO, &ch, 1);
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0) {
                status = 1;
                break;
            }
            if (!n || ch == '\n') {
                line[length] = 0;
                if (!n && c.interactive)
                    c.done = true;
                else if (overflow)
                    fputs("Command too long.\n", stderr);
                else if (c.list.page != NO_LIST && !c.list.selecting)
                    navigate(&c, line);
                else if (c.form)
                    form_input(&c, line);
                else
                    command(&c, line);
                if (c.interactive && !c.pending && !c.done)
                    prompt(&c);
                length = 0;
                overflow = false;
                if (!n)
                    c.done = true;
            } else if (length < FRAME_LIMIT)
                line[length++] = ch;
            else
                overflow = true;
        }
    }
    cJSON_Delete(c.request);
    clear_list(&c.list);
    clear_list(&c.parent);
    free(c.account);
    free(c.channel.output);
    return status;
}

int main(int argc, char **argv) {
    if (argc > 3) {
        fprintf(stderr, "Usage: client [host [port]]\n");
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);
    int fd = tcp_socket(argc > 1 ? argv[1] : "127.0.0.1", argc > 2 ? argv[2] : "5050", false);
    if (fd < 0) {
        perror("connect");
        return 1;
    }
    int status = run(fd);
    close(fd);
    return status;
}
