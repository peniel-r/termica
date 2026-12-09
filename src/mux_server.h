#ifndef TERMICA_MUX_SERVER_H
#define TERMICA_MUX_SERVER_H

#include "settings.h"
#include "layout.h"
#include "mux_proto.h"

#define MUX_GRID_MAX 512

/* Self-delimiting preorder: leaf 0 + u32 ID; branch 1/2 + u16 ratio
 * in thousandths + first and second subtree. */
bool mux_server_write_tree(MuxBuf *buf, const SplitNode *root);
SplitNode *mux_server_read_tree(MuxReader *reader);

/* Run the named, same-user headless daemon until stopped. */
int mux_server_run(const char *name, const Settings *settings);

#endif
