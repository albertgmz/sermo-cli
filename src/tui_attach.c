/* The [o] key: opens the attachments of the selected message, one per press. */
#include <stdlib.h>

#include "tui_screen.h"

void tui_follow_files(Screen *s)
{
    if (s->sel < s->nposts && s->posts[s->sel].id != s->file_post) {
        s->file_post = s->posts[s->sel].id;
        s->file_next = 0;
    }
}

static void report(Tui *t, AttachResult result, const char *path, const char *name, size_t at, size_t count)
{
    sb_t line = {0};
    if (result == ATTACH_SAVED)
        sb_appendf(&line, "Guardado en %s", path);
    else if (result == ATTACH_NOT_OPENED)
        sb_appendf(&line, "No se pudo abrir; guardado en %s", path);
    else if (count > 1)
        sb_appendf(&line, "Abierto %zu de %zu: %s. Pulsa o para el siguiente", at + 1, count, name);
    else
        sb_appendf(&line, "Abierto: %s", name);
    tui_message(t, line.data);
    sb_free(&line);
}

static void open_file(Tui *t, const Attachment *f, size_t at, size_t count)
{
    sb_t line = {0};
    sb_append(&line, "Descargando ");
    attach_label(f, &line);
    sb_append(&line, "...");
    tui_message(t, line.data);
    sb_free(&line);
    tui_render(t);
    char *path = NULL;
    sb_t error = {0};
    AttachResult result = attach_open(t->api, f, getenv("HOME"), &path, &error);
    if (result == ATTACH_FAILED)
        tui_message(t, error.data);
    else
        report(t, result, path, f->name, at, count);
    free(path);
    sb_free(&error);
}

void tui_open_attachment(Tui *t)
{
    Screen *s = tui_current(t);
    if (!tui_is_text(s) || s->sel >= s->nposts)
        return;
    const Post *post = &s->posts[s->sel];
    if (!post->nfiles) {
        tui_message(t, "Este mensaje no tiene adjuntos");
        return;
    }
    tui_follow_files(s); /* the keys may have moved on since the last drawing */
    size_t at = s->file_next % post->nfiles;
    s->file_next = at + 1;
    open_file(t, &post->files[at], at, post->nfiles);
}
