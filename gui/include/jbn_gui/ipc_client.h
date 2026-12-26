#ifndef JBN_GUI_IPC_CLIENT_H
#define JBN_GUI_IPC_CLIENT_H

#include <jansson.h>

struct jbn_app;

int  gui_connect_daemon(struct jbn_app *app);
void gui_disconnect_daemon(struct jbn_app *app);

json_t *gui_ipc_request(struct jbn_app *app, const char *cmd,
                        const char *extra);

void gui_parse_status(struct jbn_app *app, json_t *r);
void gui_parse_nat_info(struct jbn_app *app, json_t *r);
void gui_parse_peers(struct jbn_app *app, json_t *r);
void gui_parse_relay_status(struct jbn_app *app, json_t *r);
void gui_parse_rooms(struct jbn_app *app, json_t *r);
void gui_parse_player_count(struct jbn_app *app, json_t *r,
                            const char *title_id);

void gui_fetch_status(struct jbn_app *app);
void gui_fetch_nat_info(struct jbn_app *app);
void gui_fetch_peers(struct jbn_app *app);
void gui_fetch_relay(struct jbn_app *app);
void gui_fetch_diag(struct jbn_app *app);
void gui_fetch_rooms(struct jbn_app *app, const char *game);
void gui_fetch_player_count(struct jbn_app *app, const char *game);

void gui_action_create_room(struct jbn_app *app, const char *game,
                            int max_players);
void gui_action_join_room(struct jbn_app *app, const void *room);
void gui_action_leave_room(struct jbn_app *app);

void gui_load_config(struct jbn_app *app);
void gui_save_config(struct jbn_app *app);
void gui_load_logs(struct jbn_app *app);
void gui_scan_modules(struct jbn_app *app);
void gui_refresh_data(struct jbn_app *app);

#endif
