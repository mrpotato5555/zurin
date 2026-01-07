/*
 * Zurin - Dwindle Layout Implementation
 * A simple, working binary tree tiling layout
 *
 * Windows are arranged in a binary tree where each split alternates
 * between horizontal and vertical based on the aspect ratio of the
 * available space (smart split).
 */

#include "config.h"
#include "layout.h"
#include "zurin.h"
#include <stdlib.h>
#include <string.h>

/* External references */
extern struct wlr_cursor *cursor;
extern struct wl_list clients;

/* Simple node structure for dwindle tree */
typedef struct Node {
  struct Node *parent;
  struct Node *children[2]; /* [0] = first, [1] = second */

  Client *client;       /* NULL if internal node */
  struct wlr_box box;   /* Position and size */
  int split_horizontal; /* 1 = split top/bottom, 0 = split left/right */
  float split_ratio;    /* 0.0-1.0, how much goes to child[0] (default 0.5) */
  int workspace;
} Node;

/* Root nodes for each workspace (max 10 workspaces) */
static Node *workspace_roots[10] = {0};

/*
 * Create a new node
 */
static Node *node_create(void) {
  Node *n = calloc(1, sizeof(Node));
  if (n) {
    n->split_ratio = 0.5f; /* Default to 50/50 split */
  }
  return n;
}

/*
 * Destroy a node and its children
 */
static void node_destroy(Node *n) {
  if (!n)
    return;
  node_destroy(n->children[0]);
  node_destroy(n->children[1]);
  free(n);
}

/*
 * Find the leaf node containing a client
 */
static Node *find_node(Node *root, Client *c) {
  if (!root)
    return NULL;
  if (root->client == c)
    return root;

  Node *found = find_node(root->children[0], c);
  if (found)
    return found;
  return find_node(root->children[1], c);
}

/*
 * Apply geometry to all leaf nodes, including gaps
 */
static void apply_layout(Node *n, int gaps_in, int gaps_out, int is_root) {
  if (!n)
    return;

  if (n->client) {
    /* Leaf node - apply to client with gaps */
    struct wlr_box box = n->box;

    /* Apply inner gaps (between windows) */
    box.x += gaps_in;
    box.y += gaps_in;
    box.width -= gaps_in * 2;
    box.height -= gaps_in * 2;

    /* Minimum size */
    if (box.width < 50)
      box.width = 50;
    if (box.height < 50)
      box.height = 50;

    resize(n->client, box, 1);
    return;
  }

  /* Internal node - calculate child boxes and recurse */
  struct wlr_box b = n->box;
  float ratio = n->split_ratio > 0.0f ? n->split_ratio : 0.5f;

  if (n->split_horizontal) {
    /* Split top/bottom */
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
    /* Split left/right */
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

/*
 * Find the best leaf node to split based on cursor position
 */
static Node *find_best_split_node(Node *n, double cx, double cy) {
  if (!n)
    return NULL;

  /* If this is a leaf, check if cursor is inside */
  if (n->client) {
    if (cx >= n->box.x && cx < n->box.x + n->box.width && cy >= n->box.y &&
        cy < n->box.y + n->box.height) {
      return n;
    }
    return NULL;
  }

  /* Internal node - recurse to children */
  Node *found = find_best_split_node(n->children[0], cx, cy);
  if (found)
    return found;
  return find_best_split_node(n->children[1], cx, cy);
}

/*
 * Get workspace ID from client
 */
static int get_workspace(Client *c) {
  if (!c || !c->mon)
    return 0;
  /* Use first set tag as workspace ID */
  unsigned int tags = c->tags;
  for (int i = 0; i < 10; i++) {
    if (tags & (1 << i))
      return i;
  }
  return 0;
}

/*
 * PUBLIC API
 */

void dwindle_init(void) {
  for (int i = 0; i < 10; i++) {
    workspace_roots[i] = NULL;
  }
}

void dwindle_cleanup(void) {
  for (int i = 0; i < 10; i++) {
    node_destroy(workspace_roots[i]);
    workspace_roots[i] = NULL;
  }
}

void dwindle_add_window(Client *c) {
  if (!c || !c->mon)
    return;

  int ws = get_workspace(c);
  if (ws < 0 || ws >= 10)
    ws = 0;

  Node *new_node = node_create();
  new_node->client = c;
  new_node->workspace = ws;

  Node *root = workspace_roots[ws];

  if (!root) {
    /* First window on workspace - it becomes the root */
    struct wlr_box area = c->mon->w;
    int gap = cfg.appearance.gaps_out;
    new_node->box =
        (struct wlr_box){area.x + gap, area.y + gap, area.width - gap * 2,
                         area.height - gap * 2};
    workspace_roots[ws] = new_node;
    return;
  }

  /* Find best node to split based on cursor position */
  double cx = cursor ? cursor->x : c->mon->w.x + c->mon->w.width / 2;
  double cy = cursor ? cursor->y : c->mon->w.y + c->mon->w.height / 2;

  Node *split_target = find_best_split_node(root, cx, cy);
  if (!split_target) {
    /* Cursor not over any window, find any leaf */
    Node *n = root;
    while (n && !n->client) {
      n = n->children[0] ? n->children[0] : n->children[1];
    }
    split_target = n;
  }

  if (!split_target) {
    /* Fallback: add as new root's child */
    Node *parent = node_create();
    parent->children[0] = root;
    parent->children[1] = new_node;
    parent->box = root->box;
    parent->split_horizontal = parent->box.width > parent->box.height ? 0 : 1;
    root->parent = parent;
    new_node->parent = parent;
    workspace_roots[ws] = parent;
    return;
  }

  /* Create new parent node to replace split_target */
  Node *parent = node_create();
  parent->workspace = ws;
  parent->box = split_target->box;

  /* Smart split: horizontal if wider, vertical if taller */
  parent->split_horizontal = parent->box.width > parent->box.height ? 0 : 1;

  /* Determine order based on cursor position */
  int node_cx = split_target->box.x + split_target->box.width / 2;
  int node_cy = split_target->box.y + split_target->box.height / 2;

  if (parent->split_horizontal) {
    /* Horizontal split - cursor above/below center */
    if (cy < node_cy) {
      parent->children[0] = new_node;
      parent->children[1] = split_target;
    } else {
      parent->children[0] = split_target;
      parent->children[1] = new_node;
    }
  } else {
    /* Vertical split - cursor left/right of center */
    if (cx < node_cx) {
      parent->children[0] = new_node;
      parent->children[1] = split_target;
    } else {
      parent->children[0] = split_target;
      parent->children[1] = new_node;
    }
  }

  /* Update parent pointers */
  if (split_target->parent) {
    if (split_target->parent->children[0] == split_target)
      split_target->parent->children[0] = parent;
    else
      split_target->parent->children[1] = parent;
    parent->parent = split_target->parent;
  } else {
    workspace_roots[ws] = parent;
  }

  split_target->parent = parent;
  new_node->parent = parent;
}

void dwindle_remove_window(Client *c) {
  if (!c)
    return;

  int ws = get_workspace(c);
  if (ws < 0 || ws >= 10)
    ws = 0;

  Node *root = workspace_roots[ws];
  Node *node = find_node(root, c);
  if (!node)
    return;

  Node *parent = node->parent;

  if (!parent) {
    /* This was the only window */
    workspace_roots[ws] = NULL;
    free(node);
    return;
  }

  /* Get sibling */
  Node *sibling =
      (parent->children[0] == node) ? parent->children[1] : parent->children[0];

  /* Replace parent with sibling */
  if (parent->parent) {
    if (parent->parent->children[0] == parent)
      parent->parent->children[0] = sibling;
    else
      parent->parent->children[1] = sibling;
    sibling->parent = parent->parent;
  } else {
    workspace_roots[ws] = sibling;
    sibling->parent = NULL;
  }

  /* Sibling inherits parent's box */
  sibling->box = parent->box;

  free(node);
  free(parent);
}

void dwindle_recalculate(Monitor *m) {
  if (!m)
    return;

  /* Get current workspace */
  int ws = 0;
  unsigned int tags = m->tagset[m->seltags];
  for (int i = 0; i < 10; i++) {
    if (tags & (1 << i)) {
      ws = i;
      break;
    }
  }

  Node *root = workspace_roots[ws];
  if (!root)
    return;

  /* Update root box to monitor work area with gaps */
  struct wlr_box area = m->w;
  int gap = cfg.appearance.gaps_out;
  root->box = (struct wlr_box){area.x + gap, area.y + gap, area.width - gap * 2,
                               area.height - gap * 2};

  /* Apply layout recursively */
  apply_layout(root, cfg.appearance.gaps_in, cfg.appearance.gaps_out, 1);
}

DwindleNode *dwindle_get_node(Client *c) {
  if (!c)
    return NULL;
  int ws = get_workspace(c);
  if (ws < 0 || ws >= 10)
    return NULL;
  return (DwindleNode *)find_node(workspace_roots[ws], c);
}

void dwindle_resize_window(Client *c, int dx, int dy) {
  if (!c || !c->mon)
    return;

  int ws = c->tags ? __builtin_ctz(c->tags) : 0;
  if (ws >= 10)
    ws = 0;

  Node *node = find_node(workspace_roots[ws], c);
  if (!node || !node->parent)
    return;

  Node *parent = node->parent;
  float delta_ratio;

  /* Calculate delta based on split direction
   * Moving right/down = increase ratio (child[0] gets bigger)
   * Moving left/up = decrease ratio (child[1] gets bigger)
   */
  if (parent->split_horizontal) {
    /* Vertical split - use dy */
    delta_ratio = (float)dy / (float)parent->box.height;
  } else {
    /* Horizontal split - use dx */
    delta_ratio = (float)dx / (float)parent->box.width;
  }

  /* Always apply delta in same direction - cursor movement directly maps to
   * ratio */
  parent->split_ratio += delta_ratio;

  /* Clamp ratio to valid range */
  if (parent->split_ratio < 0.1f)
    parent->split_ratio = 0.1f;
  if (parent->split_ratio > 0.9f)
    parent->split_ratio = 0.9f;

  /* Recalculate layout with new ratio */
  dwindle_recalculate(c->mon);
}

/* Unused functions from layout.h interface */
void layout_arrange(Monitor *m) { dwindle_recalculate(m); }
void layout_set_floating(Client *c, int floating) {
  (void)c;
  (void)floating;
}
void layout_toggle_floating(Client *c) { (void)c; }

/* Global layout config - not used in new implementation */
LayoutConfig layout_cfg = {
    .gaps_in = 5,
    .gaps_out = 10,
    .default_split_ratio = 1.0f,
    .split_width_multiplier = 1.0f,
    .smart_split = 1,
    .preserve_split = 0,
};
