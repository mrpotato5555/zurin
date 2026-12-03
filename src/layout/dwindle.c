/**
 * @file dwindle.c
 * @brief Dwindle tiling layout algorithm
 *
 * Implements a binary tree-based tiling layout where each new window
 * splits the focused window's space. Similar to bspwm/Hyprland-dwindle.
 */

#include "zurin.h"
#include <stdlib.h>
#include <string.h>

/** Internal node structure for dwindle binary tree */
typedef struct Node {
  struct Node *parent;
  struct Node *children[2];
  Client *client;
  struct wlr_box box;
  int split_horizontal;
  float split_ratio;
  int workspace;
} Node;

/** Create a new empty node */
static Node *node_create(void) {
  Node *n = calloc(1, sizeof(Node));
  if (n) {
    n->split_ratio = 0.5f;
  }
  return n;
}

/** Recursively destroy a node and its children */
static void node_destroy(Node *n) {
  if (!n)
    return;
  node_destroy(n->children[0]);
  node_destroy(n->children[1]);
  free(n);
}

/** Recursively apply layout positions to client nodes */
static void apply_layout(Node *n, int gaps_in, int gaps_out, int is_root) {
  if (!n)
    return;
  if (n->client) {
    struct wlr_box box = n->box;
    if (!n->client->no_gaps) {
      box.x += gaps_in;
      box.y += gaps_in;
      box.width -= gaps_in * 2;
      box.height -= gaps_in * 2;
    }
    if (box.width < 50)
      box.width = 50;
    if (box.height < 50)
      box.height = 50;
    if (!n->client->isfullscreen)
      resize(n->client, box, 1);
    return;
  }
  struct wlr_box b = n->box;
  float ratio = n->split_ratio > 0.0f ? n->split_ratio : 0.5f;
  if (n->split_horizontal) {
    int h1 = (int)(b.height * ratio);
    int h2 = b.height - h1;
    if (n->children[0]) {
      n->children[0]->box = (struct wlr_box){b.x, b.y, b.width, h1};
      apply_layout(n->children[0], gaps_in, gaps_out, 0);
    }
    if (n->children[1]) {
      n->children[1]->box = (struct wlr_box){b.x, b.y + h1, b.width, h2};
      apply_layout(n->children[1], gaps_in, gaps_out, 0);
    }
  } else {
    int w1 = (int)(b.width * ratio);
    int w2 = b.width - w1;
    if (n->children[0]) {
      n->children[0]->box = (struct wlr_box){b.x, b.y, w1, b.height};
      apply_layout(n->children[0], gaps_in, gaps_out, 0);
    }
    if (n->children[1]) {
      n->children[1]->box = (struct wlr_box){b.x + w1, b.y, w2, b.height};
      apply_layout(n->children[1], gaps_in, gaps_out, 0);
    }
  }
}

/** Find best node to split based on cursor position */
static Node *find_best_split_node(Node *n, double cx, double cy) {
  if (!n)
    return NULL;
  if (n->client) {
    if (cx >= n->box.x && cx < n->box.x + n->box.width && cy >= n->box.y &&
        cy < n->box.y + n->box.height) {
      return n;
    }
    return NULL;
  }
  Node *found = find_best_split_node(n->children[0], cx, cy);
  if (found)
    return found;
  return find_best_split_node(n->children[1], cx, cy);
}

/** Get workspace index from client's tags */
static int get_workspace(Client *c) {
  if (!c || !c->mon)
    return 0;
  unsigned int tags = c->tags;
  for (int i = 0; i < 10; i++) {
    if (tags & (1 << i))
      return i;
  }
  return 0;
}

/** Initialize dwindle layout system */
void dwindle_init(void) {
  /* Roots are zero-initialized in Monitor struct via ecalloc */;
}

/** Clean up all dwindle trees */
void dwindle_cleanup(void) {
  Monitor *m;
  wl_list_for_each(m, &mons, link) {
    Node **roots = (Node **)m->dwindle_roots;
    for (int i = 0; i < 10; i++) {
      node_destroy(roots[i]);
      roots[i] = NULL;
    }
  }
}

/** Add a window to the dwindle tree for its workspace */
void dwindle_add_window(Client *c) {
  if (!c || !c->mon)
    return;
  if (c->dwindle_node)
    return;
  int ws = get_workspace(c);
  if (ws < 0 || ws >= 10)
    ws = 0;
  Node *new_node = node_create();
  if (!new_node) {
    /* OOM: leave the client untiled rather than dereferencing NULL. */
    fprintf(stderr, "Zurin: dwindle: out of memory, window left untiled\n");
    return;
  }
  new_node->client = c;
  new_node->workspace = ws;
  Node **roots = (Node **)c->mon->dwindle_roots;
  Node *root = roots[ws];
  if (!root) {
    struct wlr_box area = c->mon->w;
    int gap = cfg.appearance.gaps_out;
    new_node->box =
        (struct wlr_box){area.x + gap, area.y + gap, area.width - gap * 2,
                         area.height - gap * 2};
    roots[ws] = new_node;
    c->dwindle_node = new_node;
    return;
  }
  double cx = cursor ? cursor->x : c->mon->w.x + c->mon->w.width / 2;
  double cy = cursor ? cursor->y : c->mon->w.y + c->mon->w.height / 2;
  Node *split_target = find_best_split_node(root, cx, cy);
  if (!split_target) {
    Node *n = root;
    while (n && !n->client) {
      n = n->children[0] ? n->children[0] : n->children[1];
    }
    split_target = n;
  }
  if (!split_target) {
    Node *parent = node_create();
    if (!parent) {
      free(new_node);
      return;
    }
    parent->children[0] = root;
    parent->children[1] = new_node;
    parent->box = root->box;
    parent->split_horizontal = parent->box.width > parent->box.height ? 0 : 1;
    root->parent = parent;
    new_node->parent = parent;
    roots[ws] = parent;
    c->dwindle_node = new_node;
    return;
  }
  Node *parent = node_create();
  if (!parent) {
    free(new_node);
    return;
  }
  parent->workspace = ws;
  parent->box = split_target->box;
  parent->split_horizontal = parent->box.width > parent->box.height ? 0 : 1;
  int node_cx = split_target->box.x + split_target->box.width / 2;
  int node_cy = split_target->box.y + split_target->box.height / 2;
  if (parent->split_horizontal) {
    if (cy < node_cy) {
      parent->children[0] = new_node;
      parent->children[1] = split_target;
    } else {
      parent->children[0] = split_target;
      parent->children[1] = new_node;
    }
  } else {
    if (cx < node_cx) {
      parent->children[0] = new_node;
      parent->children[1] = split_target;
    } else {
      parent->children[0] = split_target;
      parent->children[1] = new_node;
    }
  }
  if (split_target->parent) {
    if (split_target->parent->children[0] == split_target)
      split_target->parent->children[0] = parent;
    else
      split_target->parent->children[1] = parent;
    parent->parent = split_target->parent;
  } else {
    roots[ws] = parent;
  }
  split_target->parent = parent;
  new_node->parent = parent;
  c->dwindle_node = new_node;
}

/** Remove a window from the dwindle tree */
void dwindle_remove_window(Client *c) {
  if (!c)
    return;
  Node *node = c->dwindle_node;
  if (!node)
    return;
  int ws = node->workspace;
  if (ws < 0 || ws >= 10)
    ws = 0;
  Node **roots = (Node **)c->mon->dwindle_roots;
  Node *parent = node->parent;
  if (!parent) {
    roots[ws] = NULL;
    free(node);
    c->dwindle_node = NULL;
    return;
  }
  Node *sibling =
      (parent->children[0] == node) ? parent->children[1] : parent->children[0];
  if (parent->parent) {
    if (parent->parent->children[0] == parent)
      parent->parent->children[0] = sibling;
    else
      parent->parent->children[1] = sibling;
    sibling->parent = parent->parent;
  } else {
    roots[ws] = sibling;
    sibling->parent = NULL;
  }
  sibling->box = parent->box;
  free(node);
  free(parent);
  c->dwindle_node = NULL;
}

/** Recalculate layout for all windows on a monitor */
void dwindle_recalculate(Monitor *m) {
  if (!m)
    return;
  int ws = 0;
  unsigned int tags = m->tagset[m->seltags];
  for (int i = 0; i < 10; i++) {
    if (tags & (1 << i)) {
      ws = i;
      break;
    }
  }
  Node **roots = (Node **)m->dwindle_roots;
  Node *root = roots[ws];
  if (!root)
    return;
  struct wlr_box area = m->w;
  int gap = cfg.appearance.gaps_out;
  root->box = (struct wlr_box){area.x + gap, area.y + gap, area.width - gap * 2,
                               area.height - gap * 2};
  apply_layout(root, cfg.appearance.gaps_in, cfg.appearance.gaps_out, 1);
}

/** Resize a window by adjusting parent split ratio (interactive resize) */
void dwindle_resize_window(Client *c, int dx, int dy) {
  if (!c || !c->mon)
    return;
  Node *node = c->dwindle_node;
  if (!node || !node->parent)
    return;
  Node *parent = node->parent;
  float delta_ratio;
  if (parent->split_horizontal) {
    delta_ratio = (float)dy / (float)parent->box.height;
  } else {
    delta_ratio = (float)dx / (float)parent->box.width;
  }
  parent->split_ratio += delta_ratio;
  if (parent->split_ratio < 0.1f)
    parent->split_ratio = 0.1f;
  if (parent->split_ratio > 0.9f)
    parent->split_ratio = 0.9f;
  dwindle_recalculate(c->mon);
}

/**
 * Resize the focused tiled window from its own perspective.
 *
 * dwindle_resize_window() moves the divider in the direction the cursor
 * moves, so the second child grows when the delta is negative. Keyboard
 * resize always wants "positive delta grows the focused window", hence the
 * sign flip for the second child and the axis selection by split direction.
 */
void dwindle_resize_client(Client *c, int dx, int dy) {
  if (!c)
    return;
  Node *node = c->dwindle_node;
  if (!node || !node->parent)
    return;
  Node *parent = node->parent;
  int sign = (parent->children[1] == node) ? -1 : 1;
  if (parent->split_horizontal)
    dwindle_resize_window(c, 0, dy * sign);
  else
    dwindle_resize_window(c, dx * sign, 0);
}

/**
 * Exchange two clients inside the dwindle tree.
 *
 * Only the client pointers move: the tree topology and split ratios stay
 * untouched, so each window simply takes the other's box on the next
 * arrange. Callers must re-arrange afterwards.
 */
void dwindle_swap_clients(Client *a, Client *b) {
  if (!a || !b || a == b)
    return;
  Node *na = a->dwindle_node;
  Node *nb = b->dwindle_node;
  if (!na || !nb || na == nb)
    return;
  na->client = b;
  b->dwindle_node = na;
  nb->client = a;
  a->dwindle_node = nb;
}

/* ========================================================================== */
/*                         LAYOUT INTERFACE                                   */
/* ========================================================================== */

/** Dwindle layout entry point */
void dwindle(Monitor *m) { dwindle_recalculate(m); }

/** Free all dwindle trees owned by a monitor */
void dwindle_free_monitor(Monitor *m) {
  if (!m)
    return;
  Node **roots = (Node **)m->dwindle_roots;
  for (int i = 0; i < 10; i++) {
    node_destroy(roots[i]);
    roots[i] = NULL;
  }
}
