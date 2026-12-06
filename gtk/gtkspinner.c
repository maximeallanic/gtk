/* GTK - The GIMP Toolkit
 *
 * Copyright (C) 2007 John Stowers, Neil Jagdish Patel.
 * Copyright (C) 2009 Bastien Nocera, David Zeuthen
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.	 See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library. If not, see <http://www.gnu.org/licenses/>.
 *
 * Code adapted from egg-spinner
 * by Christian Hergert <christian.hergert@gmail.com>
 */

/*
 * Modified by the GTK+ Team and others 2007.  See the AUTHORS
 * file for a list of people on the GTK+ Team.  See the ChangeLog
 * files for a list of changes.  These files are distributed with
 * GTK+ at ftp://ftp.gtk.org/pub/gtk/.
 */

#include "config.h"

#include "gtkspinnerprivate.h"

#include "gtkimage.h"
#include "gtkprivate.h"
#include "gtksettingsprivate.h"
#include "gtkcssnodeprivate.h"
#include "gtkwidgetprivate.h"
#include "gtkcssnumbervalueprivate.h"
#include "gtkrendericonprivate.h"
#include "svg/gtksvg.h"
#include "gtkm3eloading.h"


/**
 * GtkSpinner:
 *
 * Displays an icon-size spinning animation.
 *
 * It is often used as an alternative to a [class@Gtk.ProgressBar]
 * for displaying indefinite activity, instead of actual progress.
 *
 * <picture>
 *   <source srcset="spinner-dark.png" media="(prefers-color-scheme: dark)">
 *   <img alt="An example GtkSpinner" src="spinner.png">
 * </picture>
 *
 * To start the animation, use [method@Gtk.Spinner.start], to stop it
 * use [method@Gtk.Spinner.stop].
 *
 * # CSS nodes
 *
 * `GtkSpinner` has a single CSS node with the name spinner.
 * When the animation is active, the :checked pseudoclass is
 * added to this node.
 *
 * # Accessibility
 *
 * `GtkSpinner` uses the [enum@Gtk.AccessibleRole.progress_bar] role.
 */

typedef struct _GtkSpinnerClass GtkSpinnerClass;

struct _GtkSpinner
{
  GtkWidget parent;
  GtkSvg *paintable;

  GtkReducedMotion motion;
  guint spinning : 1;

  /* The Material loading indicator (gtkm3eloading.h): when the shape is on, the paintable above stays unused. */
  gint64 start_time;   /* the motion's origin */
  gint64 appear_time;  /* the fade-in's origin, moved back when a fade-out is taken over */
  gint64 stop_time;    /* when it stopped, 0 while it has not: the fade-out's origin */
  guint tick_id;
};

struct _GtkSpinnerClass
{
  GtkWidgetClass parent_class;
};


enum {
  PROP_0,
  PROP_SPINNING,
  N_PROPS
};

static GParamSpec *props[N_PROPS] = { NULL, };

G_DEFINE_TYPE (GtkSpinner, gtk_spinner, GTK_TYPE_WIDGET)

#define DEFAULT_SIZE 16

static void
update_state_flags (GtkSpinner *spinner)
{
  if (spinner->spinning)
    gtk_widget_set_state_flags (GTK_WIDGET (spinner),
                                GTK_STATE_FLAG_CHECKED, FALSE);
  else
    gtk_widget_unset_state_flags (GTK_WIDGET (spinner),
                                  GTK_STATE_FLAG_CHECKED);
}

static void
gtk_spinner_measure (GtkWidget      *widget,
                     GtkOrientation  orientation,
                     int             for_size,
                     int            *minimum,
                     int            *natural,
                     int            *minimum_baseline,
                     int            *natural_baseline)
{
  GtkCssStyle *style;

  style = gtk_css_node_get_style (gtk_widget_get_css_node (widget));
  *minimum = *natural = gtk_css_number_value_get (style->icon->icon_size, 100);
}

/* The loading indicator replaces the rotating arc unless the setting says otherwise (the theme contract's
 * motion.loading.shape-spinner). */
static gboolean
use_shape (GtkSpinner *spinner)
{
  gboolean shape;

  g_object_get (gtk_widget_get_settings (GTK_WIDGET (spinner)),
                "gtk-m3e-loading-shape", &shape,
                NULL);

  return shape;
}

/* Animations off or reduced motion: the first shape stays still. */
static gboolean
shape_is_animated (GtkSpinner *spinner)
{
  GtkSettings *settings = gtk_widget_get_settings (GTK_WIDGET (spinner));
  GtkReducedMotion motion;

  g_object_get (settings, "gtk-interface-reduced-motion", &motion, NULL);

  return gtk_settings_get_enable_animations (settings) &&
         motion == GTK_REDUCED_MOTION_NO_PREFERENCE;
}

static gint64
shape_now (GtkWidget *widget)
{
  GdkFrameClock *clock = gtk_widget_get_frame_clock (widget);

  return clock ? gdk_frame_clock_get_frame_time (clock) : g_get_monotonic_time ();
}

/* The opacity the indicator has now: it fades in when started and out when stopped (the contract's
 * component.loading-indicator.fade-duration), at once when not animated. */
static double
shape_opacity (GtkSpinner *spinner)
{
  gint64 now = shape_now (GTK_WIDGET (spinner));

  if (!shape_is_animated (spinner))
    return spinner->spinning ? 1.0 : 0.0;

  if (spinner->spinning)
    return m3e_loading_opacity (now - spinner->appear_time, TRUE);

  if (spinner->stop_time == 0)
    return 0.0;

  return m3e_loading_opacity (now - spinner->stop_time, FALSE);
}

static gboolean
shape_tick (GtkWidget     *widget,
            GdkFrameClock *clock,
            gpointer       user_data)
{
  GtkSpinner *spinner = GTK_SPINNER (widget);

  gtk_widget_queue_draw (widget);

  /* Stopped and faded out: nothing left to draw, the callback ends. */
  if (!spinner->spinning && shape_opacity (spinner) <= 0.0)
    {
      spinner->tick_id = 0;
      return G_SOURCE_REMOVE;
    }

  return G_SOURCE_CONTINUE;
}

static void
update_shape_tick (GtkSpinner *spinner)
{
  GtkWidget *widget = GTK_WIDGET (spinner);

  if ((spinner->spinning || shape_opacity (spinner) > 0.0) && gtk_widget_get_mapped (widget) &&
      use_shape (spinner) && shape_is_animated (spinner))
    {
      if (spinner->tick_id == 0)
        spinner->tick_id = gtk_widget_add_tick_callback (widget, shape_tick, NULL, NULL);
    }
  else if (spinner->tick_id != 0)
    {
      gtk_widget_remove_tick_callback (widget, spinner->tick_id);
      spinner->tick_id = 0;
    }

  gtk_widget_queue_draw (widget);
}

static void
gtk_spinner_snapshot (GtkWidget   *widget,
                      GtkSnapshot *snapshot)
{
  GtkSpinner *spinner = GTK_SPINNER (widget);
  GtkCssStyle *style = gtk_css_node_get_style (gtk_widget_get_css_node (widget));

  if (use_shape (spinner))
    {
      GdkRGBA color;

      /* A stopped spinner shows nothing once it has faded out, like the stock one. */
      gtk_widget_get_color (widget, &color);
      m3e_loading_snapshot (snapshot,
                            gtk_widget_get_width (widget),
                            gtk_widget_get_height (widget),
                            &color,
                            shape_now (widget) - spinner->start_time,
                            shape_is_animated (spinner),
                            shape_opacity (spinner));
      return;
    }

  gtk_css_style_snapshot_icon_paintable (style,
                                         snapshot,
                                         GDK_PAINTABLE (spinner->paintable),
                                         gtk_widget_get_width (widget),
                                         gtk_widget_get_height (widget));
}

static void
ensure_paintable (GtkSpinner *spinner)
{
  GdkFrameClock *clock;
  GtkReducedMotion motion;

  g_object_get (gtk_widget_get_settings (GTK_WIDGET (spinner)),
                "gtk-interface-reduced-motion", &motion,
                NULL);

  if (spinner->motion != motion)
    {
      spinner->motion = motion;
      g_clear_object (&spinner->paintable);
    }

  if (use_shape (spinner))
    {
      if (spinner->paintable)
        g_signal_handlers_disconnect_by_func (spinner->paintable, G_CALLBACK (gtk_widget_queue_draw), spinner);
      g_clear_object (&spinner->paintable);
      return;
    }

  if (spinner->paintable)
    return;

  if (spinner->motion == GTK_REDUCED_MOTION_NO_PREFERENCE)
    spinner->paintable = gtk_svg_new_from_resource ("/org/gtk/libgtk/icons/process-working.gpa");
  else
    spinner->paintable = gtk_svg_new_from_resource ("/org/gtk/libgtk/icons/sand-watch.svg");

  g_signal_connect_swapped (spinner->paintable, "invalidate-contents",
                            G_CALLBACK (gtk_widget_queue_draw), spinner);

  gtk_svg_set_state (spinner->paintable, spinner->spinning ? 0 : 1);

  clock = gtk_widget_get_frame_clock (GTK_WIDGET (spinner));
  gtk_svg_set_frame_clock (spinner->paintable, clock);

  gtk_svg_play (spinner->paintable);
  gtk_widget_queue_draw (GTK_WIDGET (spinner));
}

static void
motion_changed (GtkSpinner *spinner)
{
  ensure_paintable (spinner);
  update_shape_tick (spinner);
}

static void
gtk_spinner_map (GtkWidget *widget)
{
  GtkSpinner *spinner = GTK_SPINNER (widget);

  GTK_WIDGET_CLASS (gtk_spinner_parent_class)->map (widget);

  ensure_paintable (spinner);
  update_shape_tick (spinner);

  g_signal_connect_swapped (gtk_widget_get_settings (widget),
                            "notify::gtk-interface-reduced-motion",
                            G_CALLBACK (motion_changed), widget);
  g_signal_connect_swapped (gtk_widget_get_settings (widget),
                            "notify::gtk-enable-animations",
                            G_CALLBACK (motion_changed), widget);
  g_signal_connect_swapped (gtk_widget_get_settings (widget),
                            "notify::gtk-m3e-loading-shape",
                            G_CALLBACK (motion_changed), widget);
}

static void
gtk_spinner_unmap (GtkWidget *widget)
{
  GtkSpinner *spinner = GTK_SPINNER (widget);

  if (spinner->paintable)
    gtk_svg_pause (spinner->paintable);

  if (spinner->tick_id != 0)
    {
      gtk_widget_remove_tick_callback (widget, spinner->tick_id);
      spinner->tick_id = 0;
    }

  g_signal_handlers_disconnect_by_func (gtk_widget_get_settings (widget),
                                        motion_changed, widget);

  GTK_WIDGET_CLASS (gtk_spinner_parent_class)->unmap (widget);
}

static void
gtk_spinner_css_changed (GtkWidget         *widget,
                         GtkCssStyleChange *change)
{
  GTK_WIDGET_CLASS (gtk_spinner_parent_class)->css_changed (widget, change);

  if (change == NULL ||
      gtk_css_style_change_affects (change, GTK_CSS_AFFECTS_ICON_SIZE))
    {
      gtk_widget_queue_resize (widget);
    }
  else if (gtk_css_style_change_affects (change, GTK_CSS_AFFECTS_ICON_TEXTURE |
                                                 GTK_CSS_AFFECTS_ICON_REDRAW))
    {
      gtk_widget_queue_draw (widget);
    }
}

/**
 * gtk_spinner_get_spinning:
 * @spinner: a `GtkSpinner`
 *
 * Returns whether the spinner is spinning.
 *
 * Returns: %TRUE if the spinner is active
 */
gboolean
gtk_spinner_get_spinning (GtkSpinner *spinner)
{
  g_return_val_if_fail (GTK_IS_SPINNER (spinner), FALSE);

  return spinner->spinning;
}

/**
 * gtk_spinner_set_spinning:
 * @spinner: a `GtkSpinner`
 * @spinning: whether the spinner should be spinning
 *
 * Sets the activity of the spinner.
 */
void
gtk_spinner_set_spinning (GtkSpinner *spinner,
                          gboolean    spinning)
{
  g_return_if_fail (GTK_IS_SPINNER (spinner));

  spinning = !!spinning;

  if (spinning == spinner->spinning)
    return;

  /* Started while it was still fading out: the fade-in goes on from the opacity it had reached. */
  if (spinning)
    {
      gint64 now = shape_now (GTK_WIDGET (spinner));
      double reached = shape_opacity (spinner);

      spinner->appear_time = now - (gint64) (reached * M3E_LOADING_FADE_DURATION * 1000);
      spinner->start_time = now;
      spinner->stop_time = 0;
    }
  else
    {
      /* Stopped before the fade-in ended: the fade-out starts from the opacity reached. */
      double reached = shape_opacity (spinner);

      spinner->stop_time = shape_now (GTK_WIDGET (spinner)) -
                           (gint64) ((1.0 - reached) * M3E_LOADING_FADE_DURATION * 1000);
    }

  spinner->spinning = spinning;

  if (gtk_widget_get_mapped (GTK_WIDGET (spinner)) && spinner->paintable)
    gtk_svg_set_state (spinner->paintable, spinner->spinning ? 0 : 1);

  update_shape_tick (spinner);
  update_state_flags (spinner);

  g_object_notify_by_pspec (G_OBJECT (spinner), props[PROP_SPINNING]);
}

static void
gtk_spinner_get_property (GObject    *object,
                          guint       param_id,
                          GValue     *value,
                          GParamSpec *pspec)
{
  switch (param_id)
    {
      case PROP_SPINNING:
        g_value_set_boolean (value, gtk_spinner_get_spinning (GTK_SPINNER (object)));
        break;
      default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID (object, param_id, pspec);
    }
}

static void
gtk_spinner_set_property (GObject      *object,
                          guint         param_id,
                          const GValue *value,
                          GParamSpec   *pspec)
{
  switch (param_id)
    {
      case PROP_SPINNING:
        gtk_spinner_set_spinning (GTK_SPINNER (object), g_value_get_boolean (value));
        break;
      default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID (object, param_id, pspec);
    }
}

static void
gtk_spinner_dispose (GObject *object)
{
  GtkSpinner *spinner = GTK_SPINNER (object);

  if (spinner->paintable)
    g_signal_handlers_disconnect_by_func (spinner->paintable, G_CALLBACK (gtk_widget_queue_draw), spinner);

  g_clear_object (&spinner->paintable);

  G_OBJECT_CLASS (gtk_spinner_parent_class)->dispose (object);
}

static void
gtk_spinner_class_init (GtkSpinnerClass *klass)
{
  GObjectClass *gobject_class;
  GtkWidgetClass *widget_class;

  gobject_class = G_OBJECT_CLASS(klass);
  gobject_class->get_property = gtk_spinner_get_property;
  gobject_class->set_property = gtk_spinner_set_property;
  gobject_class->dispose = gtk_spinner_dispose;

  widget_class = GTK_WIDGET_CLASS(klass);
  widget_class->snapshot = gtk_spinner_snapshot;
  widget_class->measure = gtk_spinner_measure;
  widget_class->map = gtk_spinner_map;
  widget_class->unmap = gtk_spinner_unmap;
  widget_class->css_changed = gtk_spinner_css_changed;

  /**
   * GtkSpinner:spinning:
   *
   * Whether the spinner is spinning
   */
  props[PROP_SPINNING] = g_param_spec_boolean ("spinning", NULL, NULL,
                                               FALSE,
                                               G_PARAM_READWRITE | G_PARAM_STATIC_NAME | G_PARAM_EXPLICIT_NOTIFY);

  g_object_class_install_properties (gobject_class, N_PROPS, props);

  gtk_widget_class_set_css_name (widget_class, I_("spinner"));
  gtk_widget_class_set_accessible_role (widget_class, GTK_ACCESSIBLE_ROLE_PROGRESS_BAR);
}

static void
gtk_spinner_init (GtkSpinner *spinner)
{
  spinner->motion = GTK_REDUCED_MOTION_NO_PREFERENCE;
}

/**
 * gtk_spinner_new:
 *
 * Returns a new spinner widget. Not yet started.
 *
 * Returns: a new `GtkSpinner`
 */
GtkWidget *
gtk_spinner_new (void)
{
  return g_object_new (GTK_TYPE_SPINNER, NULL);
}

/**
 * gtk_spinner_start:
 * @spinner: a `GtkSpinner`
 *
 * Starts the animation of the spinner.
 */
void
gtk_spinner_start (GtkSpinner *spinner)
{
  g_return_if_fail (GTK_IS_SPINNER (spinner));

  gtk_spinner_set_spinning (spinner, TRUE);

  gtk_accessible_update_state (GTK_ACCESSIBLE (spinner),
                               GTK_ACCESSIBLE_STATE_BUSY, TRUE,
                               -1);
}

/**
 * gtk_spinner_stop:
 * @spinner: a `GtkSpinner`
 *
 * Stops the animation of the spinner.
 */
void
gtk_spinner_stop (GtkSpinner *spinner)
{
  g_return_if_fail (GTK_IS_SPINNER (spinner));

  gtk_spinner_set_spinning (spinner, FALSE);

  gtk_accessible_update_state (GTK_ACCESSIBLE (spinner),
                               GTK_ACCESSIBLE_STATE_BUSY, FALSE,
                               -1);
}

GtkSvg *
gtk_spinner_get_svg (GtkSpinner *spinner)
{
  return spinner->paintable;
}
