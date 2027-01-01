/* Signing in from the interface: a name and a password typed on the prompt line. */
#include <stdlib.h>
#include <string.h>

#include "login.h"
#include "tui_screen.h"

/* The same screen, now as a member; the ones under it are fetched again when they are back in view. */
static void enter_as_member(Tui *t, const char *user)
{
    api_free(t->api);
    t->api = api_new(&t->config);
    api_set_hint(t->api, SIGN_IN_HINT);
    t->has_key = 1;
    for (int i = 0; i < t->depth; i++)
        t->stack[i].stale = 1;
    if (t->depth > 1)
        tui_load(t, &t->stack[0]); /* the banner counts what is unread from the forum list */
    tui_current(t)->stale = 0;
    if (!tui_reload(t))
        return;
    sb_t welcome = {0};
    sb_appendf(&welcome, "Sesión iniciada como %s", user);
    tui_message(t, welcome.data);
    sb_free(&welcome);
}

static void password_typed(Tui *t, const char *password)
{
    if (!*password)
        return;
    tui_message(t, "Entrando...");
    tui_render(t);
    char *user = NULL;
    sb_t error = {0};
    if (login_password(&t->config, t->who, password, &user, &error) == 0)
        enter_as_member(t, user);
    else
        tui_message(t, error.data);
    free(user);
    sb_free(&error);
}

static void name_typed(Tui *t, const char *name)
{
    if (!*name)
        return;
    if (strlen(name) >= sizeof t->who) {
        tui_message(t, "Ese usuario o correo es demasiado largo");
        return;
    }
    strcpy(t->who, name);
    tui_ask_secret(t, "Contraseña: ", password_typed);
}

void tui_sign_in(Tui *t)
{
    tui_ask(t, "Usuario o correo: ", name_typed);
}
