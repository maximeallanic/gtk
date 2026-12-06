/* Fade-in of a translucent pre-edit.
 *
 * An input method that predicts the rest of a word (docs/36-saisie-ia.md of the local desktop) shows it as pre-edit
 * text whose color carries an alpha below 1 (see the preedit.prediction CSS rule). It used to appear in one frame.
 * Here it fades in from transparent to that alpha, over the contract's fast-effects spring
 * (motion.spring.fast-effects: 103 ms, cubic-bezier 0.2352 0.1637 0.1936 0.9434, contract/tokens.resolved.json).
 *
 * Only the appearance fades: a prediction that changes or shortens while shown keeps its alpha, and one that goes
 * away is gone at once, as it leaves the text the widget holds. No language is looked at: the trigger is the alpha
 * attribute of the pre-edit, which any script gets. With gtk-enable-animations off, or reduced motion asked for, the
 * pre-edit appears at once.
 */

#include "config.h"

#include "gtkpreeditfadeprivate.h"

#include "gtksettingsprivate.h"

#define PREEDIT_FADE_DURATION_MS 103
#define PREEDIT_FADE_X1 0.2352
#define PREEDIT_FADE_Y1 0.1637
#define PREEDIT_FADE_X2 0.1936
#define PREEDIT_FADE_Y2 0.9434

/* y of the contract's cubic-bezier at progress x (the CSS timing function: x is time, y is the value). */
static double
preedit_fade_ease (double x)
{
  double lo = 0, hi = 1, u = x;

  for (int i = 0; i < 24; i++)
    {
      double v = 1 - u;
      double bx = 3 * v * v * u * PREEDIT_FADE_X1 + 3 * v * u * u * PREEDIT_FADE_X2 + u * u * u;

      if (bx < x)
        lo = u;
      else
        hi = u;
      u = (lo + hi) / 2;
    }

  return 3 * (1 - u) * (1 - u) * u * PREEDIT_FADE_Y1 + 3 * (1 - u) * u * u * PREEDIT_FADE_Y2 + u * u * u;
}

static gboolean
note_translucent (PangoAttribute *attr,
                  gpointer        data)
{
  if (attr->klass->type == PANGO_ATTR_FOREGROUND_ALPHA && ((PangoAttrInt *) attr)->value < 65535)
    *(gboolean *) data = TRUE;

  return FALSE;
}

static gboolean
is_translucent (PangoAttrList *attrs)
{
  PangoAttrList *copy, *taken;
  gboolean found = FALSE;

  if (!attrs)
    return FALSE;

  copy = pango_attr_list_copy (attrs);
  /* filter() returns what it took out, a list or NULL: nothing here. */
  taken = pango_attr_list_filter (copy, note_translucent, &found);
  g_clear_pointer (&taken, pango_attr_list_unref);
  pango_attr_list_unref (copy);

  return found;
}

static gboolean
scale_alpha (PangoAttribute *attr,
             gpointer        data)
{
  if (attr->klass->type == PANGO_ATTR_FOREGROUND_ALPHA)
    {
      PangoAttrInt *alpha = (PangoAttrInt *) attr;

      /* 0 would read as "not set" to Pango. */
      alpha->value = MAX (1, (int) (alpha->value * *(double *) data));
    }

  return FALSE;
}

void
gtk_preedit_fade_init (GtkPreeditFade     *fade,
                       GtkPreeditFadeStep  step)
{
  fade->step = step;
  fade->tick_id = 0;
  fade->start_time = 0;
  fade->factor = 1;
  fade->predicting = FALSE;
}

static gboolean
preedit_fade_tick (GtkWidget     *widget,
                   GdkFrameClock *clock,
                   gpointer       data)
{
  GtkPreeditFade *fade = data;
  gint64 now = gdk_frame_clock_get_frame_time (clock);
  double t;

  if (fade->start_time == 0)
    fade->start_time = now;

  t = (now - fade->start_time) / (PREEDIT_FADE_DURATION_MS * 1000.);

  if (t >= 1)
    {
      fade->factor = 1;
      fade->tick_id = 0;
      fade->step (widget);
      return G_SOURCE_REMOVE;
    }

  fade->factor = preedit_fade_ease (MAX (t, 0));
  fade->step (widget);

  return G_SOURCE_CONTINUE;
}

static gboolean
motion_allowed (GtkWidget *widget)
{
  GtkSettings *settings = gtk_widget_get_settings (widget);
  GtkReducedMotion reduced = GTK_REDUCED_MOTION_NO_PREFERENCE;

  g_object_get (settings, "gtk-interface-reduced-motion", &reduced, NULL);

  return gtk_settings_get_enable_animations (settings) && reduced != GTK_REDUCED_MOTION_REDUCE;
}

/* Call it when the pre-edit changed, before the layout is built from it. */
void
gtk_preedit_fade_update (GtkPreeditFade *fade,
                         GtkWidget      *widget,
                         const char     *preedit,
                         PangoAttrList  *attrs)
{
  gboolean predicting = preedit && preedit[0] && is_translucent (attrs);

  if (predicting == fade->predicting)
    return;

  fade->predicting = predicting;

  if (!predicting)
    {
      gtk_preedit_fade_clear (fade, widget);
      return;
    }

  if (!gtk_widget_get_mapped (widget) || !motion_allowed (widget))
    return;

  fade->factor = 0;
  fade->start_time = 0;
  if (fade->tick_id == 0)
    fade->tick_id = gtk_widget_add_tick_callback (widget, preedit_fade_tick, fade, NULL);
}

/* The pre-edit attributes to draw now: a new list when the fade is running, a reference to attrs otherwise. */
PangoAttrList *
gtk_preedit_fade_apply (GtkPreeditFade *fade,
                        PangoAttrList  *attrs)
{
  PangoAttrList *scaled, *taken;

  if (!attrs)
    return NULL;

  if (fade->factor >= 1)
    return pango_attr_list_ref (attrs);

  scaled = pango_attr_list_copy (attrs);
  taken = pango_attr_list_filter (scaled, scale_alpha, &fade->factor);
  g_clear_pointer (&taken, pango_attr_list_unref);

  return scaled;
}

void
gtk_preedit_fade_clear (GtkPreeditFade *fade,
                        GtkWidget      *widget)
{
  if (fade->tick_id != 0)
    {
      gtk_widget_remove_tick_callback (widget, fade->tick_id);
      fade->tick_id = 0;
    }
  fade->factor = 1;
}
