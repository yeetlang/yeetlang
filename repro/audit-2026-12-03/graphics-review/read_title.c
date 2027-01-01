#include <xcb/xcb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static xcb_atom_t atom(xcb_connection_t* c, const char* n) { xcb_intern_atom_reply_t* r = xcb_intern_atom_reply(c, xcb_intern_atom(c, 0, strlen(n), n), 0); xcb_atom_t a = r ? r->atom : 0; free(r); return a; }
int main() { xcb_connection_t* c = xcb_connect(0, 0); xcb_screen_t* s = xcb_setup_roots_iterator(xcb_get_setup(c)).data;
  xcb_query_tree_reply_t* t = xcb_query_tree_reply(c, xcb_query_tree(c, s->root), 0); xcb_window_t* ch = xcb_query_tree_children(t);
  for (int i = 0; i < xcb_query_tree_children_length(t); i++) { const char* names[] = {"WM_NAME", "_NET_WM_NAME"};
    for (int k = 0; k < 2; k++) { xcb_get_property_reply_t* p = xcb_get_property_reply(c, xcb_get_property(c, 0, ch[i], atom(c, names[k]), XCB_ATOM_ANY, 0, 64), 0);
      if (p && xcb_get_property_value_length(p)) { xcb_get_atom_name_reply_t* an = xcb_get_atom_name_reply(c, xcb_get_atom_name(c, p->type), 0);
        printf("%s (%.*s): ", names[k], xcb_get_atom_name_name_length(an), xcb_get_atom_name_name(an)); unsigned char* v = xcb_get_property_value(p); for (int j = 0; j < xcb_get_property_value_length(p); j++) printf("%02X ", v[j]); printf("\n"); } } } }
