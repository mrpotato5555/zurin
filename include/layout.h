/*
 * Zurin - Layout Interface
 * Defines the layout system for window tiling
 */

#ifndef LAYOUT_H
#define LAYOUT_H

#include "zurin.h"

/*
 * Dwindle Node - Binary tree structure for window placement
 * Each node is either a container (has children) or a leaf (has window)
 */
typedef struct DwindleNode {
  struct DwindleNode *parent;
  struct DwindleNode *children[2]; /* Left/Top and Right/Bottom children */

  Client *client; /* Window (NULL if container node) */
  int workspace_id;

  struct wlr_box box; /* Position and size */
  float split_ratio;  /* Split ratio between children (0.1-1.9) */
  int split_top;      /* 1 = split top/bottom, 0 = split left/right */
  int is_node;        /* 1 if container, 0 if leaf */
  int valid;          /* Node validity flag */
} DwindleNode;

/*
 * Layout configuration from config.toml
 */
typedef struct {
  int gaps_in;                  /* Inner gaps (between windows) */
  int gaps_out;                 /* Outer gaps (screen edges) */
  float default_split_ratio;    /* Default split ratio for new windows */
  float split_width_multiplier; /* Multiplier for smart split detection */
  int smart_split;              /* Auto-detect split direction */
  int preserve_split;           /* Keep split direction on resize */
} LayoutConfig;

extern LayoutConfig layout_cfg;

/* Dwindle layout functions */
void dwindle_init(void);
void dwindle_cleanup(void);
void dwindle_add_window(Client *c);
void dwindle_remove_window(Client *c);
void dwindle_recalculate(Monitor *m);
void dwindle_resize_window(Client *c, int dx, int dy);
DwindleNode *dwindle_get_node(Client *c);

/* Layout manager */
void layout_arrange(Monitor *m);
void layout_set_floating(Client *c, int floating);
void layout_toggle_floating(Client *c);

#endif
