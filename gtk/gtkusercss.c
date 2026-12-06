/* GTK - The GIMP Toolkit
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library. If not, see <http://www.gnu.org/licenses/>.
 */

/* The user stylesheet, $XDG_CONFIG_HOME/gtk-4.0/gtk.css, kept up to date.
 *
 * The stylesheet and every file it imports, recursively, are watched;
 * when one of them changes, the provider is reloaded once the writes
 * have settled, which restyles every window of the process.
 *
 * Directories are watched rather than files, so that a file replaced by
 * an atomic rename, or a symbolic link pointed elsewhere, is still seen.
 * For a symbolic link, the directory of its target is watched too, so
 * that writing the target in place is seen as well.
 *
 * There is one user provider per process, hence one watcher, which lives
 * as long as the process; its monitors are replaced when the set of
 * imported files changes.
 */

#include "config.h"

#include "gtkusercssprivate.h"

#include "gtkcssproviderprivate.h"

#include <gio/gio.h>
#include <string.h>

#ifdef G_OS_UNIX
#include <limits.h>
#include <stdlib.h>
#endif

/* Writers rewrite several files in a row: reload once they are quiet */
#define RELOAD_DELAY_MS 300

typedef struct
{
  GtkCssProvider *provider;
  char *path;            /* the user stylesheet */
  GHashTable *watched;   /* path -> NULL: files whose change reloads */
  GHashTable *monitors;  /* directory path -> GFileMonitor */
  guint reload_id;
} GtkUserCss;

static GtkUserCss *user_css = NULL;

static void
add_watched_path (GHashTable *watched,
                  GHashTable *directories,
                  const char *path)
{
  g_hash_table_add (watched, g_strdup (path));
  g_hash_table_add (directories, g_path_get_dirname (path));
}

static void
add_watched_file (GHashTable *watched,
                  GHashTable *directories,
                  GFile      *file)
{
  char *path;

  path = g_file_get_path (file);
  if (path == NULL)
    return; /* resources and remote files do not change */

  add_watched_path (watched, directories, path);

#ifdef G_OS_UNIX
  {
    char resolved[PATH_MAX];

    /* Through symbolic links, to the file actually read */
    if (realpath (path, resolved) != NULL && strcmp (resolved, path) != 0)
      add_watched_path (watched, directories, resolved);
  }
#endif

  g_free (path);
}

static void
schedule_reload (void);

static void
directory_changed (GFileMonitor      *monitor,
                   GFile             *file,
                   GFile             *other_file,
                   GFileMonitorEvent  event,
                   gpointer           data)
{
  char *path;
  gboolean relevant;

  /* Content, creation, removal and renames; not attributes or mounts */
  if (event == G_FILE_MONITOR_EVENT_ATTRIBUTE_CHANGED ||
      event == G_FILE_MONITOR_EVENT_PRE_UNMOUNT ||
      event == G_FILE_MONITOR_EVENT_UNMOUNTED)
    return;

  path = g_file_get_path (file);
  relevant = path != NULL && g_hash_table_contains (user_css->watched, path);
  g_free (path);

  if (!relevant && other_file != NULL)
    {
      path = g_file_get_path (other_file);
      relevant = path != NULL && g_hash_table_contains (user_css->watched, path);
      g_free (path);
    }

  if (relevant)
    schedule_reload ();
}

static void
update_watches (void)
{
  GHashTable *watched;
  GHashTable *directories;
  GPtrArray *files;
  GHashTableIter iter;
  gpointer key, value;
  guint i;

  watched = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  directories = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);

  /* Always, even while it does not exist: creating it must load it */
  add_watched_path (watched, directories, user_css->path);

  files = gtk_css_provider_get_loaded_files (user_css->provider);
  for (i = 0; i < files->len; i++)
    add_watched_file (watched, directories, g_ptr_array_index (files, i));

  /* Drop the monitors of directories nothing depends on any more */
  g_hash_table_iter_init (&iter, user_css->monitors);
  while (g_hash_table_iter_next (&iter, &key, &value))
    {
      if (!g_hash_table_contains (directories, key))
        {
          g_file_monitor_cancel (value);
          g_hash_table_iter_remove (&iter);
        }
    }

  g_hash_table_iter_init (&iter, directories);
  while (g_hash_table_iter_next (&iter, &key, NULL))
    {
      GFile *directory;
      GFileMonitor *monitor;
      GError *error = NULL;

      if (g_hash_table_contains (user_css->monitors, key))
        continue;

      directory = g_file_new_for_path (key);
      monitor = g_file_monitor_directory (directory,
                                          G_FILE_MONITOR_WATCH_MOVES,
                                          NULL,
                                          &error);
      g_object_unref (directory);

      if (monitor == NULL)
        {
          /* A directory that does not exist yet cannot be watched;
           * the next reload, if any, tries again.
           */
          g_debug ("Not watching %s for user CSS changes: %s",
                   (const char *) key, error->message);
          g_error_free (error);
          continue;
        }

      g_signal_connect (monitor, "changed",
                        G_CALLBACK (directory_changed), NULL);
      g_hash_table_insert (user_css->monitors, g_strdup (key), monitor);
    }

  g_hash_table_unref (directories);
  g_hash_table_unref (user_css->watched);
  user_css->watched = watched;
}

static void
load (void)
{
  if (g_file_test (user_css->path, G_FILE_TEST_IS_REGULAR))
    gtk_css_provider_load_from_path (user_css->provider, user_css->path);
  else
    gtk_css_provider_load_from_string (user_css->provider, "");
}

static gboolean
reload_cb (gpointer data)
{
  user_css->reload_id = 0;

  load ();
  update_watches ();

  return G_SOURCE_REMOVE;
}

static void
schedule_reload (void)
{
  /* Restart the delay at every write: reload once, after the last one */
  g_clear_handle_id (&user_css->reload_id, g_source_remove);
  user_css->reload_id = g_timeout_add (RELOAD_DELAY_MS, reload_cb, NULL);
  g_source_set_static_name (g_main_context_find_source_by_id (NULL, user_css->reload_id),
                            "[gtk] reload user CSS");
}

/*< private >
 * gtk_user_css_load_and_watch:
 * @provider: the provider of the user stylesheet
 *
 * Loads the user stylesheet into @provider, if it exists, and reloads
 * it whenever it or a file it imports changes. Called once per process.
 */
void
gtk_user_css_load_and_watch (GtkCssProvider *provider)
{
  g_return_if_fail (user_css == NULL);

  user_css = g_new0 (GtkUserCss, 1);
  user_css->provider = g_object_ref (provider);
  user_css->path = g_build_filename (g_get_user_config_dir (),
                                     "gtk-4.0",
                                     "gtk.css",
                                     NULL);
  user_css->watched = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  user_css->monitors = g_hash_table_new_full (g_str_hash, g_str_equal,
                                              g_free, g_object_unref);

  /* Same as before this watcher: nothing loaded when the file is absent */
  if (g_file_test (user_css->path, G_FILE_TEST_IS_REGULAR))
    gtk_css_provider_load_from_path (user_css->provider, user_css->path);

  update_watches ();
}
