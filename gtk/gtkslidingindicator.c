/* GTK - The GIMP Toolkit
 *
 * Active-tab indicator that slides from one tab to the next (GtkNotebook, GtkStackSwitcher).
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include "config.h"

#include "gtkslidingindicator.h"

#include "gtkcssboxesprivate.h"
#include "gtkcssnumbervalueprivate.h"
#include "gtkcssstyleprivate.h"
#include "gtkrenderbackgroundprivate.h"
#include "gtkrenderborderprivate.h"
#include "gtksettingsprivate.h"
#include "gtkwidgetprivate.h"

#include <math.h>

/* The slide runs on Material 3's default spatial spring (damping ratio 0.9, stiffness 700, unit mass), the one
 * the libadwaita view switcher's indicator uses: x(t) = 1 - e^(-zeta w0 t) (cos wd t + zeta w0 / wd sin wd t). */
#define DAMPING_RATIO 0.9
#define STIFFNESS 700.0
#define SETTLED 0.002   /* the envelope under which the remaining distance is less than this fraction */

static double
spring_value (double t)
{
  double w0 = sqrt (STIFFNESS);
  double wd = w0 * sqrt (1.0 - DAMPING_RATIO * DAMPING_RATIO);
  double decay = DAMPING_RATIO * w0;

  return 1.0 - exp (-decay * t) * (cos (wd * t) + decay / wd * sin (wd * t));
}

static double
spring_duration (void)
{
  double w0 = sqrt (STIFFNESS);
  double wd = w0 * sqrt (1.0 - DAMPING_RATIO * DAMPING_RATIO);
  double decay = DAMPING_RATIO * w0;
  double envelope = sqrt (1.0 + (decay / wd) * (decay / wd));

  return -log (SETTLED / envelope) / decay;
}

/* The place the indicator rests at, in the host's coordinates. FALSE when there is nothing to show. */
static gboolean
rest_rect (GtkSlidingIndicator *self,
           graphene_rect_t     *rect)
{
  GtkCssStyle *style = gtk_css_node_get_style (self->node);
  GtkCssBoxes boxes;
  graphene_rect_t bounds;
  graphene_point_t origin;
  const graphene_rect_t *content;
  double thickness;

  if (self->target == NULL ||
      !gtk_widget_get_child_visible (self->target) ||
      !gtk_widget_get_mapped (self->target) ||
      !gtk_widget_compute_bounds (self->target, self->host, &bounds))
    return FALSE;

  gtk_css_boxes_init (&boxes, self->target);
  content = gtk_css_boxes_get_content_rect (&boxes);
  if (!gtk_widget_compute_point (self->target, self->host,
                                 &GRAPHENE_POINT_INIT (content->origin.x, 0), &origin))
    return FALSE;

  thickness = gtk_css_number_value_get (style->size->min_height, 100);
  if (thickness <= 0 || content->size.width <= 0)
    return FALSE;

  graphene_rect_init (rect, origin.x, bounds.origin.y + bounds.size.height - thickness,
                      content->size.width, thickness);
  return TRUE;
}

static gboolean
tick_cb (GtkWidget     *widget,
         GdkFrameClock *clock,
         gpointer       data)
{
  GtkSlidingIndicator *self = data;
  double elapsed = (gdk_frame_clock_get_frame_time (clock) - self->start_time) / (double) G_USEC_PER_SEC;

  gtk_widget_queue_draw (widget);

  if (elapsed >= spring_duration ())
    {
      self->animating = FALSE;
      self->tick_id = 0;
      return G_SOURCE_REMOVE;
    }

  return G_SOURCE_CONTINUE;
}

static void
stop (GtkSlidingIndicator *self)
{
  if (self->tick_id != 0)
    gtk_widget_remove_tick_callback (self->host, self->tick_id);
  self->tick_id = 0;
  self->animating = FALSE;
}

void
gtk_sliding_indicator_init (GtkSlidingIndicator *self,
                            GtkWidget           *host,
                            GtkCssNode          *parent_node)
{
  memset (self, 0, sizeof (GtkSlidingIndicator));
  self->host = host;
  self->node = gtk_css_node_new ();
  gtk_css_node_set_name (self->node, g_quark_from_static_string ("indicator"));
  gtk_css_node_set_parent (self->node, parent_node);
  gtk_css_node_set_state (self->node, gtk_css_node_get_state (parent_node));
  g_object_unref (self->node);   /* the parent node owns it */
}

void
gtk_sliding_indicator_finish (GtkSlidingIndicator *self)
{
  stop (self);
  g_clear_weak_pointer (&self->target);
}

/* The host's class tells the theme that the indicator is there: it then leaves the tabs' own marks out. */
void
gtk_sliding_indicator_set_enabled (GtkSlidingIndicator *self,
                                   gboolean             enabled)
{
  if (self->enabled == enabled)
    return;

  self->enabled = enabled;
  if (enabled)
    gtk_widget_add_css_class (self->host, "sliding-indicator");
  else
    {
      stop (self);
      self->has_drawn = FALSE;
      gtk_widget_remove_css_class (self->host, "sliding-indicator");
    }
}

void
gtk_sliding_indicator_select (GtkSlidingIndicator *self,
                              GtkWidget           *tab,
                              gboolean             animate)
{
  if (self->target == tab)
    return;

  g_clear_weak_pointer (&self->target);
  g_set_weak_pointer (&self->target, tab);

  stop (self);

  if (animate && self->enabled && self->has_drawn &&
      gtk_widget_get_mapped (self->host) &&
      gtk_settings_get_enable_animations (gtk_widget_get_settings (self->host)))
    {
      GdkFrameClock *clock = gtk_widget_get_frame_clock (self->host);

      if (clock != NULL)
        {
          self->from = self->drawn;
          self->start_time = gdk_frame_clock_get_frame_time (clock);
          self->animating = TRUE;
          self->tick_id = gtk_widget_add_tick_callback (self->host, tick_cb, self, NULL);
        }
    }

  gtk_widget_queue_draw (self->host);
}

void
gtk_sliding_indicator_snapshot (GtkSlidingIndicator *self,
                                GtkSnapshot         *snapshot)
{
  GtkCssBoxes boxes;
  graphene_rect_t rect;

  if (!self->enabled || !rest_rect (self, &rect))
    {
      self->has_drawn = FALSE;
      return;
    }

  if (self->animating)
    {
      GdkFrameClock *clock = gtk_widget_get_frame_clock (self->host);
      double elapsed = clock ? (gdk_frame_clock_get_frame_time (clock) - self->start_time) / (double) G_USEC_PER_SEC : 0;
      double value = spring_value (MAX (elapsed, 0));

      rect.origin.x = self->from.origin.x + (rect.origin.x - self->from.origin.x) * value;
      rect.size.width = self->from.size.width + (rect.size.width - self->from.size.width) * value;
    }

  self->drawn = rect;
  self->has_drawn = TRUE;

  gtk_css_boxes_init_border_box (&boxes, gtk_css_node_get_style (self->node),
                                 rect.origin.x, rect.origin.y, MAX (rect.size.width, 0), rect.size.height);
  gtk_css_style_snapshot_background (&boxes, snapshot);
  gtk_css_style_snapshot_border (&boxes, snapshot);
}
