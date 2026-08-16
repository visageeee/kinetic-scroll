#include <gtk/gtk.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/cursorfont.h>

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAX_APPS       64
#define MAX_CLASS_LEN  128
#define MAX_DEVICE_LEN 1024

#define UI_WM_CLASS "Kinetic-scroll-ui"


typedef enum {
    APP_MODE_BLACKLIST,
    APP_MODE_WHITELIST
} AppMode;


typedef enum {
    UI_STATE_OFF,
    UI_STATE_AUTHENTICATING,
    UI_STATE_ON,
    UI_STATE_STOPPING
} UiState;


typedef struct {
    double velocity_smooth_time;
    double single_notch_time;
    double gesture_timeout;

    double friction;
    double momentum_threshold;
    double stop_speed;

    double max_speed;
    double initial_speed;
    double acceleration;
    double acceleration_delay;
    double accelerated_max_speed;

    AppMode app_mode;

    char apps[MAX_APPS][MAX_CLASS_LEN];
    int app_count;

    char device_path[MAX_DEVICE_LEN];
} Config;


typedef struct {
    GtkWidget *window;

    GtkWidget *device_combo;

    GtkWidget *status_indicator;
    GtkWidget *status_label;
    GtkWidget *power_button;

    GtkWidget *app_mode_combo;
    GtkWidget *app_list;

    GtkWidget *friction_scale;
    GtkWidget *threshold_scale;
    GtkWidget *stop_speed_scale;

    GtkWidget *max_speed_scale;
    GtkWidget *initial_speed_scale;
    GtkWidget *acceleration_scale;
    GtkWidget *acceleration_delay_scale;
    GtkWidget *accelerated_max_speed_scale;

    GtkWidget *velocity_scale;
    GtkWidget *single_notch_scale;
    GtkWidget *gesture_timeout_scale;

    Config config;

    char config_path[1024];

    gboolean loading;

    UiState ui_state;

    GPid start_child_pid;
    GPid stop_child_pid;
} App;


/* ============================================================
 * DEFAULTS
 * ============================================================
 */

static void
config_defaults(Config *config)
{
    memset(
        config,
        0,
        sizeof(*config)
    );

    config->velocity_smooth_time = 0.040;
    config->single_notch_time    = 0.050;
    config->gesture_timeout      = 0.085;

    config->friction             = 3.0;
    config->momentum_threshold   = 6.0;
    config->stop_speed           = 0.10;

    config->max_speed            = 50.0;
    config->initial_speed        = 5.0;
    config->acceleration         = 20.0;
    config->acceleration_delay   = 0.400;
    config->accelerated_max_speed = 100.0;

    config->app_mode =
        APP_MODE_BLACKLIST;

    /*
     * Deliberately leave this empty.
     *
     * On a fresh installation the UI will select the first
     * detected mouse automatically and save its stable
     * /dev/input/by-id/... path.
     */
    config->device_path[0] =
        '\0';
}


/* ============================================================
 * STRING HELPERS
 * ============================================================
 */

static char *
trim(char *str)
{
    while (
        *str == ' '  ||
        *str == '\t' ||
        *str == '\n' ||
        *str == '\r'
    ) {
        str++;
    }

    char *end =
        str + strlen(str);

    while (
        end > str &&
        (
            end[-1] == ' '  ||
            end[-1] == '\t' ||
            end[-1] == '\n' ||
            end[-1] == '\r'
        )
    ) {
        end--;
    }

    *end =
        '\0';

    return str;
}


static void
parse_app_list(
    Config *config,
    const char *value
)
{
    config->app_count =
        0;

    char buffer[2048];

    snprintf(
        buffer,
        sizeof(buffer),
        "%s",
        value
    );

    char *saveptr =
        NULL;

    char *token =
        strtok_r(
            buffer,
            ",",
            &saveptr
        );

    while (
        token &&
        config->app_count < MAX_APPS
    ) {
        char *name =
            trim(token);

        if (*name) {
            snprintf(
                config->apps[
                    config->app_count
                ],
                MAX_CLASS_LEN,
                "%s",
                name
            );

            config->app_count++;
        }

        token =
            strtok_r(
                NULL,
                ",",
                &saveptr
            );
    }
}


/* ============================================================
 * AUTOMATIC TEST-AREA RULE
 * ============================================================
 */

static void
ensure_test_area_rule(App *app)
{
    int found =
        -1;

    for (
        int i = 0;
        i < app->config.app_count;
        i++
    ) {
        if (
            g_ascii_strcasecmp(
                app->config.apps[i],
                UI_WM_CLASS
            ) == 0
        ) {
            found =
                i;

            break;
        }
    }


    /*
     * In whitelist mode our own UI must automatically be
     * included so the Test Area can actually be tested.
     */
    if (
        app->config.app_mode ==
        APP_MODE_WHITELIST
    ) {
        if (
            found < 0 &&
            app->config.app_count < MAX_APPS
        ) {
            snprintf(
                app->config.apps[
                    app->config.app_count
                ],
                MAX_CLASS_LEN,
                "%s",
                UI_WM_CLASS
            );

            app->config.app_count++;
        }
    }

    /*
     * In blacklist mode remove it again, otherwise the
     * Test Area would disable itself.
     */
    else if (
        found >= 0
    ) {
        for (
            int i = found;
            i < app->config.app_count - 1;
            i++
        ) {
            snprintf(
                app->config.apps[i],
                MAX_CLASS_LEN,
                "%s",
                app->config.apps[i + 1]
            );
        }

        app->config.app_count--;
    }
}


/* ============================================================
 * CONFIG LOAD
 * ============================================================
 */

static int
load_config(
    const char *path,
    Config *config
)
{
    FILE *file =
        fopen(
            path,
            "r"
        );

    if (!file)
        return -1;


    Config result;

    config_defaults(
        &result
    );


    char line[2048];
    char section[128] = "";

    gboolean saw_new_apps_section =
        FALSE;


    while (
        fgets(
            line,
            sizeof(line),
            file
        )
    ) {
        char *text =
            trim(line);

        if (
            !*text ||
            *text == '#' ||
            *text == ';'
        ) {
            continue;
        }


        if (
            *text == '['
        ) {
            char *close =
                strchr(
                    text,
                    ']'
                );

            if (!close)
                continue;

            *close =
                '\0';

            snprintf(
                section,
                sizeof(section),
                "%s",
                text + 1
            );

            continue;
        }


        char *equals =
            strchr(
                text,
                '='
            );

        if (!equals)
            continue;


        *equals =
            '\0';


        char *key =
            trim(text);

        char *value =
            trim(
                equals + 1
            );


        double number =
            g_ascii_strtod(
                value,
                NULL
            );


        if (
            strcmp(
                section,
                "device"
            ) == 0
        ) {
            if (
                strcmp(
                    key,
                    "path"
                ) == 0
            ) {
                snprintf(
                    result.device_path,
                    sizeof(result.device_path),
                    "%s",
                    value
                );
            }
        }

        else if (
            strcmp(
                section,
                "momentum"
            ) == 0
        ) {
            if (
                strcmp(
                    key,
                    "friction"
                ) == 0
            ) {
                result.friction =
                    number;
            }

            else if (
                strcmp(
                    key,
                    "threshold"
                ) == 0
            ) {
                result.momentum_threshold =
                    number;
            }

            else if (
                strcmp(
                    key,
                    "stop_speed"
                ) == 0
            ) {
                result.stop_speed =
                    number;
            }
        }

        else if (
            strcmp(
                section,
                "speed"
            ) == 0
        ) {
            if (
                strcmp(
                    key,
                    "max_speed"
                ) == 0
            ) {
                result.max_speed =
                    number;
            }

            else if (
                strcmp(
                    key,
                    "initial_speed"
                ) == 0
            ) {
                result.initial_speed =
                    number;
            }
            else if (
                strcmp(
                    key,
                    "acceleration"
                ) == 0
            ) {
                result.acceleration =
                    number;
            }
            else if (
                strcmp(
                    key,
                    "acceleration_delay"
                ) == 0
            ) {
                result.acceleration_delay =
                    number;
            }
            else if (
                strcmp(
                    key,
                    "accelerated_max_speed"
                ) == 0
            ) {
                result.accelerated_max_speed =
                    number;
            }
        }

        else if (
            strcmp(
                section,
                "smoothing"
            ) == 0
        ) {
            if (
                strcmp(
                    key,
                    "velocity_smooth_time"
                ) == 0
            ) {
                result.velocity_smooth_time =
                    number;
            }

            else if (
                strcmp(
                    key,
                    "single_notch_time"
                ) == 0
            ) {
                result.single_notch_time =
                    number;
            }

            else if (
                strcmp(
                    key,
                    "gesture_timeout"
                ) == 0
            ) {
                result.gesture_timeout =
                    number;
            }
        }

        else if (
            strcmp(
                section,
                "apps"
            ) == 0
        ) {
            saw_new_apps_section =
                TRUE;

            if (
                strcmp(
                    key,
                    "mode"
                ) == 0
            ) {
                if (
                    g_ascii_strcasecmp(
                        value,
                        "whitelist"
                    ) == 0
                ) {
                    result.app_mode =
                        APP_MODE_WHITELIST;
                }
                else {
                    result.app_mode =
                        APP_MODE_BLACKLIST;
                }
            }

            else if (
                strcmp(
                    key,
                    "list"
                ) == 0
            ) {
                parse_app_list(
                    &result,
                    value
                );
            }
        }

        /*
         * Backwards compatibility with:
         *
         * [exclude]
         * apps=...
         */
        else if (
            strcmp(
                section,
                "exclude"
            ) == 0 &&
            !saw_new_apps_section
        ) {
            if (
                strcmp(
                    key,
                    "apps"
                ) == 0
            ) {
                result.app_mode =
                    APP_MODE_BLACKLIST;

                parse_app_list(
                    &result,
                    value
                );
            }
        }
    }


    fclose(
        file
    );


    *config =
        result;


    return 0;
}


/* ============================================================
 * CONFIG SAVE
 * ============================================================
 */

static int
save_config(App *app)
{
    char directory[1024];

    snprintf(
        directory,
        sizeof(directory),
        "%s",
        app->config_path
    );


    char *slash =
        strrchr(
            directory,
            '/'
        );


    if (slash) {
        *slash =
            '\0';

        if (
            g_mkdir_with_parents(
                directory,
                0700
            ) != 0
        ) {
            return -1;
        }
    }


    char temp_path[1100];

    snprintf(
        temp_path,
        sizeof(temp_path),
        "%s.tmp",
        app->config_path
    );


    FILE *file =
        fopen(
            temp_path,
            "w"
        );


    if (!file)
        return -1;


    char velocity[64];
    char single[64];
    char timeout[64];

    char friction[64];
    char threshold[64];
    char stop_speed[64];

    char max_speed[64];
    char initial_speed[64];
    char acceleration[64];
    char acceleration_delay[64];
    char accelerated_max_speed[64];


    g_ascii_formatd(
        velocity,
        sizeof(velocity),
        "%.4f",
        app->config.velocity_smooth_time
    );

    g_ascii_formatd(
        single,
        sizeof(single),
        "%.4f",
        app->config.single_notch_time
    );

    g_ascii_formatd(
        timeout,
        sizeof(timeout),
        "%.4f",
        app->config.gesture_timeout
    );

    g_ascii_formatd(
        friction,
        sizeof(friction),
        "%.3f",
        app->config.friction
    );

    g_ascii_formatd(
        threshold,
        sizeof(threshold),
        "%.3f",
        app->config.momentum_threshold
    );

    g_ascii_formatd(
        stop_speed,
        sizeof(stop_speed),
        "%.3f",
        app->config.stop_speed
    );

    g_ascii_formatd(
        max_speed,
        sizeof(max_speed),
        "%.3f",
        app->config.max_speed
    );

    g_ascii_formatd(
        initial_speed,
        sizeof(initial_speed),
        "%.3f",
        app->config.initial_speed
    );


    g_ascii_formatd(
        acceleration,
        sizeof(acceleration),
        "%.3f",
        app->config.acceleration
    );


    g_ascii_formatd(
        acceleration_delay,
        sizeof(acceleration_delay),
        "%.3f",
        app->config.acceleration_delay
    );


    g_ascii_formatd(
        accelerated_max_speed,
        sizeof(accelerated_max_speed),
        "%.3f",
        app->config.accelerated_max_speed
    );


    if (
        fprintf(
            file,

            "[device]\n"
            "path=%s\n"
            "\n"

            "[momentum]\n"
            "friction=%s\n"
            "threshold=%s\n"
            "stop_speed=%s\n"
            "\n"

            "[speed]\n"
            "max_speed=%s\n"
            "initial_speed=%s\n"
            "acceleration=%s\n"
            "acceleration_delay=%s\n"
            "accelerated_max_speed=%s\n"
            "\n"

            "[smoothing]\n"
            "velocity_smooth_time=%s\n"
            "single_notch_time=%s\n"
            "gesture_timeout=%s\n"
            "\n"

            "[apps]\n"
            "mode=%s\n"
            "list=",

            app->config.device_path,

            friction,
            threshold,
            stop_speed,

            max_speed,
            initial_speed,
            acceleration,
            acceleration_delay,
            accelerated_max_speed,

            velocity,
            single,
            timeout,

            app->config.app_mode ==
                APP_MODE_WHITELIST
                ? "whitelist"
                : "blacklist"
        ) < 0
    ) {
        fclose(file);
        unlink(temp_path);

        return -1;
    }


    for (
        int i = 0;
        i < app->config.app_count;
        i++
    ) {
        if (
            i > 0 &&
            fprintf(
                file,
                ","
            ) < 0
        ) {
            fclose(file);
            unlink(temp_path);

            return -1;
        }


        if (
            fprintf(
                file,
                "%s",
                app->config.apps[i]
            ) < 0
        ) {
            fclose(file);
            unlink(temp_path);

            return -1;
        }
    }


    if (
        fprintf(
            file,
            "\n"
        ) < 0
    ) {
        fclose(file);
        unlink(temp_path);

        return -1;
    }


    if (
        fflush(file) != 0
    ) {
        fclose(file);
        unlink(temp_path);

        return -1;
    }


    int fd =
        fileno(file);


    if (
        fd >= 0
    ) {
        fsync(fd);
    }


    if (
        fclose(file) != 0
    ) {
        unlink(temp_path);

        return -1;
    }


    if (
        rename(
            temp_path,
            app->config_path
        ) != 0
    ) {
        unlink(temp_path);

        return -1;
    }


    return 0;
}


/* ============================================================
 * DAEMON DISCOVERY
 * ============================================================
 */

static gchar *
get_own_directory(void)
{
    char executable[4096];

    ssize_t length =
        readlink(
            "/proc/self/exe",
            executable,
            sizeof(executable) - 1
        );


    if (
        length <= 0
    ) {
        return NULL;
    }


    executable[length] =
        '\0';


    char *slash =
        strrchr(
            executable,
            '/'
        );


    if (!slash)
        return NULL;


    *slash =
        '\0';


    return g_strdup(
        executable
    );
}


static gchar *
find_daemon_path(void)
{
    /*
     * 1. First look beside kinetic-scroll-ui.
     *
     * This is ideal while developing from the source tree and
     * also works if somebody simply keeps both binaries together.
     */

    gchar *own_directory =
        get_own_directory();


    if (own_directory) {
        gchar *candidate =
            g_build_filename(
                own_directory,
                "kinetic-scroll",
                NULL
            );


        if (
            access(
                candidate,
                X_OK
            ) == 0
        ) {
            g_free(
                own_directory
            );

            return candidate;
        }


        g_free(
            candidate
        );

        g_free(
            own_directory
        );
    }


    /*
     * 2. Normal local installation.
     */

    if (
        access(
            "/usr/local/bin/kinetic-scroll",
            X_OK
        ) == 0
    ) {
        return g_strdup(
            "/usr/local/bin/kinetic-scroll"
        );
    }


    /*
     * 3. Distribution/system installation.
     */

    if (
        access(
            "/usr/bin/kinetic-scroll",
            X_OK
        ) == 0
    ) {
        return g_strdup(
            "/usr/bin/kinetic-scroll"
        );
    }


    /*
     * 4. Finally search PATH.
     */

    gchar *path =
        g_find_program_in_path(
            "kinetic-scroll"
        );


    if (path)
        return path;


    return NULL;
}


/* ============================================================
 * DEVICE DISCOVERY
 * ============================================================
 */

static gboolean
is_event_mouse_name(
    const char *name
)
{
    return
        g_str_has_suffix(
            name,
            "-event-mouse"
        );
}


static gchar *
pretty_device_name(
    const char *filename
)
{
    gchar *name =
        g_strdup(
            filename
        );


    if (
        g_str_has_prefix(
            name,
            "usb-"
        )
    ) {
        memmove(
            name,
            name + 4,
            strlen(name + 4) + 1
        );
    }


    char *suffix =
        strstr(
            name,
            "-event-mouse"
        );


    if (suffix)
        *suffix =
            '\0';


    for (
        char *p = name;
        *p;
        p++
    ) {
        if (
            *p == '_'
        ) {
            *p =
                ' ';
        }
    }


    return name;
}


static void
populate_devices(App *app)
{
    gtk_combo_box_text_remove_all(
        GTK_COMBO_BOX_TEXT(
            app->device_combo
        )
    );


    DIR *dir =
        opendir(
            "/dev/input/by-id"
        );


    if (!dir) {
        gtk_widget_set_sensitive(
            app->device_combo,
            FALSE
        );

        return;
    }


    struct dirent *entry;

    int active_index =
        -1;

    int index =
        0;


    while (
        (
            entry =
                readdir(dir)
        ) != NULL
    ) {
        if (
            !is_event_mouse_name(
                entry->d_name
            )
        ) {
            continue;
        }


        char full_path[MAX_DEVICE_LEN];

        snprintf(
            full_path,
            sizeof(full_path),
            "/dev/input/by-id/%s",
            entry->d_name
        );


        gchar *pretty =
            pretty_device_name(
                entry->d_name
            );


        gtk_combo_box_text_append(
            GTK_COMBO_BOX_TEXT(
                app->device_combo
            ),
            full_path,
            pretty
        );


        if (
            app->config.device_path[0] &&
            strcmp(
                full_path,
                app->config.device_path
            ) == 0
        ) {
            active_index =
                index;
        }


        g_free(
            pretty
        );


        index++;
    }


    closedir(
        dir
    );


    if (
        index == 0
    ) {
        app->config.device_path[0] =
            '\0';

        gtk_widget_set_sensitive(
            app->device_combo,
            FALSE
        );

        return;
    }


    gtk_widget_set_sensitive(
        app->device_combo,
        TRUE
    );


    /*
     * If the previously selected device still exists, use it.
     */
    if (
        active_index >= 0
    ) {
        gtk_combo_box_set_active(
            GTK_COMBO_BOX(
                app->device_combo
            ),
            active_index
        );
    }

    /*
     * Fresh install, or old device disappeared:
     * automatically choose the first detected mouse.
     */
    else {
        gtk_combo_box_set_active(
            GTK_COMBO_BOX(
                app->device_combo
            ),
            0
        );


        const gchar *selected =
            gtk_combo_box_get_active_id(
                GTK_COMBO_BOX(
                    app->device_combo
                )
            );


        if (selected) {
            snprintf(
                app->config.device_path,
                sizeof(app->config.device_path),
                "%s",
                selected
            );
        }
    }
}


/* ============================================================
 * PROCESS STATUS
 * ============================================================
 */

static gboolean
kinetic_scroll_is_running(void)
{
    gchar *argv[] = {
        "/usr/bin/pgrep",
        "-x",
        "kinetic-scroll",
        NULL
    };


    gint status =
        0;


    gboolean spawned =
        g_spawn_sync(
            NULL,
            argv,
            NULL,

            G_SPAWN_STDOUT_TO_DEV_NULL |
            G_SPAWN_STDERR_TO_DEV_NULL,

            NULL,
            NULL,

            NULL,
            NULL,

            &status,
            NULL
        );


    if (!spawned)
        return FALSE;


    return
        g_spawn_check_wait_status(
            status,
            NULL
        );
}


/* ============================================================
 * UI STATE
 * ============================================================
 */

static void
set_ui_state(
    App *app,
    UiState state
)
{
    app->ui_state =
        state;


    switch (state) {
        case UI_STATE_OFF:

            gtk_label_set_markup(
                GTK_LABEL(
                    app->status_indicator
                ),
                "<span foreground='#e53935' size='20000'>&#x25CF;</span>"
            );


            gtk_label_set_markup(
                GTK_LABEL(
                    app->status_label
                ),
                "<span size='16000' weight='bold'>OFF</span>"
            );


            gtk_button_set_label(
                GTK_BUTTON(
                    app->power_button
                ),
                "Turn On"
            );


            gtk_widget_set_sensitive(
                app->power_button,
                TRUE
            );


            /*
             * Only enable the selector when there actually is
             * a detected mouse.
             */
            gtk_widget_set_sensitive(
                app->device_combo,
                gtk_combo_box_get_active(
                    GTK_COMBO_BOX(
                        app->device_combo
                    )
                ) >= 0
            );

            break;


        case UI_STATE_AUTHENTICATING:

            gtk_label_set_markup(
                GTK_LABEL(
                    app->status_indicator
                ),
                "<span foreground='#fbc02d' size='20000'>&#x25CF;</span>"
            );


            gtk_label_set_markup(
                GTK_LABEL(
                    app->status_label
                ),
                "<span size='16000' weight='bold'>AUTHENTICATING</span>"
            );


            gtk_button_set_label(
                GTK_BUTTON(
                    app->power_button
                ),
                "Turning On"
            );


            gtk_widget_set_sensitive(
                app->power_button,
                FALSE
            );


            gtk_widget_set_sensitive(
                app->device_combo,
                FALSE
            );

            break;


        case UI_STATE_ON:

            gtk_label_set_markup(
                GTK_LABEL(
                    app->status_indicator
                ),
                "<span foreground='#43a047' size='20000'>&#x25CF;</span>"
            );


            gtk_label_set_markup(
                GTK_LABEL(
                    app->status_label
                ),
                "<span size='16000' weight='bold'>ON</span>"
            );


            gtk_button_set_label(
                GTK_BUTTON(
                    app->power_button
                ),
                "Turn Off"
            );


            gtk_widget_set_sensitive(
                app->power_button,
                TRUE
            );


            gtk_widget_set_sensitive(
                app->device_combo,
                FALSE
            );

            break;


        case UI_STATE_STOPPING:

            gtk_label_set_markup(
                GTK_LABEL(
                    app->status_indicator
                ),
                "<span foreground='#fbc02d' size='20000'>â—</span>"
            );


            gtk_label_set_markup(
                GTK_LABEL(
                    app->status_label
                ),
                "<span size='16000' weight='bold'>STOPPINGâ€¦</span>"
            );


            gtk_button_set_label(
                GTK_BUTTON(
                    app->power_button
                ),
                "Turning Offâ€¦"
            );


            gtk_widget_set_sensitive(
                app->power_button,
                FALSE
            );


            gtk_widget_set_sensitive(
                app->device_combo,
                FALSE
            );

            break;
    }
}


/* ============================================================
 * DIALOGS
 * ============================================================
 */

static void
show_error(
    App *app,
    const char *text
)
{
    GtkWidget *dialog =
        gtk_message_dialog_new(
            GTK_WINDOW(
                app->window
            ),

            GTK_DIALOG_MODAL |
            GTK_DIALOG_DESTROY_WITH_PARENT,

            GTK_MESSAGE_ERROR,

            GTK_BUTTONS_CLOSE,

            "%s",
            text
        );


    gtk_dialog_run(
        GTK_DIALOG(
            dialog
        )
    );


    gtk_widget_destroy(
        dialog
    );
}


/* ============================================================
 * CHILD WATCH CALLBACKS
 * ============================================================
 */

static void
start_child_exited(
    GPid pid,
    gint status,
    gpointer user_data
)
{
    App *app =
        user_data;


    g_spawn_close_pid(
        pid
    );


    app->start_child_pid =
        0;


    /*
     * This watched process eventually becomes kinetic-scroll
     * itself, so it can also exit later during a normal shutdown.
     *
     * Only treat its exit as startup failure while we are still
     * authenticating.
     */
    if (
        app->ui_state !=
        UI_STATE_AUTHENTICATING
    ) {
        return;
    }


    if (
        kinetic_scroll_is_running()
    ) {
        set_ui_state(
            app,
            UI_STATE_ON
        );

        return;
    }


    set_ui_state(
        app,
        UI_STATE_OFF
    );


    if (
        g_spawn_check_wait_status(
            status,
            NULL
        )
    ) {
        show_error(
            app,
            "Kinetic Scroll exited unexpectedly while starting."
        );
    }
    else {
        show_error(
            app,
            "Kinetic Scroll could not be turned on.\n\n"
            "Authentication may have been cancelled, or the program "
            "could not access the selected mouse or /dev/uinput."
        );
    }
}


static void
stop_child_exited(
    GPid pid,
    gint status,
    gpointer user_data
)
{
    App *app =
        user_data;


    g_spawn_close_pid(
        pid
    );


    app->stop_child_pid =
        0;


    /*
     * Successful pkill:
     * leave the UI in STOPPING until the status timer actually
     * sees the daemon disappear.
     */
    if (
        g_spawn_check_wait_status(
            status,
            NULL
        )
    ) {
        return;
    }


    if (
        kinetic_scroll_is_running()
    ) {
        set_ui_state(
            app,
            UI_STATE_ON
        );
    }
    else {
        set_ui_state(
            app,
            UI_STATE_OFF
        );
    }


    show_error(
        app,
        "Kinetic Scroll could not be turned off.\n\n"
        "Authentication may have been cancelled."
    );
}


/* ============================================================
 * STATUS POLLING
 * ============================================================
 */

static gboolean
status_timer(
    gpointer user_data
)
{
    App *app =
        user_data;


    gboolean running =
        kinetic_scroll_is_running();


    if (
        app->ui_state ==
        UI_STATE_AUTHENTICATING
    ) {
        if (running) {
            set_ui_state(
                app,
                UI_STATE_ON
            );
        }

        return G_SOURCE_CONTINUE;
    }


    if (
        app->ui_state ==
        UI_STATE_STOPPING
    ) {
        if (!running) {
            set_ui_state(
                app,
                UI_STATE_OFF
            );
        }

        return G_SOURCE_CONTINUE;
    }


    if (running) {
        if (
            app->ui_state !=
            UI_STATE_ON
        ) {
            set_ui_state(
                app,
                UI_STATE_ON
            );
        }
    }
    else {
        if (
            app->ui_state !=
            UI_STATE_OFF
        ) {
            set_ui_state(
                app,
                UI_STATE_OFF
            );
        }
    }


    return G_SOURCE_CONTINUE;
}


/* ============================================================
 * START KINETIC SCROLL
 * ============================================================
 */

static void
start_kinetic_scroll(App *app)
{
    if (
        kinetic_scroll_is_running()
    ) {
        set_ui_state(
            app,
            UI_STATE_ON
        );

        return;
    }


    if (
        !app->config.device_path[0]
    ) {
        show_error(
            app,
            "No mouse was detected.\n\n"
            "Connect a mouse and reopen Kinetic Scroll."
        );

        return;
    }


    if (
        access(
            app->config.device_path,
            F_OK
        ) != 0
    ) {
        show_error(
            app,
            "The selected mouse is no longer available.\n\n"
            "Choose another mouse from the selector."
        );

        return;
    }


    gchar *daemon_path =
        find_daemon_path();


    if (!daemon_path) {
        show_error(
            app,
            "Could not find the kinetic-scroll executable.\n\n"
            "The UI looks for it:\n"
            "â€¢ beside kinetic-scroll-ui\n"
            "â€¢ in /usr/local/bin\n"
            "â€¢ in /usr/bin\n"
            "â€¢ in your PATH"
        );

        return;
    }


    const char *home =
        g_get_home_dir();


    const char *display =
        g_getenv(
            "DISPLAY"
        );


    const char *xauthority =
        g_getenv(
            "XAUTHORITY"
        );


    gchar *quoted_home =
        g_shell_quote(
            home
                ? home
                : ""
        );


    gchar *quoted_display =
        g_shell_quote(
            display
                ? display
                : ""
        );


    gchar *quoted_xauthority =
        g_shell_quote(
            xauthority
                ? xauthority
                : ""
        );


    gchar *quoted_daemon =
        g_shell_quote(
            daemon_path
        );


    gchar *quoted_device =
        g_shell_quote(
            app->config.device_path
        );


    gchar *command =
        g_strdup_printf(
            "exec pkexec /usr/bin/env "
            "HOME=%s "
            "DISPLAY=%s "
            "XAUTHORITY=%s "
            "%s "
            "%s",

            quoted_home,
            quoted_display,
            quoted_xauthority,
            quoted_daemon,
            quoted_device
        );


    gchar *argv[] = {
        "/bin/sh",
        "-c",
        command,
        NULL
    };


    GError *error =
        NULL;


    GPid child_pid =
        0;


    set_ui_state(
        app,
        UI_STATE_AUTHENTICATING
    );


    gboolean ok =
        g_spawn_async(
            NULL,
            argv,
            NULL,

            G_SPAWN_DO_NOT_REAP_CHILD,

            NULL,
            NULL,

            &child_pid,
            &error
        );


    if (!ok) {
        set_ui_state(
            app,
            UI_STATE_OFF
        );


        gchar *message =
            g_strdup_printf(
                "Could not launch Kinetic Scroll:\n\n%s",
                error
                    ? error->message
                    : "Unknown error"
            );


        show_error(
            app,
            message
        );


        g_free(
            message
        );


        if (error) {
            g_error_free(
                error
            );
        }
    }
    else {
        app->start_child_pid =
            child_pid;


        g_child_watch_add(
            child_pid,
            start_child_exited,
            app
        );
    }


    g_free(
        command
    );

    g_free(
        quoted_device
    );

    g_free(
        quoted_daemon
    );

    g_free(
        quoted_xauthority
    );

    g_free(
        quoted_display
    );

    g_free(
        quoted_home
    );

    g_free(
        daemon_path
    );
}


/* ============================================================
 * STOP KINETIC SCROLL
 * ============================================================
 */

static void
stop_kinetic_scroll(App *app)
{
    gchar *command =
        g_strdup(
            "exec pkexec /usr/bin/pkill -TERM -x kinetic-scroll"
        );


    gchar *argv[] = {
        "/bin/sh",
        "-c",
        command,
        NULL
    };


    GError *error =
        NULL;


    GPid child_pid =
        0;


    set_ui_state(
        app,
        UI_STATE_STOPPING
    );


    gboolean ok =
        g_spawn_async(
            NULL,
            argv,
            NULL,

            G_SPAWN_DO_NOT_REAP_CHILD,

            NULL,
            NULL,

            &child_pid,
            &error
        );


    if (!ok) {
        set_ui_state(
            app,
            UI_STATE_ON
        );


        gchar *message =
            g_strdup_printf(
                "Could not request Kinetic Scroll to turn off:\n\n%s",
                error
                    ? error->message
                    : "Unknown error"
            );


        show_error(
            app,
            message
        );


        g_free(
            message
        );


        if (error) {
            g_error_free(
                error
            );
        }
    }
    else {
        app->stop_child_pid =
            child_pid;


        g_child_watch_add(
            child_pid,
            stop_child_exited,
            app
        );
    }


    g_free(
        command
    );
}


/* ============================================================
 * POWER BUTTON
 * ============================================================
 */

static void
power_button_clicked(
    GtkButton *button,
    gpointer user_data
)
{
    (void)button;


    App *app =
        user_data;


    if (
        app->ui_state ==
            UI_STATE_AUTHENTICATING ||
        app->ui_state ==
            UI_STATE_STOPPING
    ) {
        return;
    }


    if (
        kinetic_scroll_is_running()
    ) {
        stop_kinetic_scroll(
            app
        );
    }
    else {
        start_kinetic_scroll(
            app
        );
    }
}


/* ============================================================
 * DEVICE CHANGED
 * ============================================================
 */

static void
device_changed(
    GtkComboBox *combo,
    gpointer user_data
)
{
    App *app =
        user_data;


    if (
        app->loading
    ) {
        return;
    }


    const gchar *active_id =
        gtk_combo_box_get_active_id(
            combo
        );


    if (!active_id)
        return;


    snprintf(
        app->config.device_path,
        sizeof(app->config.device_path),
        "%s",
        active_id
    );


    save_config(
        app
    );
}


/* ============================================================
 * WINDOW PICKER
 * ============================================================
 */

static int
window_has_class(
    Display *display,
    Window window
)
{
    XClassHint hint;

    memset(
        &hint,
        0,
        sizeof(hint)
    );


    if (
        !XGetClassHint(
            display,
            window,
            &hint
        )
    ) {
        return 0;
    }


    if (hint.res_name)
        XFree(hint.res_name);

    if (hint.res_class)
        XFree(hint.res_class);


    return 1;
}


static Window
find_client_window(
    Display *display,
    Window window
)
{
    if (
        window_has_class(
            display,
            window
        )
    ) {
        return window;
    }


    Window root;
    Window parent;

    Window *children =
        NULL;

    unsigned int child_count =
        0;


    if (
        !XQueryTree(
            display,
            window,
            &root,
            &parent,
            &children,
            &child_count
        )
    ) {
        return None;
    }


    Window result =
        None;


    for (
        unsigned int i = 0;
        i < child_count;
        i++
    ) {
        result =
            find_client_window(
                display,
                children[i]
            );


        if (
            result != None
        ) {
            break;
        }
    }


    if (children)
        XFree(children);


    return result;
}


static int
get_window_wm_class(
    Display *display,
    Window window,
    char *result,
    size_t result_size
)
{
    Window client =
        find_client_window(
            display,
            window
        );


    if (
        client == None
    ) {
        return 0;
    }


    XClassHint hint;

    memset(
        &hint,
        0,
        sizeof(hint)
    );


    if (
        !XGetClassHint(
            display,
            client,
            &hint
        )
    ) {
        return 0;
    }


    const char *name =
        hint.res_class
            ? hint.res_class
            : hint.res_name;


    int success =
        0;


    if (name) {
        snprintf(
            result,
            result_size,
            "%s",
            name
        );

        success =
            1;
    }


    if (hint.res_name)
        XFree(hint.res_name);

    if (hint.res_class)
        XFree(hint.res_class);


    return success;
}


static int
pick_window_wm_class(
    char *result,
    size_t result_size
)
{
    Display *display =
        XOpenDisplay(
            NULL
        );


    if (!display)
        return 0;


    Window root =
        DefaultRootWindow(
            display
        );


    Cursor cursor =
        XCreateFontCursor(
            display,
            XC_crosshair
        );


    int grab_result =
        XGrabPointer(
            display,
            root,
            False,
            ButtonPressMask,
            GrabModeAsync,
            GrabModeAsync,
            None,
            cursor,
            CurrentTime
        );


    if (
        grab_result !=
        GrabSuccess
    ) {
        XFreeCursor(
            display,
            cursor
        );

        XCloseDisplay(
            display
        );

        return 0;
    }


    XEvent event;

    Window selected =
        None;


    while (1) {
        XNextEvent(
            display,
            &event
        );


        if (
            event.type ==
            ButtonPress
        ) {
            selected =
                event.xbutton.subwindow;


            if (
                selected == None
            ) {
                selected =
                    root;
            }


            break;
        }
    }


    XUngrabPointer(
        display,
        CurrentTime
    );


    XFlush(
        display
    );


    XFreeCursor(
        display,
        cursor
    );


    int success =
        0;


    if (
        selected != None &&
        selected != root
    ) {
        success =
            get_window_wm_class(
                display,
                selected,
                result,
                result_size
            );
    }


    XCloseDisplay(
        display
    );


    return success;
}


/* ============================================================
 * UI HELPERS
 * ============================================================
 */

static GtkWidget *
make_heading(
    const char *text
)
{
    GtkWidget *label =
        gtk_label_new(
            NULL
        );


    gchar *markup =
        g_markup_printf_escaped(
            "<b>%s</b>",
            text
        );


    gtk_label_set_markup(
        GTK_LABEL(
            label
        ),
        markup
    );


    g_free(
        markup
    );


    gtk_label_set_xalign(
        GTK_LABEL(
            label
        ),
        0.0
    );


    return label;
}


static GtkWidget *
make_scale(
    double min,
    double max,
    double step,
    double value,
    int digits
)
{
    GtkWidget *scale =
        gtk_scale_new_with_range(
            GTK_ORIENTATION_HORIZONTAL,
            min,
            max,
            step
        );


    gtk_range_set_value(
        GTK_RANGE(
            scale
        ),
        value
    );


    gtk_scale_set_digits(
        GTK_SCALE(
            scale
        ),
        digits
    );


    gtk_scale_set_value_pos(
        GTK_SCALE(
            scale
        ),
        GTK_POS_RIGHT
    );


    gtk_widget_set_hexpand(
        scale,
        TRUE
    );


    return scale;
}


static void
attach_setting(
    GtkGrid *grid,
    int row,
    const char *text,
    GtkWidget *scale
)
{
    GtkWidget *label =
        gtk_label_new(
            text
        );


    gtk_label_set_xalign(
        GTK_LABEL(
            label
        ),
        0.0
    );


    gtk_grid_attach(
        grid,
        label,
        0,
        row,
        1,
        1
    );


    gtk_grid_attach(
        grid,
        scale,
        1,
        row,
        1,
        1
    );
}


/* ============================================================
 * APPLICATION LIST
 * ============================================================
 */

static void
refresh_app_list(App *app);


static gboolean
app_already_exists(
    App *app,
    const char *name
)
{
    for (
        int i = 0;
        i < app->config.app_count;
        i++
    ) {
        if (
            g_ascii_strcasecmp(
                app->config.apps[i],
                name
            ) == 0
        ) {
            return TRUE;
        }
    }


    return FALSE;
}


static void
add_app(
    App *app,
    const char *name
)
{
    if (
        !name ||
        !*name ||
        app_already_exists(
            app,
            name
        ) ||
        app->config.app_count >=
            MAX_APPS
    ) {
        return;
    }


    /*
     * This rule is managed automatically and deliberately hidden.
     */
    if (
        g_ascii_strcasecmp(
            name,
            UI_WM_CLASS
        ) == 0
    ) {
        return;
    }


    snprintf(
        app->config.apps[
            app->config.app_count
        ],
        MAX_CLASS_LEN,
        "%s",
        name
    );


    app->config.app_count++;


    ensure_test_area_rule(
        app
    );


    save_config(
        app
    );


    refresh_app_list(
        app
    );
}


static void
remove_app_clicked(
    GtkButton *button,
    gpointer user_data
)
{
    App *app =
        user_data;


    const char *name =
        g_object_get_data(
            G_OBJECT(
                button
            ),
            "app-name"
        );


    if (!name)
        return;


    for (
        int i = 0;
        i < app->config.app_count;
        i++
    ) {
        if (
            strcmp(
                app->config.apps[i],
                name
            ) == 0
        ) {
            for (
                int j = i;
                j < app->config.app_count - 1;
                j++
            ) {
                snprintf(
                    app->config.apps[j],
                    MAX_CLASS_LEN,
                    "%s",
                    app->config.apps[j + 1]
                );
            }


            app->config.app_count--;

            break;
        }
    }


    ensure_test_area_rule(
        app
    );


    save_config(
        app
    );


    refresh_app_list(
        app
    );
}


static void
refresh_app_list(App *app)
{
    GList *children =
        gtk_container_get_children(
            GTK_CONTAINER(
                app->app_list
            )
        );


    for (
        GList *item = children;
        item;
        item = item->next
    ) {
        gtk_widget_destroy(
            GTK_WIDGET(
                item->data
            )
        );
    }


    g_list_free(
        children
    );


    for (
        int i = 0;
        i < app->config.app_count;
        i++
    ) {
        /*
         * Don't expose the internal Test Area whitelist rule.
         */
        if (
            g_ascii_strcasecmp(
                app->config.apps[i],
                UI_WM_CLASS
            ) == 0
        ) {
            continue;
        }


        GtkWidget *row =
            gtk_box_new(
                GTK_ORIENTATION_HORIZONTAL,
                8
            );


        GtkWidget *label =
            gtk_label_new(
                app->config.apps[i]
            );


        gtk_label_set_xalign(
            GTK_LABEL(
                label
            ),
            0.0
        );


        gtk_widget_set_hexpand(
            label,
            TRUE
        );


        GtkWidget *remove =
            gtk_button_new_with_label(
                "Remove"
            );


        gtk_widget_set_tooltip_text(
            remove,
            "Remove this application from the list."
        );


        g_object_set_data_full(
            G_OBJECT(
                remove
            ),
            "app-name",
            g_strdup(
                app->config.apps[i]
            ),
            g_free
        );


        g_signal_connect(
            remove,
            "clicked",
            G_CALLBACK(
                remove_app_clicked
            ),
            app
        );


        gtk_box_pack_start(
            GTK_BOX(
                row
            ),
            label,
            TRUE,
            TRUE,
            0
        );


        gtk_box_pack_end(
            GTK_BOX(
                row
            ),
            remove,
            FALSE,
            FALSE,
            0
        );


        gtk_box_pack_start(
            GTK_BOX(
                app->app_list
            ),
            row,
            FALSE,
            FALSE,
            0
        );
    }


    gtk_widget_show_all(
        app->app_list
    );
}


/* ============================================================
 * APPLICATION MODE
 * ============================================================
 */

static void
app_mode_changed(
    GtkComboBox *combo,
    gpointer user_data
)
{
    App *app =
        user_data;


    if (
        app->loading
    ) {
        return;
    }


    const gchar *id =
        gtk_combo_box_get_active_id(
            combo
        );


    if (!id)
        return;


    if (
        strcmp(
            id,
            "whitelist"
        ) == 0
    ) {
        app->config.app_mode =
            APP_MODE_WHITELIST;
    }
    else {
        app->config.app_mode =
            APP_MODE_BLACKLIST;
    }


    ensure_test_area_rule(
        app
    );


    save_config(
        app
    );


    refresh_app_list(
        app
    );
}


/* ============================================================
 * PICK WINDOW
 * ============================================================
 */

static void
pick_window_clicked(
    GtkButton *button,
    gpointer user_data
)
{
    (void)button;


    App *app =
        user_data;


    gtk_widget_hide(
        app->window
    );


    while (
        gtk_events_pending()
    ) {
        gtk_main_iteration();
    }


    char class_name[
        MAX_CLASS_LEN
    ] = "";


    int success =
        pick_window_wm_class(
            class_name,
            sizeof(class_name)
        );


    gtk_widget_show_all(
        app->window
    );


    gtk_window_present(
        GTK_WINDOW(
            app->window
        )
    );


    if (success) {
        add_app(
            app,
            class_name
        );
    }
    else {
        show_error(
            app,
            "Could not determine the application class for that window."
        );
    }
}


/* ============================================================
 * MANUAL APP ENTRY
 * ============================================================
 */

static void
manual_add_clicked(
    GtkButton *button,
    gpointer user_data
)
{
    (void)button;


    App *app =
        user_data;


    GtkWidget *dialog =
        gtk_dialog_new_with_buttons(
            "Add application",

            GTK_WINDOW(
                app->window
            ),

            GTK_DIALOG_MODAL |
            GTK_DIALOG_DESTROY_WITH_PARENT,

            "_Cancel",
            GTK_RESPONSE_CANCEL,

            "_Add",
            GTK_RESPONSE_ACCEPT,

            NULL
        );


    GtkWidget *content =
        gtk_dialog_get_content_area(
            GTK_DIALOG(
                dialog
            )
        );


    GtkWidget *entry =
        gtk_entry_new();


    gtk_entry_set_placeholder_text(
        GTK_ENTRY(
            entry
        ),
        "WM_CLASS, e.g. Firefox"
    );


    gtk_container_set_border_width(
        GTK_CONTAINER(
            content
        ),
        12
    );


    gtk_box_pack_start(
        GTK_BOX(
            content
        ),
        entry,
        TRUE,
        TRUE,
        0
    );


    gtk_widget_show_all(
        dialog
    );


    if (
        gtk_dialog_run(
            GTK_DIALOG(
                dialog
            )
        ) ==
        GTK_RESPONSE_ACCEPT
    ) {
        add_app(
            app,
            gtk_entry_get_text(
                GTK_ENTRY(
                    entry
                )
            )
        );
    }


    gtk_widget_destroy(
        dialog
    );
}


/* ============================================================
 * SETTINGS
 * ============================================================
 */

static void
settings_changed(
    GtkRange *range,
    gpointer user_data
)
{
    (void)range;


    App *app =
        user_data;


    if (
        app->loading
    ) {
        return;
    }


    app->config.friction =
        gtk_range_get_value(
            GTK_RANGE(
                app->friction_scale
            )
        );


    app->config.momentum_threshold =
        gtk_range_get_value(
            GTK_RANGE(
                app->threshold_scale
            )
        );


    app->config.stop_speed =
        gtk_range_get_value(
            GTK_RANGE(
                app->stop_speed_scale
            )
        );


    app->config.max_speed =
        gtk_range_get_value(
            GTK_RANGE(
                app->max_speed_scale
            )
        );


    app->config.initial_speed =
        gtk_range_get_value(
            GTK_RANGE(
                app->initial_speed_scale
            )
        );


    app->config.acceleration =
        gtk_range_get_value(
            GTK_RANGE(
                app->acceleration_scale
            )
        );


    app->config.acceleration_delay =
        gtk_range_get_value(
            GTK_RANGE(
                app->acceleration_delay_scale
            )
        );


    app->config.accelerated_max_speed =
        gtk_range_get_value(
            GTK_RANGE(
                app->accelerated_max_speed_scale
            )
        );


    app->config.velocity_smooth_time =
        gtk_range_get_value(
            GTK_RANGE(
                app->velocity_scale
            )
        );


    app->config.single_notch_time =
        gtk_range_get_value(
            GTK_RANGE(
                app->single_notch_scale
            )
        );


    app->config.gesture_timeout =
        gtk_range_get_value(
            GTK_RANGE(
                app->gesture_timeout_scale
            )
        );


    ensure_test_area_rule(
        app
    );


    save_config(
        app
    );
}


/* ============================================================
 * RESET
 * ============================================================
 */

static void
reset_clicked(
    GtkButton *button,
    gpointer user_data
)
{
    (void)button;


    App *app =
        user_data;


    Config defaults;

    config_defaults(
        &defaults
    );


    /*
     * Keep the currently selected mouse.
     */
    snprintf(
        defaults.device_path,
        sizeof(defaults.device_path),
        "%s",
        app->config.device_path
    );


    /*
     * Keep application mode and rules.
     */
    defaults.app_mode =
        app->config.app_mode;


    defaults.app_count =
        app->config.app_count;


    for (
        int i = 0;
        i < app->config.app_count;
        i++
    ) {
        snprintf(
            defaults.apps[i],
            MAX_CLASS_LEN,
            "%s",
            app->config.apps[i]
        );
    }


    app->config =
        defaults;


    ensure_test_area_rule(
        app
    );


    app->loading =
        TRUE;


    gtk_range_set_value(
        GTK_RANGE(
            app->friction_scale
        ),
        app->config.friction
    );


    gtk_range_set_value(
        GTK_RANGE(
            app->threshold_scale
        ),
        app->config.momentum_threshold
    );


    gtk_range_set_value(
        GTK_RANGE(
            app->stop_speed_scale
        ),
        app->config.stop_speed
    );


    gtk_range_set_value(
        GTK_RANGE(
            app->max_speed_scale
        ),
        app->config.max_speed
    );


    gtk_range_set_value(
        GTK_RANGE(
            app->initial_speed_scale
        ),
        app->config.initial_speed
    );


    gtk_range_set_value(
        GTK_RANGE(
            app->acceleration_scale
        ),
        app->config.acceleration
    );


    gtk_range_set_value(
        GTK_RANGE(
            app->acceleration_delay_scale
        ),
        app->config.acceleration_delay
    );


    gtk_range_set_value(
        GTK_RANGE(
            app->accelerated_max_speed_scale
        ),
        app->config.accelerated_max_speed
    );


    gtk_range_set_value(
        GTK_RANGE(
            app->velocity_scale
        ),
        app->config.velocity_smooth_time
    );


    gtk_range_set_value(
        GTK_RANGE(
            app->single_notch_scale
        ),
        app->config.single_notch_time
    );


    gtk_range_set_value(
        GTK_RANGE(
            app->gesture_timeout_scale
        ),
        app->config.gesture_timeout
    );


    app->loading =
        FALSE;


    save_config(
        app
    );
}


/* ============================================================
 * BUILD UI
 * ============================================================
 */

static void
build_ui(App *app)
{
    app->window =
        gtk_window_new(
            GTK_WINDOW_TOPLEVEL
        );


    gtk_window_set_title(
        GTK_WINDOW(
            app->window
        ),
        "Kinetic Scroll"
    );


    gtk_window_set_default_size(
        GTK_WINDOW(
            app->window
        ),
        640,
        650
    );


    gtk_container_set_border_width(
        GTK_CONTAINER(
            app->window
        ),
        18
    );


    g_signal_connect(
        app->window,
        "destroy",
        G_CALLBACK(
            gtk_main_quit
        ),
        NULL
    );


    GtkWidget *main_box =
        gtk_box_new(
            GTK_ORIENTATION_VERTICAL,
            16
        );


    gtk_container_add(
        GTK_CONTAINER(
            app->window
        ),
        main_box
    );


    /* ========================================================
     * DESCRIPTION
     * ========================================================
     */

    GtkWidget *description =
        gtk_label_new(
            "Kinetic Scroll adds smooth, inertial scrolling to your mouse wheel.\n"
            "Scroll quickly and the page keeps moving after you release the wheel, "
            "gradually slowing down like touchpad or touchscreen scrolling."
        );


    gtk_label_set_line_wrap(
        GTK_LABEL(
            description
        ),
        TRUE
    );


    gtk_label_set_xalign(
        GTK_LABEL(
            description
        ),
        0.0
    );


    gtk_widget_set_margin_bottom(
        description,
        4
    );


    gtk_box_pack_start(
        GTK_BOX(
            main_box
        ),
        description,
        FALSE,
        FALSE,
        0
    );


    /* ========================================================
     * STATUS
     * ========================================================
     */

    GtkWidget *status_box =
        gtk_box_new(
            GTK_ORIENTATION_HORIZONTAL,
            10
        );


    gtk_widget_set_halign(
        status_box,
        GTK_ALIGN_CENTER
    );


    app->status_indicator =
        gtk_label_new(
            NULL
        );


    app->status_label =
        gtk_label_new(
            NULL
        );


    gtk_box_pack_start(
        GTK_BOX(
            status_box
        ),
        app->status_indicator,
        FALSE,
        FALSE,
        0
    );


    gtk_box_pack_start(
        GTK_BOX(
            status_box
        ),
        app->status_label,
        FALSE,
        FALSE,
        0
    );


    gtk_box_pack_start(
        GTK_BOX(
            main_box
        ),
        status_box,
        FALSE,
        FALSE,
        0
    );


    /* ========================================================
     * POWER BUTTON
     * ========================================================
     */

    app->power_button =
        gtk_button_new_with_label(
            "Turn On"
        );


    gtk_widget_set_size_request(
        app->power_button,
        160,
        42
    );


    gtk_widget_set_halign(
        app->power_button,
        GTK_ALIGN_CENTER
    );


    gtk_widget_set_tooltip_text(
        app->power_button,
        "Turn kinetic scrolling on or off."
    );


    gtk_box_pack_start(
        GTK_BOX(
            main_box
        ),
        app->power_button,
        FALSE,
        FALSE,
        0
    );


    /* ========================================================
     * MOUSE SELECTOR
     * ========================================================
     */

    GtkWidget *device_grid =
        gtk_grid_new();


    gtk_grid_set_column_spacing(
        GTK_GRID(
            device_grid
        ),
        16
    );


    GtkWidget *device_label =
        gtk_label_new(
            "Mouse"
        );


    gtk_label_set_xalign(
        GTK_LABEL(
            device_label
        ),
        0.0
    );


    app->device_combo =
        gtk_combo_box_text_new();


    gtk_widget_set_hexpand(
        app->device_combo,
        TRUE
    );


    gtk_widget_set_tooltip_text(
        app->device_combo,
        "Choose which physical mouse should use kinetic scrolling."
    );


    gtk_grid_attach(
        GTK_GRID(
            device_grid
        ),
        device_label,
        0,
        0,
        1,
        1
    );


    gtk_grid_attach(
        GTK_GRID(
            device_grid
        ),
        app->device_combo,
        1,
        0,
        1,
        1
    );


    gtk_box_pack_start(
        GTK_BOX(
            main_box
        ),
        device_grid,
        FALSE,
        FALSE,
        0
    );


    /* ========================================================
     * NOTEBOOK
     * ========================================================
     */

    GtkWidget *notebook =
        gtk_notebook_new();


    gtk_widget_set_hexpand(
        notebook,
        TRUE
    );


    gtk_widget_set_vexpand(
        notebook,
        TRUE
    );


    gtk_box_pack_start(
        GTK_BOX(
            main_box
        ),
        notebook,
        TRUE,
        TRUE,
        0
    );


    /* ========================================================
     * SETTINGS TAB
     * ========================================================
     */

    GtkWidget *settings_page =
        gtk_box_new(
            GTK_ORIENTATION_VERTICAL,
            16
        );


    gtk_container_set_border_width(
        GTK_CONTAINER(
            settings_page
        ),
        14
    );


    /* Momentum */

    gtk_box_pack_start(
        GTK_BOX(
            settings_page
        ),
        make_heading(
            "Momentum"
        ),
        FALSE,
        FALSE,
        0
    );


    GtkWidget *momentum_grid =
        gtk_grid_new();


    gtk_grid_set_row_spacing(
        GTK_GRID(
            momentum_grid
        ),
        10
    );


    gtk_grid_set_column_spacing(
        GTK_GRID(
            momentum_grid
        ),
        16
    );


    app->friction_scale =
        make_scale(
            0.1,
            15.0,
            0.1,
            app->config.friction,
            2
        );


    gtk_widget_set_tooltip_text(
        app->friction_scale,
        "How quickly scrolling slows after release. "
        "Lower values coast longer; higher values stop sooner."
    );


    app->threshold_scale =
        make_scale(
            0.0,
            20.0,
            0.5,
            app->config.momentum_threshold,
            1
        );


    gtk_widget_set_tooltip_text(
        app->threshold_scale,
        "Minimum wheel speed required to trigger inertia. "
        "Higher values require a faster flick."
    );


    app->stop_speed_scale =
        make_scale(
            0.01,
            2.0,
            0.05,
            app->config.stop_speed,
            2
        );


    gtk_widget_set_tooltip_text(
        app->stop_speed_scale,
        "Velocity at which the remaining inertial tail is stopped."
    );


    attach_setting(
        GTK_GRID(
            momentum_grid
        ),
        0,
        "Friction",
        app->friction_scale
    );


    attach_setting(
        GTK_GRID(
            momentum_grid
        ),
        1,
        "Flick threshold",
        app->threshold_scale
    );


    attach_setting(
        GTK_GRID(
            momentum_grid
        ),
        2,
        "Stop speed",
        app->stop_speed_scale
    );


    gtk_box_pack_start(
        GTK_BOX(
            settings_page
        ),
        momentum_grid,
        FALSE,
        FALSE,
        0
    );


    /* Speed */

    gtk_box_pack_start(
        GTK_BOX(
            settings_page
        ),
        make_heading(
            "Speed"
        ),
        FALSE,
        FALSE,
        0
    );


    GtkWidget *speed_grid =
        gtk_grid_new();


    gtk_grid_set_row_spacing(
        GTK_GRID(
            speed_grid
        ),
        10
    );


    gtk_grid_set_column_spacing(
        GTK_GRID(
            speed_grid
        ),
        16
    );


    app->max_speed_scale =
        make_scale(
            5.0,
            100.0,
            1.0,
            app->config.max_speed,
            0
        );


    gtk_widget_set_tooltip_text(
        app->max_speed_scale,
        "Caps the speed inferred from very fast wheel movement."
    );


    app->initial_speed_scale =
        make_scale(
            1.0,
            20.0,
            0.5,
            app->config.initial_speed,
            1
        );


    gtk_widget_set_tooltip_text(
        app->initial_speed_scale,
        "Assumed speed for the first wheel notch."
    );


    app->acceleration_scale =
        make_scale(
            0.0,
            100.0,
            1.0,
            app->config.acceleration,
            0
        );


    gtk_widget_set_tooltip_text(
        app->acceleration_scale,
        "How quickly sustained fast wheel movement builds speed beyond "
        "the normal maximum. Set to 0 to disable acceleration."
    );


    app->acceleration_delay_scale =
        make_scale(
            0.0,
            2.0,
            0.05,
            app->config.acceleration_delay,
            2
        );


    gtk_widget_set_tooltip_text(
        app->acceleration_delay_scale,
        "How long the wheel must stay near maximum speed before "
        "acceleration begins."
    );


    app->accelerated_max_speed_scale =
        make_scale(
            50.0,
            250.0,
            5.0,
            app->config.accelerated_max_speed,
            0
        );


    gtk_widget_set_tooltip_text(
        app->accelerated_max_speed_scale,
        "Maximum speed that sustained-scroll acceleration is allowed to reach."
    );


    attach_setting(
        GTK_GRID(
            speed_grid
        ),
        0,
        "Maximum speed",
        app->max_speed_scale
    );


    attach_setting(
        GTK_GRID(
            speed_grid
        ),
        1,
        "Initial speed",
        app->initial_speed_scale
    );


    attach_setting(
        GTK_GRID(
            speed_grid
        ),
        2,
        "Acceleration",
        app->acceleration_scale
    );


    attach_setting(
        GTK_GRID(
            speed_grid
        ),
        3,
        "Acceleration delay",
        app->acceleration_delay_scale
    );


    attach_setting(
        GTK_GRID(
            speed_grid
        ),
        4,
        "Accelerated maximum",
        app->accelerated_max_speed_scale
    );


    gtk_box_pack_start(
        GTK_BOX(
            settings_page
        ),
        speed_grid,
        FALSE,
        FALSE,
        0
    );


    /* Smoothing */

    gtk_box_pack_start(
        GTK_BOX(
            settings_page
        ),
        make_heading(
            "Smoothing"
        ),
        FALSE,
        FALSE,
        0
    );


    GtkWidget *smooth_grid =
        gtk_grid_new();


    gtk_grid_set_row_spacing(
        GTK_GRID(
            smooth_grid
        ),
        10
    );


    gtk_grid_set_column_spacing(
        GTK_GRID(
            smooth_grid
        ),
        16
    );


    app->velocity_scale =
        make_scale(
            0.010,
            0.080,
            0.002,
            app->config.velocity_smooth_time,
            3
        );


    gtk_widget_set_tooltip_text(
        app->velocity_scale,
        "How quickly scrolling reacts to changes in wheel speed. "
        "Higher values are smoother but add more lag."
    );


    app->single_notch_scale =
        make_scale(
            0.010,
            0.100,
            0.002,
            app->config.single_notch_time,
            3
        );


    gtk_widget_set_tooltip_text(
        app->single_notch_scale,
        "How long a single isolated wheel notch is spread out."
    );


    app->gesture_timeout_scale =
        make_scale(
            0.030,
            0.150,
            0.005,
            app->config.gesture_timeout,
            3
        );


    gtk_widget_set_tooltip_text(
        app->gesture_timeout_scale,
        "How long to wait after the final wheel notch before "
        "considering the physical gesture finished."
    );


    attach_setting(
        GTK_GRID(
            smooth_grid
        ),
        0,
        "Velocity smoothing",
        app->velocity_scale
    );


    attach_setting(
        GTK_GRID(
            smooth_grid
        ),
        1,
        "Single notch smoothing",
        app->single_notch_scale
    );


    attach_setting(
        GTK_GRID(
            smooth_grid
        ),
        2,
        "Gesture timeout",
        app->gesture_timeout_scale
    );


    gtk_box_pack_start(
        GTK_BOX(
            settings_page
        ),
        smooth_grid,
        FALSE,
        FALSE,
        0
    );


    GtkWidget *reset_button =
        gtk_button_new_with_label(
            "Reset tuning defaults"
        );


    gtk_widget_set_tooltip_text(
        reset_button,
        "Restore the tuning sliders to their defaults while keeping "
        "the selected mouse and application rules."
    );


    gtk_widget_set_halign(
        reset_button,
        GTK_ALIGN_CENTER
    );


    gtk_box_pack_end(
        GTK_BOX(
            settings_page
        ),
        reset_button,
        FALSE,
        FALSE,
        0
    );


    GtkWidget *settings_tab =
        gtk_label_new(
            "Settings"
        );


    gtk_notebook_append_page(
        GTK_NOTEBOOK(
            notebook
        ),
        settings_page,
        settings_tab
    );


    /* ========================================================
     * APPLICATIONS TAB
     * ========================================================
     */

    GtkWidget *apps_page =
        gtk_box_new(
            GTK_ORIENTATION_VERTICAL,
            16
        );


    gtk_container_set_border_width(
        GTK_CONTAINER(
            apps_page
        ),
        14
    );


    GtkWidget *apps_description =
        gtk_label_new(
            "Use a blacklist to disable kinetic scrolling in selected applications, "
            "or a whitelist to enable it only in selected applications."
        );


    gtk_label_set_line_wrap(
        GTK_LABEL(
            apps_description
        ),
        TRUE
    );


    gtk_label_set_xalign(
        GTK_LABEL(
            apps_description
        ),
        0.0
    );


    gtk_box_pack_start(
        GTK_BOX(
            apps_page
        ),
        apps_description,
        FALSE,
        FALSE,
        0
    );


    GtkWidget *mode_grid =
        gtk_grid_new();


    gtk_grid_set_column_spacing(
        GTK_GRID(
            mode_grid
        ),
        16
    );


    GtkWidget *mode_label =
        gtk_label_new(
            "Mode"
        );


    gtk_label_set_xalign(
        GTK_LABEL(
            mode_label
        ),
        0.0
    );


    app->app_mode_combo =
        gtk_combo_box_text_new();


    gtk_combo_box_text_append(
        GTK_COMBO_BOX_TEXT(
            app->app_mode_combo
        ),
        "blacklist",
        "Blacklist"
    );


    gtk_combo_box_text_append(
        GTK_COMBO_BOX_TEXT(
            app->app_mode_combo
        ),
        "whitelist",
        "Whitelist"
    );


    gtk_widget_set_tooltip_text(
        app->app_mode_combo,
        "Blacklist: kinetic scrolling works everywhere except listed apps.\n"
        "Whitelist: kinetic scrolling works only in listed apps."
    );


    gtk_grid_attach(
        GTK_GRID(
            mode_grid
        ),
        mode_label,
        0,
        0,
        1,
        1
    );


    gtk_grid_attach(
        GTK_GRID(
            mode_grid
        ),
        app->app_mode_combo,
        1,
        0,
        1,
        1
    );


    gtk_box_pack_start(
        GTK_BOX(
            apps_page
        ),
        mode_grid,
        FALSE,
        FALSE,
        0
    );


    gtk_box_pack_start(
        GTK_BOX(
            apps_page
        ),
        make_heading(
            "Applications"
        ),
        FALSE,
        FALSE,
        0
    );


    app->app_list =
        gtk_box_new(
            GTK_ORIENTATION_VERTICAL,
            6
        );


    GtkWidget *app_scroller =
        gtk_scrolled_window_new(
            NULL,
            NULL
        );


    gtk_scrolled_window_set_policy(
        GTK_SCROLLED_WINDOW(
            app_scroller
        ),
        GTK_POLICY_NEVER,
        GTK_POLICY_AUTOMATIC
    );


    gtk_widget_set_vexpand(
        app_scroller,
        TRUE
    );


    gtk_container_add(
        GTK_CONTAINER(
            app_scroller
        ),
        app->app_list
    );


    gtk_box_pack_start(
        GTK_BOX(
            apps_page
        ),
        app_scroller,
        TRUE,
        TRUE,
        0
    );


    GtkWidget *app_buttons =
        gtk_box_new(
            GTK_ORIENTATION_HORIZONTAL,
            8
        );


    gtk_widget_set_halign(
        app_buttons,
        GTK_ALIGN_CENTER
    );


    GtkWidget *pick_button =
        gtk_button_new_with_label(
            "Pick window"
        );


    GtkWidget *manual_button =
        gtk_button_new_with_label(
            "Add manually"
        );


    gtk_widget_set_tooltip_text(
        pick_button,
        "Click this, then click an application window to add its WM_CLASS."
    );


    gtk_widget_set_tooltip_text(
        manual_button,
        "Add an application by typing its X11 WM_CLASS."
    );


    gtk_box_pack_start(
        GTK_BOX(
            app_buttons
        ),
        pick_button,
        FALSE,
        FALSE,
        0
    );


    gtk_box_pack_start(
        GTK_BOX(
            app_buttons
        ),
        manual_button,
        FALSE,
        FALSE,
        0
    );


    gtk_box_pack_start(
        GTK_BOX(
            apps_page
        ),
        app_buttons,
        FALSE,
        FALSE,
        0
    );


    GtkWidget *apps_tab =
        gtk_label_new(
            "Applications"
        );


    gtk_notebook_append_page(
        GTK_NOTEBOOK(
            notebook
        ),
        apps_page,
        apps_tab
    );


    /* ========================================================
     * TEST AREA TAB
     * ========================================================
     */

    GtkWidget *test_page =
        gtk_box_new(
            GTK_ORIENTATION_VERTICAL,
            12
        );


    gtk_container_set_border_width(
        GTK_CONTAINER(
            test_page
        ),
        14
    );


    GtkWidget *test_description =
        gtk_label_new(
            "Use this area to test the current scrolling settings. "
            "Try slow wheel movement, quick flicks, and long inertial scrolls."
        );


    gtk_label_set_line_wrap(
        GTK_LABEL(
            test_description
        ),
        TRUE
    );


    gtk_label_set_xalign(
        GTK_LABEL(
            test_description
        ),
        0.0
    );


    gtk_box_pack_start(
        GTK_BOX(
            test_page
        ),
        test_description,
        FALSE,
        FALSE,
        0
    );


    GtkWidget *test_scroller =
        gtk_scrolled_window_new(
            NULL,
            NULL
        );


    gtk_scrolled_window_set_policy(
        GTK_SCROLLED_WINDOW(
            test_scroller
        ),
        GTK_POLICY_NEVER,
        GTK_POLICY_AUTOMATIC
    );


    gtk_widget_set_hexpand(
        test_scroller,
        TRUE
    );


    gtk_widget_set_vexpand(
        test_scroller,
        TRUE
    );


    GtkWidget *test_text =
        gtk_text_view_new();


    gtk_text_view_set_editable(
        GTK_TEXT_VIEW(
            test_text
        ),
        FALSE
    );


    gtk_text_view_set_cursor_visible(
        GTK_TEXT_VIEW(
            test_text
        ),
        FALSE
    );


    gtk_text_view_set_wrap_mode(
        GTK_TEXT_VIEW(
            test_text
        ),
        GTK_WRAP_WORD_CHAR
    );


    gtk_text_view_set_left_margin(
        GTK_TEXT_VIEW(
            test_text
        ),
        12
    );


    gtk_text_view_set_right_margin(
        GTK_TEXT_VIEW(
            test_text
        ),
        12
    );


    gtk_text_view_set_top_margin(
        GTK_TEXT_VIEW(
            test_text
        ),
        12
    );


    gtk_text_view_set_bottom_margin(
        GTK_TEXT_VIEW(
            test_text
        ),
        12
    );


    GtkTextBuffer *test_buffer =
        gtk_text_view_get_buffer(
            GTK_TEXT_VIEW(
                test_text
            )
        );


    const char *paragraph =
        "Lorem ipsum dolor sit amet, consectetur adipiscing elit. "
        "Sed do eiusmod tempor incididunt ut labore et dolore magna aliqua. "
        "Ut enim ad minim veniam, quis nostrud exercitation ullamco laboris "
        "nisi ut aliquip ex ea commodo consequat. Duis aute irure dolor in "
        "reprehenderit in voluptate velit esse cillum dolore eu fugiat nulla "
        "pariatur. Excepteur sint occaecat cupidatat non proident, sunt in culpa "
        "qui officia deserunt mollit anim id est laborum.\n\n";


    GString *lorem =
        g_string_new(
            ""
        );


    for (
        int i = 0;
        i < 40;
        i++
    ) {
        g_string_append(
            lorem,
            paragraph
        );
    }


    gtk_text_buffer_set_text(
        test_buffer,
        lorem->str,
        -1
    );


    g_string_free(
        lorem,
        TRUE
    );


    gtk_container_add(
        GTK_CONTAINER(
            test_scroller
        ),
        test_text
    );


    gtk_box_pack_start(
        GTK_BOX(
            test_page
        ),
        test_scroller,
        TRUE,
        TRUE,
        0
    );


    GtkWidget *test_tab =
        gtk_label_new(
            "Test Area"
        );


    gtk_notebook_append_page(
        GTK_NOTEBOOK(
            notebook
        ),
        test_page,
        test_tab
    );


    /* ========================================================
     * SIGNALS
     * ========================================================
     */

    GtkWidget *scales[] = {
        app->friction_scale,
        app->threshold_scale,
        app->stop_speed_scale,

        app->max_speed_scale,
        app->initial_speed_scale,
        app->acceleration_scale,
        app->acceleration_delay_scale,
        app->accelerated_max_speed_scale,

        app->velocity_scale,
        app->single_notch_scale,
        app->gesture_timeout_scale
    };


    for (
        unsigned int i = 0;
        i < sizeof(scales) / sizeof(scales[0]);
        i++
    ) {
        g_signal_connect(
            scales[i],
            "value-changed",
            G_CALLBACK(
                settings_changed
            ),
            app
        );
    }


    g_signal_connect(
        app->power_button,
        "clicked",
        G_CALLBACK(
            power_button_clicked
        ),
        app
    );


    g_signal_connect(
        app->device_combo,
        "changed",
        G_CALLBACK(
            device_changed
        ),
        app
    );


    g_signal_connect(
        app->app_mode_combo,
        "changed",
        G_CALLBACK(
            app_mode_changed
        ),
        app
    );


    g_signal_connect(
        pick_button,
        "clicked",
        G_CALLBACK(
            pick_window_clicked
        ),
        app
    );


    g_signal_connect(
        manual_button,
        "clicked",
        G_CALLBACK(
            manual_add_clicked
        ),
        app
    );


    g_signal_connect(
        reset_button,
        "clicked",
        G_CALLBACK(
            reset_clicked
        ),
        app
    );


    /* ========================================================
     * INITIALISE
     * ========================================================
     */

    app->loading =
        TRUE;


    populate_devices(
        app
    );


    gtk_combo_box_set_active_id(
        GTK_COMBO_BOX(
            app->app_mode_combo
        ),

        app->config.app_mode ==
            APP_MODE_WHITELIST
                ? "whitelist"
                : "blacklist"
    );


    app->loading =
        FALSE;


    /*
     * If populate_devices() selected a mouse automatically,
     * record it now.
     */
    const gchar *active_device =
        gtk_combo_box_get_active_id(
            GTK_COMBO_BOX(
                app->device_combo
            )
        );


    if (active_device) {
        snprintf(
            app->config.device_path,
            sizeof(app->config.device_path),
            "%s",
            active_device
        );
    }


    ensure_test_area_rule(
        app
    );


    save_config(
        app
    );


    refresh_app_list(
        app
    );


    if (
        kinetic_scroll_is_running()
    ) {
        set_ui_state(
            app,
            UI_STATE_ON
        );
    }
    else {
        set_ui_state(
            app,
            UI_STATE_OFF
        );
    }


    g_timeout_add(
        500,
        status_timer,
        app
    );


    gtk_widget_show_all(
        app->window
    );
}


/* ============================================================
 * MAIN
 * ============================================================
 */

int
main(
    int argc,
    char **argv
)
{
    /*
     * Set X11 application identity before GTK/GDK starts.
     *
     * This avoids deprecated gtk_window_set_wmclass().
     */
    g_set_prgname(
        "kinetic-scroll-ui"
    );


    gdk_set_program_class(
        UI_WM_CLASS
    );


    gtk_init(
        &argc,
        &argv
    );


    App app;

    memset(
        &app,
        0,
        sizeof(app)
    );


    const char *home =
        g_get_home_dir();


    if (!home)
        return EXIT_FAILURE;


    snprintf(
        app.config_path,
        sizeof(app.config_path),
        "%s/.config/kinetic-scroll/config.ini",
        home
    );


    config_defaults(
        &app.config
    );


    load_config(
        app.config_path,
        &app.config
    );


    app.ui_state =
        UI_STATE_OFF;


    app.start_child_pid =
        0;


    app.stop_child_pid =
        0;


    build_ui(
        &app
    );


    gtk_main();


    return EXIT_SUCCESS;
}
