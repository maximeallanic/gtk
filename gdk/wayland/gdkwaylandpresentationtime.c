#include "config.h"

#include "gdkframeclockprivate.h"
#include "gdkframetimingsprivate.h"
#include "gdkprofilerprivate.h"

#include "gdkwaylandpresentationtime-private.h"

/* Feedbacks requested for the same frame (one per wl_surface drawn in it)
 * are grouped, so that presenting or discarding a feedback only touches its
 * own group instead of scanning every pending feedback. The number of
 * pending feedbacks is unbounded: a compositor may hold them for as long as
 * the output is off and discard them all at once afterwards.
 */
typedef struct _GdkWaylandPresentationGroup GdkWaylandPresentationGroup;

typedef struct _GdkWaylandPresentationFrame
{
  GdkWaylandPresentationTime *self;
  GdkWaylandPresentationGroup *group;
  struct wp_presentation_feedback *feedback;
} GdkWaylandPresentationFrame;

struct _GdkWaylandPresentationGroup
{
  GdkFrameClock *frame_clock;
  gint64 frame_number;
  GPtrArray *frames;
};

static void
gdk_wayland_presentation_frame_free (GdkWaylandPresentationFrame *frame)
{
  g_clear_pointer (&frame->feedback, wp_presentation_feedback_destroy);
  frame->group = NULL;
  frame->self = NULL;
  g_free (frame);
}

static void
gdk_wayland_presentation_group_free (GdkWaylandPresentationGroup *group)
{
  g_clear_pointer (&group->frames, g_ptr_array_unref);
  g_clear_object (&group->frame_clock);
  g_free (group);
}

static guint
gdk_wayland_presentation_group_hash (gconstpointer group_)
{
  const GdkWaylandPresentationGroup *group = group_;

  return g_direct_hash (group->frame_clock) ^ g_int64_hash (&group->frame_number);
}

static gboolean
gdk_wayland_presentation_group_equal (gconstpointer a_,
                                      gconstpointer b_)
{
  const GdkWaylandPresentationGroup *a = a_;
  const GdkWaylandPresentationGroup *b = b_;

  return a->frame_clock == b->frame_clock &&
         a->frame_number == b->frame_number;
}

struct _GdkWaylandPresentationTime
{
  GdkWaylandDisplay *display;
  GHashTable *groups;
};

GdkWaylandPresentationTime *
gdk_wayland_presentation_time_new (GdkWaylandDisplay *display)
{
  GdkWaylandPresentationTime *self;

  g_return_val_if_fail (GDK_IS_WAYLAND_DISPLAY (display), NULL);

  self = g_new0 (GdkWaylandPresentationTime, 1);
  self->display = g_object_ref (display);
  self->groups = g_hash_table_new_full (gdk_wayland_presentation_group_hash,
                                        gdk_wayland_presentation_group_equal,
                                        NULL,
                                        (GDestroyNotify) gdk_wayland_presentation_group_free);

  return self;
}

void
gdk_wayland_presentation_time_free (GdkWaylandPresentationTime *self)
{
  g_clear_pointer (&self->groups, g_hash_table_unref);
  g_clear_object (&self->display);
  g_free (self);
}

gboolean
gdk_wayland_presentation_time_supported (GdkWaylandPresentationTime *self)
{
  g_return_val_if_fail (self != NULL, FALSE);

  return self->display->presentation != NULL;
}

static uint64_t
time_from_wayland (uint32_t tv_sec_hi,
                   uint32_t tv_sec_lo,
                   uint32_t tv_nsec)
{
  uint64_t t = tv_sec_hi;
  t <<= 32;
  t |= tv_sec_lo;
  t *= G_NSEC_PER_SEC;
  t += tv_nsec;
  return (gint64)t;
}

static void
gdk_wayland_presentation_feedback_sync_output (void                            *data,
                                               struct wp_presentation_feedback *feedback,
                                               struct wl_output                *output)
{
}

static void
gdk_wayland_presentation_feedback_presented (void                            *data,
                                             struct wp_presentation_feedback *feedback,
                                             uint32_t                         tv_sec_hi,
                                             uint32_t                         tv_sec_lo,
                                             uint32_t                         tv_nsec,
                                             uint32_t                         refresh,
                                             uint32_t                         seq_hi,
                                             uint32_t                         seq_lo,
                                             uint32_t                         flags)
{
  GdkWaylandPresentationFrame *frame = data;
  GdkWaylandPresentationGroup *group;
  uint64_t presentation_time;

  g_assert (frame != NULL);
  g_assert (frame->self != NULL);

  group = frame->group;

  presentation_time = time_from_wayland (tv_sec_hi, tv_sec_lo, tv_nsec);
  if (presentation_time != 0)
    {
      gdk_frame_clock_presented (group->frame_clock,
                                 group->frame_number,
                                 presentation_time,
                                 refresh);
    }
  else
    {
      gdk_frame_clock_submitted (group->frame_clock,
                                 group->frame_number,
                                 refresh);
    }

  /* The frame is on screen: the other feedbacks of the group are moot.
   * Removing the group frees all of them, this one included. */
  g_hash_table_remove (frame->self->groups, group);
}

static void
gdk_wayland_presentation_feedback_discarded (void                            *data,
                                             struct wp_presentation_feedback *feedback)
{
  GdkWaylandPresentationFrame *frame = data;
  GdkWaylandPresentationTime *self;
  GdkWaylandPresentationGroup *group;

  g_assert (frame != NULL);
  g_assert (frame->self != NULL);

  self = frame->self;
  group = frame->group;

  /* Frees the frame. */
  g_ptr_array_remove_fast (group->frames, frame);

  if (group->frames->len == 0)
    {
      gdk_frame_clock_discarded (group->frame_clock, group->frame_number);
      g_hash_table_remove (self->groups, group);
    }
}

static const struct wp_presentation_feedback_listener gdk_wayland_presentation_feedback_listener = {
  gdk_wayland_presentation_feedback_sync_output,
  gdk_wayland_presentation_feedback_presented,
  gdk_wayland_presentation_feedback_discarded,
};

void
gdk_wayland_presentation_time_track (GdkWaylandPresentationTime *self,
                                     GdkFrameClock              *frame_clock,
                                     struct wl_surface          *surface,
                                     gint64                      frame_number)
{
  struct wp_presentation_feedback *feedback;
  GdkWaylandPresentationFrame *frame;
  GdkWaylandPresentationGroup key = { frame_clock, frame_number, NULL };
  GdkWaylandPresentationGroup *group;

  g_return_if_fail (self != NULL);
  g_return_if_fail (surface != NULL);

  if (self->display->presentation == NULL)
    return;

  if (!(feedback = wp_presentation_feedback (self->display->presentation, surface)))
    return;

  group = g_hash_table_lookup (self->groups, &key);
  if (group == NULL)
    {
      group = g_new0 (GdkWaylandPresentationGroup, 1);
      group->frame_clock = g_object_ref (frame_clock);
      group->frame_number = frame_number;
      group->frames = g_ptr_array_new_with_free_func ((GDestroyNotify) gdk_wayland_presentation_frame_free);
      g_hash_table_add (self->groups, group);
    }

  frame = g_new0 (GdkWaylandPresentationFrame, 1);
  frame->self = self;
  frame->group = group;
  frame->feedback = g_steal_pointer (&feedback);

  g_ptr_array_add (group->frames, frame);

  wp_presentation_feedback_add_listener (frame->feedback,
                                         &gdk_wayland_presentation_feedback_listener,
                                         frame);
}
