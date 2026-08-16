#define _GNU_SOURCE

#include <linux/input.h>
#include <linux/uinput.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>

#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define HIRES_PER_DETENT 120.0
#define POLL_MS 2
#define MAX_PACKET 16

#define MAX_APPS 64
#define MAX_CLASS_LEN 128

static volatile sig_atomic_t running = 1;


/* ============================================================
 * CONFIG
 * ============================================================
 */

typedef enum {
    APP_MODE_BLACKLIST,
    APP_MODE_WHITELIST
} AppMode;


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
} Config;


static void
config_defaults(Config *config)
{
    memset(config, 0, sizeof(*config));

    config->velocity_smooth_time = 0.040;
    config->single_notch_time    = 0.050;
    config->gesture_timeout      = 0.085;

    config->friction             = 5.0;
    config->momentum_threshold   = 6.0;
    config->stop_speed           = 0.20;

    config->max_speed            = 50.0;
    config->initial_speed        = 5.0;
    config->acceleration         = 20.0;
    config->acceleration_delay   = 0.400;
    config->accelerated_max_speed = 100.0;

    config->app_mode             = APP_MODE_BLACKLIST;
}


/* ============================================================
 * HELPERS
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

    char *end = str + strlen(str);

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

    *end = '\0';

    return str;
}


static double
parse_config_double(const char *text)
{
    static locale_t c_numeric_locale = (locale_t)0;

    if (c_numeric_locale == (locale_t)0) {
        c_numeric_locale =
            newlocale(
                LC_NUMERIC_MASK,
                "C",
                (locale_t)0
            );
    }

    if (c_numeric_locale != (locale_t)0) {
        return strtod_l(
            text,
            NULL,
            c_numeric_locale
        );
    }

    return strtod(text, NULL);
}


static void
parse_app_list(
    Config *config,
    const char *value
)
{
    config->app_count = 0;

    char buffer[2048];

    snprintf(
        buffer,
        sizeof(buffer),
        "%s",
        value
    );

    char *saveptr = NULL;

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
        char *name = trim(token);

        if (*name) {
            snprintf(
                config->apps[config->app_count],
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
 * LOAD CONFIG
 * ============================================================
 */

static int
load_config(
    const char *path,
    Config *config
)
{
    FILE *file = fopen(path, "r");

    if (!file)
        return -1;

    Config result;
    config_defaults(&result);

    char line[2048];
    char section[128] = "";

    int saw_new_apps_section = 0;

    while (
        fgets(
            line,
            sizeof(line),
            file
        )
    ) {
        char *text = trim(line);

        if (
            !*text ||
            *text == '#' ||
            *text == ';'
        ) {
            continue;
        }

        if (*text == '[') {
            char *close = strchr(text, ']');

            if (!close)
                continue;

            *close = '\0';

            snprintf(
                section,
                sizeof(section),
                "%s",
                text + 1
            );

            continue;
        }

        char *equals = strchr(text, '=');

        if (!equals)
            continue;

        *equals = '\0';

        char *key = trim(text);
        char *value = trim(equals + 1);

        double number =
            parse_config_double(value);


        if (
            strcmp(section, "smoothing") == 0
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
            strcmp(section, "momentum") == 0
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
            strcmp(section, "speed") == 0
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
            strcmp(section, "apps") == 0
        ) {
            saw_new_apps_section = 1;

            if (
                strcmp(
                    key,
                    "mode"
                ) == 0
            ) {
                if (
                    strcasecmp(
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
         * Backward compatibility:
         *
         * [exclude]
         * apps=xfce4-panel,Nemo
         *
         * becomes blacklist mode.
         */
        else if (
            strcmp(section, "exclude") == 0 &&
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

    fclose(file);


    /* sanity */

    if (
        result.velocity_smooth_time <= 0.001
    ) {
        result.velocity_smooth_time = 0.001;
    }

    if (
        result.single_notch_time <= 0.001
    ) {
        result.single_notch_time = 0.001;
    }

    if (
        result.gesture_timeout <= 0.001
    ) {
        result.gesture_timeout = 0.001;
    }

    if (result.friction < 0.0)
        result.friction = 0.0;

    if (result.momentum_threshold < 0.0)
        result.momentum_threshold = 0.0;

    if (result.stop_speed < 0.0)
        result.stop_speed = 0.0;

    if (result.max_speed < 1.0)
        result.max_speed = 1.0;

    if (result.initial_speed < 0.0)
        result.initial_speed = 0.0;

    if (result.acceleration < 0.0)
        result.acceleration = 0.0;

    if (result.acceleration_delay < 0.0)
        result.acceleration_delay = 0.0;

    if (result.accelerated_max_speed < result.max_speed)
        result.accelerated_max_speed = result.max_speed;


    *config = result;

    return 0;
}


static void
print_config(
    const Config *config
)
{
    printf(
        "Config:\n"
        "  velocity smoothing: %.3f\n"
        "  single notch:       %.3f\n"
        "  gesture timeout:    %.3f\n"
        "  friction:           %.2f\n"
        "  flick threshold:    %.2f\n"
        "  stop speed:         %.2f\n"
        "  max speed:          %.2f\n"
        "  initial speed:      %.2f\n"
        "  acceleration:       %.2f\n"
        "  acceleration delay: %.3f\n"
        "  accelerated max:    %.2f\n"
        "  app mode:           %s\n"
        "  app list:",

        config->velocity_smooth_time,
        config->single_notch_time,
        config->gesture_timeout,

        config->friction,
        config->momentum_threshold,
        config->stop_speed,

        config->max_speed,
        config->initial_speed,
        config->acceleration,
        config->acceleration_delay,
        config->accelerated_max_speed,

        config->app_mode == APP_MODE_WHITELIST
            ? "whitelist"
            : "blacklist"
    );

    if (
        config->app_count == 0
    ) {
        printf(" none");
    }

    for (
        int i = 0;
        i < config->app_count;
        i++
    ) {
        printf(
            " %s",
            config->apps[i]
        );
    }

    printf("\n\n");
}


/* ============================================================
 * X11 WINDOW DETECTION
 * ============================================================
 */

static Window
window_under_pointer(
    Display *display
)
{
    Window root =
        DefaultRootWindow(display);

    Window root_return;
    Window child_return;

    int root_x;
    int root_y;
    int win_x;
    int win_y;

    unsigned int mask;

    if (
        !XQueryPointer(
            display,
            root,
            &root_return,
            &child_return,
            &root_x,
            &root_y,
            &win_x,
            &win_y,
            &mask
        )
    ) {
        return None;
    }

    if (
        child_return == None
    ) {
        return root;
    }

    Window current =
        child_return;

    while (1) {
        Window next_child;

        if (
            !XQueryPointer(
                display,
                current,
                &root_return,
                &next_child,
                &root_x,
                &root_y,
                &win_x,
                &win_y,
                &mask
            )
        ) {
            break;
        }

        if (
            next_child == None
        ) {
            break;
        }

        current =
            next_child;
    }

    return current;
}


static int
class_matches_app_list(
    const Config *config,
    const char *res_name,
    const char *res_class
)
{
    for (
        int i = 0;
        i < config->app_count;
        i++
    ) {
        const char *listed =
            config->apps[i];

        if (
            res_name &&
            *res_name &&
            strcasecmp(
                listed,
                res_name
            ) == 0
        ) {
            return 1;
        }

        if (
            res_class &&
            *res_class &&
            strcasecmp(
                listed,
                res_class
            ) == 0
        ) {
            return 1;
        }
    }

    return 0;
}


/*
 * Checks the whole X11 ancestry beneath the cursor.
 *
 * This is useful for embedded controls/panel plugins where
 * the deepest child may not be the application client itself.
 */
static int
pointer_matches_app_list(
    Display *display,
    const Config *config
)
{
    if (
        config->app_count == 0
    ) {
        return 0;
    }

    Window window =
        window_under_pointer(
            display
        );

    if (
        window == None
    ) {
        return 0;
    }

    Window root =
        DefaultRootWindow(
            display
        );

    while (
        window != None
    ) {
        XClassHint hint;

        memset(
            &hint,
            0,
            sizeof(hint)
        );

        if (
            XGetClassHint(
                display,
                window,
                &hint
            )
        ) {
            int matched =
                class_matches_app_list(
                    config,
                    hint.res_name,
                    hint.res_class
                );

            if (hint.res_name)
                XFree(hint.res_name);

            if (hint.res_class)
                XFree(hint.res_class);

            if (matched)
                return 1;
        }

        if (
            window == root
        ) {
            break;
        }

        Window root_return;
        Window parent_return;

        Window *children = NULL;
        unsigned int child_count = 0;

        if (
            !XQueryTree(
                display,
                window,
                &root_return,
                &parent_return,
                &children,
                &child_count
            )
        ) {
            break;
        }

        if (children)
            XFree(children);

        if (
            parent_return == None ||
            parent_return == window
        ) {
            break;
        }

        window =
            parent_return;
    }

    return 0;
}


/*
 * Final policy decision.
 *
 * Blacklist:
 *     listed     -> normal wheel
 *     not listed -> kinetic
 *
 * Whitelist:
 *     listed     -> kinetic
 *     not listed -> normal wheel
 */
static int
pointer_should_use_kinetic(
    Display *display,
    const Config *config
)
{
    int listed =
        pointer_matches_app_list(
            display,
            config
        );

    if (
        config->app_mode ==
        APP_MODE_WHITELIST
    ) {
        return listed;
    }

    return !listed;
}


/* ============================================================
 * TIME / SIGNALS
 * ============================================================
 */

static double
now_seconds(void)
{
    struct timespec ts;

    clock_gettime(
        CLOCK_MONOTONIC,
        &ts
    );

    return
        (double)ts.tv_sec +
        (double)ts.tv_nsec /
        1000000000.0;
}


static void
handle_signal(int sig)
{
    (void)sig;

    running = 0;
}


/* ============================================================
 * UINPUT
 * ============================================================
 */

static int
emit_event(
    int fd,
    unsigned short type,
    unsigned short code,
    int value
)
{
    struct input_event ev;

    memset(
        &ev,
        0,
        sizeof(ev)
    );

    ev.type = type;
    ev.code = code;
    ev.value = value;

    ssize_t written =
        write(
            fd,
            &ev,
            sizeof(ev)
        );

    return
        written == (ssize_t)sizeof(ev)
        ? 0
        : -1;
}


static int
forward_event(
    int fd,
    const struct input_event *ev
)
{
    ssize_t written =
        write(
            fd,
            ev,
            sizeof(*ev)
        );

    if (
        written !=
        (ssize_t)sizeof(*ev)
    ) {
        fprintf(
            stderr,
            "Failed forwarding input event: %s\n",
            strerror(errno)
        );

        return -1;
    }

    return 0;
}


static int
emit_sync(int fd)
{
    return emit_event(
        fd,
        EV_SYN,
        SYN_REPORT,
        0
    );
}


static int
emit_hires_scroll(
    int fd,
    int value
)
{
    if (!value)
        return 0;

    if (
        emit_event(
            fd,
            EV_REL,
            REL_WHEEL_HI_RES,
            value
        ) < 0
    ) {
        return -1;
    }

    return emit_sync(fd);
}


/* ============================================================
 * VIRTUAL MOUSE
 * ============================================================
 */

static int
create_virtual_mouse(void)
{
    int fd =
        open(
            "/dev/uinput",
            O_WRONLY |
            O_NONBLOCK
        );

    if (fd < 0)
        return -1;


    if (
        ioctl(
            fd,
            UI_SET_EVBIT,
            EV_KEY
        ) < 0
    )
        goto error;

    if (
        ioctl(
            fd,
            UI_SET_EVBIT,
            EV_REL
        ) < 0
    )
        goto error;


    ioctl(fd, UI_SET_RELBIT, REL_X);
    ioctl(fd, UI_SET_RELBIT, REL_Y);

    ioctl(fd, UI_SET_RELBIT, REL_WHEEL);
    ioctl(fd, UI_SET_RELBIT, REL_WHEEL_HI_RES);

    ioctl(fd, UI_SET_RELBIT, REL_HWHEEL);

#ifdef REL_HWHEEL_HI_RES
    ioctl(fd, UI_SET_RELBIT, REL_HWHEEL_HI_RES);
#endif

    ioctl(fd, UI_SET_KEYBIT, BTN_LEFT);
    ioctl(fd, UI_SET_KEYBIT, BTN_RIGHT);
    ioctl(fd, UI_SET_KEYBIT, BTN_MIDDLE);

    ioctl(fd, UI_SET_KEYBIT, BTN_SIDE);
    ioctl(fd, UI_SET_KEYBIT, BTN_EXTRA);
    ioctl(fd, UI_SET_KEYBIT, BTN_FORWARD);
    ioctl(fd, UI_SET_KEYBIT, BTN_BACK);

#ifdef BTN_TASK
    ioctl(fd, UI_SET_KEYBIT, BTN_TASK);
#endif

#ifdef INPUT_PROP_POINTER
    ioctl(
        fd,
        UI_SET_PROPBIT,
        INPUT_PROP_POINTER
    );
#endif


    struct uinput_setup setup;

    memset(
        &setup,
        0,
        sizeof(setup)
    );

    snprintf(
        setup.name,
        UINPUT_MAX_NAME_SIZE,
        "Kinetic Scroll Virtual Mouse"
    );

    setup.id.bustype = BUS_VIRTUAL;
    setup.id.vendor  = 0x1234;
    setup.id.product = 0x5678;
    setup.id.version = 1;


    if (
        ioctl(
            fd,
            UI_DEV_SETUP,
            &setup
        ) < 0
    )
        goto error;

    if (
        ioctl(
            fd,
            UI_DEV_CREATE
        ) < 0
    )
        goto error;


    usleep(500000);

    return fd;


error:

    close(fd);

    return -1;
}


/* ============================================================
 * CONFIG PATH / MTIME
 * ============================================================
 */

static int
get_config_path(
    char *buffer,
    size_t size
)
{
    const char *home =
        getenv("HOME");

    if (!home)
        return -1;

    snprintf(
        buffer,
        size,
        "%s/.config/kinetic-scroll/config.ini",
        home
    );

    return 0;
}


static int
mtime_changed(
    const struct timespec *old_time,
    const struct timespec *new_time
)
{
    return
        old_time->tv_sec !=
            new_time->tv_sec
        ||
        old_time->tv_nsec !=
            new_time->tv_nsec;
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
    if (
        argc != 2
    ) {
        fprintf(
            stderr,
            "Usage: %s /dev/input/eventN\n",
            argv[0]
        );

        return EXIT_FAILURE;
    }


    signal(SIGINT, handle_signal);
    signal(SIGTERM, handle_signal);


    Display *display =
        XOpenDisplay(NULL);

    if (!display) {
        fprintf(
            stderr,
            "Could not open X11 display.\n"
        );

        return EXIT_FAILURE;
    }


    Config config;
    config_defaults(&config);


    char config_path[1024];

    if (
        get_config_path(
            config_path,
            sizeof(config_path)
        ) < 0
    ) {
        XCloseDisplay(display);
        return EXIT_FAILURE;
    }


    struct stat config_stat;

    struct timespec config_mtime = {
        .tv_sec = 0,
        .tv_nsec = 0
    };


    if (
        load_config(
            config_path,
            &config
        ) == 0
    ) {
        printf(
            "Loaded %s\n",
            config_path
        );

        if (
            stat(
                config_path,
                &config_stat
            ) == 0
        ) {
            config_mtime =
                config_stat.st_mtim;
        }
    }
    else {
        printf(
            "Config not found; using defaults.\n"
        );
    }


    print_config(&config);


    const char *device = argv[1];


    int physical_fd =
        open(
            device,
            O_RDONLY |
            O_NONBLOCK
        );

    if (
        physical_fd < 0
    ) {
        fprintf(
            stderr,
            "Could not open %s: %s\n",
            device,
            strerror(errno)
        );

        XCloseDisplay(display);

        return EXIT_FAILURE;
    }


    int virtual_fd =
        create_virtual_mouse();

    if (
        virtual_fd < 0
    ) {
        close(physical_fd);
        XCloseDisplay(display);

        return EXIT_FAILURE;
    }


    if (
        ioctl(
            physical_fd,
            EVIOCGRAB,
            1
        ) < 0
    ) {
        fprintf(
            stderr,
            "Could not grab %s: %s\n",
            device,
            strerror(errno)
        );

        ioctl(
            virtual_fd,
            UI_DEV_DESTROY
        );

        close(virtual_fd);
        close(physical_fd);

        XCloseDisplay(display);

        return EXIT_FAILURE;
    }


    printf(
        "Physical mouse grabbed: %s\n",
        device
    );

    printf(
        "Press Ctrl+C to stop.\n\n"
    );


    struct pollfd pfd = {
        .fd = physical_fd,
        .events = POLLIN
    };


    double target_velocity = 0.0;
    double output_velocity = 0.0;
    double output_accumulator = 0.0;

    double isolated_notch_remaining = 0.0;

    double previous_detent_time = 0.0;
    double last_detent_time = 0.0;

    int gesture_detents = 0;
    int physical_scrolling = 0;

    double previous_loop =
        now_seconds();

    double last_config_check =
        previous_loop;

    int bypass_wheel_frame = 0;

    /*
     * X11 child window where the current kinetic gesture began.
     *
     * uinput wheel events always follow the real pointer, so we cannot
     * truly deliver high-resolution momentum to an old target. Instead,
     * once the physical wheel gesture has ended, we cancel any remaining
     * smoothed/momentum output if the pointer has left this window.
     */
    Window gesture_target = None;

    /*
     * Sustained high-speed wheel input can build speed beyond the normal
     * max_speed ceiling. This timer starts only while physical input stays
     * near the normal maximum.
     */
    double acceleration_start_time = 0.0;
    double acceleration_last_detent_time = 0.0;
    double acceleration_bonus = 0.0;
    int acceleration_direction = 0;


    while (
        running
    ) {
        int poll_result =
            poll(
                &pfd,
                1,
                POLL_MS
            );


        double now =
            now_seconds();


        /* config reload */

        if (
            now -
            last_config_check >=
            0.25
        ) {
            last_config_check = now;

            if (
                stat(
                    config_path,
                    &config_stat
                ) == 0
                &&
                mtime_changed(
                    &config_mtime,
                    &config_stat.st_mtim
                )
            ) {
                Config new_config;

                if (
                    load_config(
                        config_path,
                        &new_config
                    ) == 0
                ) {
                    config =
                        new_config;

                    config_mtime =
                        config_stat.st_mtim;

                    printf(
                        "\nConfig reloaded.\n"
                    );

                    print_config(
                        &config
                    );
                }
            }
        }


        /* physical input */

        if (
            poll_result > 0 &&
            (
                pfd.revents &
                POLLIN
            )
        ) {
            struct input_event events[64];

            ssize_t bytes;


            while (
                (
                    bytes =
                        read(
                            physical_fd,
                            events,
                            sizeof(events)
                        )
                ) > 0
            ) {
                size_t count =
                    (size_t)bytes /
                    sizeof(struct input_event);


                for (
                    size_t i = 0;
                    i < count;
                    i++
                ) {
                    struct input_event *ev =
                        &events[i];


                    if (
                        ev->type == EV_REL &&
                        ev->code == REL_WHEEL &&
                        ev->value != 0
                    ) {
                        int use_kinetic =
                            pointer_should_use_kinetic(
                                display,
                                &config
                            );

                        bypass_wheel_frame =
                            !use_kinetic;


                        /*
                         * Normal wheel path.
                         */
                        if (
                            bypass_wheel_frame
                        ) {
                            target_velocity = 0.0;
                            output_velocity = 0.0;
                            output_accumulator = 0.0;

                            isolated_notch_remaining = 0.0;

                            gesture_detents = 0;
                            physical_scrolling = 0;

                            previous_detent_time = 0.0;
                            last_detent_time = 0.0;

                            gesture_target = None;
                            acceleration_start_time = 0.0;
                            acceleration_last_detent_time = 0.0;
                            acceleration_bonus = 0.0;
                            acceleration_direction = 0;


                            if (
                                forward_event(
                                    virtual_fd,
                                    ev
                                ) < 0
                            ) {
                                running = 0;
                                break;
                            }

                            continue;
                        }


                        /*
                         * Kinetic path.
                         */

                        double t =
                            now_seconds();

                        int direction =
                            ev->value > 0
                            ? +1
                            : -1;

                        int magnitude =
                            abs(ev->value);

                        double interval = 0.0;

                        if (
                            previous_detent_time >
                            0.0
                        ) {
                            interval =
                                t -
                                previous_detent_time;
                        }


                        /*
                         * Acceleration has its own continuity window. It is kept
                         * deliberately separate from the short kinetic gesture
                         * timeout, because ordinary mouse-wheel detents can easily
                         * be far enough apart to be classified as separate kinetic
                         * gestures while still clearly being one sustained spin by
                         * the user.
                         */
                        double acceleration_interval = 0.0;

                        if (
                            acceleration_last_detent_time > 0.0
                        ) {
                            acceleration_interval =
                                t - acceleration_last_detent_time;
                        }

                        double acceleration_session_timeout =
                            config.gesture_timeout * 6.0;

                        if (
                            acceleration_session_timeout < 0.750
                        ) {
                            acceleration_session_timeout = 0.750;
                        }

                        int acceleration_continues =
                            config.acceleration > 0.0 &&
                            acceleration_start_time > 0.0 &&
                            acceleration_direction == direction &&
                            acceleration_interval > 0.0 &&
                            acceleration_interval <=
                                acceleration_session_timeout;

                        if (
                            !acceleration_continues
                        ) {
                            acceleration_start_time = t;
                            acceleration_bonus = 0.0;
                            acceleration_direction = direction;
                        }
                        else {
                            double held_time =
                                t - acceleration_start_time;

                            if (
                                held_time >= config.acceleration_delay
                            ) {
                                acceleration_bonus +=
                                    config.acceleration *
                                    acceleration_interval;

                                if (
                                    acceleration_bonus >
                                    config.accelerated_max_speed
                                ) {
                                    acceleration_bonus =
                                        config.accelerated_max_speed;
                                }
                            }
                        }

                        acceleration_last_detent_time = t;

                        if (
                            interval <= 0.0 ||
                            interval >
                                config.gesture_timeout *
                                3.0
                        ) {
                            /*
                             * New gesture: remember the exact deepest X11
                             * child currently under the pointer. The target
                             * remains associated with this gesture until its
                             * smoothed output/momentum is finished.
                             */
                            gesture_target =
                                window_under_pointer(
                                    display
                                );

                            gesture_detents =
                                magnitude;

                            physical_scrolling =
                                1;

                            isolated_notch_remaining +=
                                direction *
                                magnitude *
                                HIRES_PER_DETENT;

                            double new_gesture_speed =
                                config.initial_speed +
                                acceleration_bonus;

                            if (
                                new_gesture_speed >
                                config.accelerated_max_speed
                            ) {
                                new_gesture_speed =
                                    config.accelerated_max_speed;
                            }

                            target_velocity =
                                direction *
                                new_gesture_speed;
                        }
                        else {
                            gesture_detents +=
                                magnitude;

                            physical_scrolling =
                                1;


                            double raw_measured_speed =
                                (double)magnitude /
                                interval;

                            double measured_speed =
                                raw_measured_speed;

                            /*
                             * The physical component is still limited by max_speed;
                             * acceleration_bonus is the extra velocity earned by
                             * sustained same-direction wheel activity.
                             */
                            if (
                                measured_speed > config.max_speed
                            ) {
                                measured_speed =
                                    config.max_speed;
                            }

                            measured_speed +=
                                acceleration_bonus;

                            if (
                                measured_speed >
                                config.accelerated_max_speed
                            ) {
                                measured_speed =
                                    config.accelerated_max_speed;
                            }

                            double measured_velocity =
                                direction *
                                measured_speed;


                            if (
                                (
                                    target_velocity > 0.0 &&
                                    measured_velocity < 0.0
                                )
                                ||
                                (
                                    target_velocity < 0.0 &&
                                    measured_velocity > 0.0
                                )
                            ) {
                                output_velocity = 0.0;
                                output_accumulator = 0.0;
                                acceleration_start_time = 0.0;
                                acceleration_last_detent_time = 0.0;
                            acceleration_bonus = 0.0;
                            acceleration_direction = 0;
                            }


                            target_velocity =
                                measured_velocity;


                            if (
                                gesture_detents >= 2
                            ) {
                                isolated_notch_remaining =
                                    0.0;
                            }
                        }


                        previous_detent_time =
                            t;

                        last_detent_time =
                            t;

                        continue;
                    }


                    /*
                     * Physical high-res partner.
                     */
                    if (
                        ev->type == EV_REL &&
                        ev->code ==
                            REL_WHEEL_HI_RES
                    ) {
                        if (
                            bypass_wheel_frame
                        ) {
                            if (
                                forward_event(
                                    virtual_fd,
                                    ev
                                ) < 0
                            ) {
                                running = 0;
                                break;
                            }
                        }

                        continue;
                    }


                    if (
                        ev->type == EV_SYN &&
                        ev->code == SYN_REPORT
                    ) {
                        if (
                            forward_event(
                                virtual_fd,
                                ev
                            ) < 0
                        ) {
                            running = 0;
                            break;
                        }

                        bypass_wheel_frame = 0;

                        continue;
                    }


                    if (
                        forward_event(
                            virtual_fd,
                            ev
                        ) < 0
                    ) {
                        running = 0;
                        break;
                    }
                }
            }
        }


        /* timing */

        now =
            now_seconds();

        double dt =
            now -
            previous_loop;

        previous_loop =
            now;

        if (
            dt > 0.050
        ) {
            dt = 0.050;
        }


        if (
            physical_scrolling &&
            last_detent_time > 0.0 &&
            now -
                last_detent_time >
                config.gesture_timeout
        ) {
            physical_scrolling = 0;
        }


        /*
         * TARGET LOCK FALLBACK
         *
         * The virtual uinput mouse cannot direct REL_WHEEL_HI_RES to an
         * arbitrary old X11 window: its events always go to whatever the
         * real pointer is currently over. To prevent a finished flick from
         * suddenly continuing in another pane/window, cancel the remaining
         * smoothed output as soon as the pointer leaves the window where the
         * gesture began.
         *
         * We deliberately perform this only after the physical wheel gesture
         * has ended. While the user is still actively turning the wheel, it
         * retains normal mouse-over behaviour.
         */
        if (
            !physical_scrolling &&
            gesture_detents > 0 &&
            gesture_target != None
        ) {
            Window current_target =
                window_under_pointer(
                    display
                );

            if (
                current_target != gesture_target
            ) {
                target_velocity = 0.0;
                output_velocity = 0.0;
                output_accumulator = 0.0;

                isolated_notch_remaining = 0.0;

                gesture_detents = 0;

                previous_detent_time = 0.0;
                last_detent_time = 0.0;

                gesture_target = None;
                acceleration_start_time = 0.0;
                acceleration_last_detent_time = 0.0;
                            acceleration_bonus = 0.0;
                            acceleration_direction = 0;
            }
        }


        /* isolated notch */

        if (
            gesture_detents <= 1 &&
            fabs(
                isolated_notch_remaining
            ) > 0.001
        ) {
            double alpha =
                1.0 -
                exp(
                    -dt /
                    config.single_notch_time
                );

            double amount =
                isolated_notch_remaining *
                alpha;

            isolated_notch_remaining -=
                amount;

            output_accumulator +=
                amount;

            if (
                fabs(
                    isolated_notch_remaining
                ) < 0.05
            ) {
                isolated_notch_remaining =
                    0.0;
            }
        }


        /*
         * An isolated notch has no momentum phase. Once its smoothed
         * remainder is gone and the physical gesture is over, release the
         * locked target so the next wheel action can choose a new one.
         */
        if (
            !physical_scrolling &&
            gesture_detents == 1 &&
            fabs(
                isolated_notch_remaining
            ) <= 0.001
        ) {
            gesture_detents = 0;

            previous_detent_time = 0.0;
            last_detent_time = 0.0;

            gesture_target = None;
            acceleration_start_time = 0.0;
            acceleration_last_detent_time = 0.0;
                            acceleration_bonus = 0.0;
                            acceleration_direction = 0;
        }


        /* continuous kinetic mode */

        if (
            gesture_detents >= 2
        ) {
            if (
                physical_scrolling
            ) {
                double alpha =
                    1.0 -
                    exp(
                        -dt /
                        config.velocity_smooth_time
                    );

                output_velocity +=
                    (
                        target_velocity -
                        output_velocity
                    ) *
                    alpha;
            }
            else {
                if (
                    fabs(
                        output_velocity
                    ) >=
                        config.momentum_threshold
                ) {
                    output_velocity *=
                        exp(
                            -config.friction *
                            dt
                        );
                }
                else {
                    double alpha =
                        1.0 -
                        exp(
                            -dt /
                            0.025
                        );

                    output_velocity +=
                        (
                            -output_velocity
                        ) *
                        alpha;
                }

                target_velocity =
                    output_velocity;
            }


            output_accumulator +=
                output_velocity *
                HIRES_PER_DETENT *
                dt;


            if (
                !physical_scrolling &&
                fabs(
                    output_velocity
                ) <
                    config.stop_speed
            ) {
                output_velocity = 0.0;
                target_velocity = 0.0;

                gesture_detents = 0;

                previous_detent_time = 0.0;
                last_detent_time = 0.0;

                gesture_target = None;
                acceleration_start_time = 0.0;
                acceleration_last_detent_time = 0.0;
                            acceleration_bonus = 0.0;
                            acceleration_direction = 0;
            }
        }


        /* emit high-res */

        int output = 0;

        if (
            output_accumulator >= 1.0
        ) {
            output =
                (int)floor(
                    output_accumulator
                );
        }
        else if (
            output_accumulator <= -1.0
        ) {
            output =
                (int)ceil(
                    output_accumulator
                );
        }


        if (output > MAX_PACKET)
            output = MAX_PACKET;

        if (output < -MAX_PACKET)
            output = -MAX_PACKET;


        if (
            output != 0
        ) {
            output_accumulator -=
                output;

            if (
                emit_hires_scroll(
                    virtual_fd,
                    output
                ) < 0
            ) {
                running = 0;
            }
        }
    }


    ioctl(
        physical_fd,
        EVIOCGRAB,
        0
    );

    ioctl(
        virtual_fd,
        UI_DEV_DESTROY
    );

    close(virtual_fd);
    close(physical_fd);

    XCloseDisplay(display);

    return EXIT_SUCCESS;
}

