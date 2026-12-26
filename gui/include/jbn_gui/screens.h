#ifndef JBN_GUI_SCREENS_H
#define JBN_GUI_SCREENS_H

struct jbn_app;

void render_home(struct jbn_app *app);
void render_browser(struct jbn_app *app);
void render_modules(struct jbn_app *app);
void render_diagnostics(struct jbn_app *app);
void render_settings(struct jbn_app *app);

int home_max(struct jbn_app *app);
int browser_max(struct jbn_app *app);
int modules_max(struct jbn_app *app);
int settings_max(void);

void handle_settings_action(struct jbn_app *app);

#endif
