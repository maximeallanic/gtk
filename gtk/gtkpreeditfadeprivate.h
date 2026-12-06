/* Fade-in of a translucent pre-edit (an input method's predicted text), shared by GtkText and GtkTextView. */

#pragma once

#include <pango/pango.h>
#include "gtkwidget.h"

G_BEGIN_DECLS

typedef void (* GtkPreeditFadeStep) (GtkWidget *widget);

typedef struct
{
  GtkPreeditFadeStep step;
  guint              tick_id;
  gint64             start_time;
  double             factor;      /* eased progress of the fade, 1 when none is running */
  gboolean           predicting;  /* the pre-edit now shown is translucent */
} GtkPreeditFade;

void            gtk_preedit_fade_init    (GtkPreeditFade     *fade,
                                          GtkPreeditFadeStep  step);
void            gtk_preedit_fade_update  (GtkPreeditFade     *fade,
                                          GtkWidget          *widget,
                                          const char         *preedit,
                                          PangoAttrList      *attrs);
PangoAttrList * gtk_preedit_fade_apply   (GtkPreeditFade     *fade,
                                          PangoAttrList      *attrs);
void            gtk_preedit_fade_clear   (GtkPreeditFade     *fade,
                                          GtkWidget          *widget);

G_END_DECLS
