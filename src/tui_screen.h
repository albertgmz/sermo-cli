/* State shared by the screens (tui.c) and the writing actions (tui_write.c). */
#ifndef TUI_SCREEN_H
#define TUI_SCREEN_H

#include "api.h"
#include "tui.h"

#define STACK_MAX 16
#define NEED_KEY "Se necesita una clave API. Ejecuta: fcuba login"

typedef enum { SCR_NONE, SCR_FORUMS, SCR_THREADS, SCR_THREAD, SCR_SEARCH, SCR_ALERTS, SCR_CHATS, SCR_CHAT } Kind;

typedef struct {
    char *label;
    char *name; /* heading of the screen it opens */
    long long id;
    Kind opens;
} Item;

/* One post or message of a reading screen. */
typedef struct {
    long long id, position;
    size_t offset; /* of its header in the body */
    char *author;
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
} Screen;

typedef struct Tui Tui;

struct Tui {
    Api *api;
    int has_key, quit, help;
    int drop; /* ignore the rest of the keys already read */
    int rows, cols;
    sb_t message, input;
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
/* Fetches the current screen again; 0 if it could not. */
int tui_reload(Tui *t);
void tui_pop(Tui *t);
/* Reads a line on the status row and hands it, trimmed, to submit. */
void tui_ask(Tui *t, const char *label, void (*submit)(Tui *, const char *));

/* Writing actions; each does nothing on a screen where it does not apply. */
void tui_compose(Tui *t); /* reply, new thread or new conversation */
void tui_quote(Tui *t);
void tui_edit(Tui *t);
void tui_delete(Tui *t);

#endif
