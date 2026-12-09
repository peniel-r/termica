#ifndef TERMICA_MUX_VIEW_H
#define TERMICA_MUX_VIEW_H

#include "mux_client.h"

/* Apply one topology or terminal event on the main thread. A false
 * result means the caller must disconnect rather than continue replay. */
bool mux_view_apply(Layout *layout, MuxClient *client, const MuxEvent *event);

#endif
