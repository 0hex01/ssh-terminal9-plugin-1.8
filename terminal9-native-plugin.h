#ifndef TERMINAL9_NATIVE_PLUGIN_H
#define TERMINAL9_NATIVE_PLUGIN_H

#include <gtk/gtk.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TERMINAL9_NATIVE_PLUGIN_ABI_VERSION 1u
#define TERMINAL9_NATIVE_PLUGIN_ENTRY "terminal9_native_plugin_init_v1"

/* The selected module owns the application area; Terminal9 retains its chrome. */
typedef struct Terminal9NativeHostV1 {
    uint32_t abi_version;
    uint32_t struct_size;
    void (*set_window_title)(GtkWidget *window, const gchar *title);
    void (*close_window)(GtkWidget *window);
    /* Reuses a host menu with the same id, or adds a plugin menu if absent. */
    GtkWidget *(*add_menu)(GtkWidget *window, const gchar *id,
                           const gchar *label);
    void (*add_accelerator)(GtkWidget *window, GtkWidget *menu_item,
                            const gchar *accelerator);
    gchar *(*get_plugin_data_dir)(const gchar *plugin_id);
    void (*show_message)(GtkWidget *parent, const gchar *title,
                         const gchar *message);
} Terminal9NativeHostV1;

typedef struct Terminal9NativePluginV1 {
    uint32_t abi_version;
    uint32_t struct_size;
    const gchar *id;
    const gchar *name;
    /* Returned widget fills the window's content area until destroyed. */
    GtkWidget *(*create_window_widget)(const Terminal9NativeHostV1 *host,
                                       GtkWidget *window,
                                       const gchar *initial_target,
                                       gboolean private_mode,
                                       gpointer *instance_data,
                                       GError **error);
    void (*destroy_window_widget)(GtkWidget *widget, gpointer instance_data);
} Terminal9NativePluginV1;

typedef const Terminal9NativePluginV1 *(*Terminal9NativePluginInitV1)(
    const Terminal9NativeHostV1 *host);

#ifdef __cplusplus
}
#endif

#endif
