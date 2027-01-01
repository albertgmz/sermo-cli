/* State shared by the TUI modules (tui*.c). */
#ifndef TUI_SCREEN_H
#define TUI_SCREEN_H

#include "api.h"
#include "attach.h"
#include "tui.h"

#define STACK_MAX 16
#define PAGE_ITEMS 20
#define SIGN_IN_HINT "Pulsa i para entrar"
#define NEED_KEY "Se necesita iniciar sesión. " SIGN_IN_HINT
/* Bytes of a secret typed on the prompt line. */
#define SECRET_MAX 1024

typedef enum { SCR_NONE, SCR_FORUMS, SCR_THREADS, SCR_THREAD, SCR_SEARCH, SCR_ALERTS, SCR_CHATS, SCR_CHAT, SCR_RECENT }
    Kind;

typedef struct {
    char *label;
    char *name; /* heading of the screen it opens */
    long long id;
    Kind opens;
    long long page, post; /* where it opens, and the post or message to select there */
    char *url;            /* target of an alert */
    char *detail;         /* right-hand columns, already aligned; NULL if none */
    int mark;             /* unread */
    int top;              /* a forum or category with no parent */
} Item;

/* One post or message of a reading screen. */
typedef struct {
    long long id, position;
    size_t offset; /* of the empty line that stands for its header in the body */
    char *author;
    char date[17];
    Attachment *files;
    size_t nfiles;
} Post;

typedef struct {
    Kind kind;
    long long id, page, pages;
    char *name;  /* heading given by the parent, or the search query */
    char *title; /* heading given by the server */
    Item *items; /* list screens */
    size_t count;
    sb_t body; /* reading screens */
    Post *posts;
    size_t nposts;
    long long first_post; /* opening post of a thread */
    size_t sel, top;      /* sel: row of a list, or post of a reading screen */
    size_t lines;         /* of a reading screen, as last drawn, with the frames of the posts */
    int bottom;           /* whether the last line was in view */
    long long loaded_page; /* of the posts held, which lags page while another one loads */
    int unread;           /* the server says there is something new to mark read */
    long long read_position;
    long long loaded; /* tui_now() of the last fetch */
    int stale;        /* something on it was read since it was fetched */
    char **cursors;   /* recent threads: [n] opens page n + 1 */
    size_t ncursors;
    long long total, seen; /* messages of a conversation, and how many when its end was last in view */
    long long file_post; /* the message whose attachments [o] is going through */
    size_t file_next;    /* and the one it opens next */
} Screen;

typedef struct Tui Tui;

struct Tui {
    Api *api;
    Config config;
    char who[256]; /* name given to sign in, while the password is typed */
    int secret;    /* the line being typed is not shown, and is wiped */
    int has_key, quit, help, colour;
    size_t help_top; /* first line of the help in view */
    int drop; /* ignore the rest of the keys already read */
    int rows, cols;
    long long refresh_ms; /* between polls of an open conversation */
    sb_t message, input;
    int poll_failed;    /* the message is the error of the last poll */
    const char *prompt; /* label while a line is being typed, else NULL */
    void (*submit)(Tui *, const char *);
    long long recipient; /* of the conversation being started */
    char *heading;       /* title of the thread or conversation being started */
    Screen stack[STACK_MAX];
    int depth;
};

Screen *tui_current(Tui *t);
void tui_message(Tui *t, const char *text);
void tui_render(Tui *t);
int tui_is_text(const Screen *s);
/* Fetches the current screen again; 0 if it could not. */
int tui_reload(Tui *t);
/* Opens a new screen on the given page; 0 if it could not be loaded (the screen stays, empty). */
int tui_push(Tui *t, Kind kind, long long id, const char *name, long long page);
void tui_pop(Tui *t);
/* Reads a line on the status row and hands it, trimmed, to submit. */
void tui_ask(Tui *t, const char *label, void (*submit)(Tui *, const char *));
/* Like tui_ask for a password: drawn masked, handed as typed and wiped. */
void tui_ask_secret(Tui *t, const char *label, void (*submit)(Tui *, const char *));

/* Loading (tui_load.c). */
int tui_private(Kind kind);
int tui_load(Tui *t, Screen *s);
void tui_content_free(Screen *s);

/* Drawing (tui_draw.c). */
size_t tui_view_height(const Tui *t);
/* Lines of the help that do not fit. */
size_t tui_help_hidden(const Tui *t);
void tui_scroll_to_selected(Tui *t);

/* Opening targets, read marks and refresh (tui_open.c). */
long long tui_now(void); /* milliseconds, monotonic */
void tui_select_post(Tui *t, long long id);
void tui_open_alert(Tui *t, const Item *item);
void tui_open_unread(Tui *t);
/* Opens a conversation where its unread messages start. */
void tui_open_chat(Tui *t, long long id, const char *name);
void tui_mark_read(Tui *t);
/* Refreshes an open conversation when it is due; 1 if the screen needs drawing. */
int tui_tick(Tui *t);

/* Writing actions; each does nothing on a screen where it does not apply. */
void tui_compose(Tui *t); /* reply, new thread or new conversation */
void tui_quote(Tui *t);
void tui_edit(Tui *t);
void tui_delete(Tui *t);

/* Attachments (tui_attach.c). */
/* Starts over from the first attachment once another message is selected. */
void tui_follow_files(Screen *s);
void tui_open_attachment(Tui *t);

/* Signing in (tui_login.c). */
void tui_sign_in(Tui *t);

#endif
