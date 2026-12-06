/* GTK - The GIMP Toolkit
 *
 * Active-tab indicator that slides from one tab to the next (GtkNotebook, GtkStackSwitcher).
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#pragma once

#include <gtk/gtk.h>

#include "gtkcssnodeprivate.h"

G_BEGIN_DECLS

typedef struct _GtkSlidingIndicator GtkSlidingIndicator;

/* The indicator is a style node ("indicator") of the host, drawn by the host's snapshot after its children; it
 * has no widget, so it takes no part in the host's layout. Its place is the content box of the selected tab, as
 * wide as the tab's content, at the tab's bottom edge, as thick as the node's min-height. */
struct _GtkSlidingIndicator
{
  GtkWidget *host;
  GtkCssNode *node;
  GtkWidget *target;
  gboolean enabled;
  gboolean has_drawn;
  graphene_rect_t drawn;
  graphene_rect_t from;
  gint64 start_time;
  gboolean animating;
  guint tick_id;
};

void gtk_sliding_indicator_init     (GtkSlidingIndicator *self,
                                     GtkWidget           *host,
                                     GtkCssNode          *parent_node);
void gtk_sliding_indicator_finish   (GtkSlidingIndicator *self);
void gtk_sliding_indicator_set_enabled (GtkSlidingIndicator *self,
                                        gboolean             enabled);
void gtk_sliding_indicator_select   (GtkSlidingIndicator *self,
                                     GtkWidget           *tab,
                                     gboolean             animate);
void gtk_sliding_indicator_snapshot (GtkSlidingIndicator *self,
                                     GtkSnapshot         *snapshot);

G_END_DECLS
