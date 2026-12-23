// ssh-terminal9-plugin - PuTTY-style terminal client for Terminal9.
// Implements Terminal9NativePluginV1 (see terminal9-native-plugin.h)
// and also builds as a standalone app via -DSSH_TERMINAL_STANDALONE.
//
// Session configuration mirrors the PuTTY 0.83 config box (config.c in
// the PuTTY source). Where PuTTY does something internally, this plugin
// delegates to the equivalent system facility: OpenSSH `-o` options for
// the SSH subtree, `socat` for serial/rlogin/supdup, `nc`/`socat` for
// proxies, and the VTE widget for terminal-emulation features.

#include <gtk/gtk.h>
#include <vte/vte.h>
#include <glib/gstdio.h>
#include <gio/gunixsocketaddress.h>
#include <netdb.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <fnmatch.h>
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>
#include <arpa/inet.h>
#include <vector>
#include <string>
#include <map>
#include <algorithm>
#include "terminal9-native-plugin.h"
#include "terminal9-window-controls.h"

#ifdef SSH_TERMINAL_STANDALONE
static int standalone_app_quit = 0;
#endif

// ------------------------------------------------------------- protocols
enum {
    PROTO_SSH, PROTO_TELNET, PROTO_RLOGIN, PROTO_RAW, PROTO_SERIAL,
    PROTO_SUPDUP
};
// Close-on-exit (FORCE_ON/FORCE_OFF/AUTO in putty.h)
enum { CLOSE_ALWAYS, CLOSE_NEVER, CLOSE_CLEAN };
// Bell actions (BELL_* in putty.h)
enum { BELL_DISABLED, BELL_DEFAULT, BELL_VISUAL };
// Cursor types
enum { CURSOR_BLOCK, CURSOR_UNDERLINE, CURSOR_IBEAM };
// Function key modes (FUNKY_* in putty.h)
enum { FUNKY_TILDE, FUNKY_LINUX, FUNKY_XTERM, FUNKY_VT400, FUNKY_VT100P,
       FUNKY_SCO, FUNKY_XTERM_216 };
// Shift/Ctrl/Alt arrow handling (SHARROW_* in putty.h)
enum { SHARROW_APPLICATION, SHARROW_BITMAP };
// Yes/No/Auto (FORCE_OFF/AUTO/FORCE_ON in putty.h)
enum { TRI_OFF, TRI_AUTO, TRI_ON };
// Proxy types
enum { PROXY_NONE, PROXY_SOCKS4, PROXY_SOCKS5, PROXY_HTTP, PROXY_TELNET,
       PROXY_LOCAL };
// Address family (ADDRTYPE_* in putty.h)
enum { ADDR_AUTO, ADDR_IPV4, ADDR_IPV6 };
// Session logging types (LGTYP_* in putty.h)
enum { LOG_NONE, LOG_PRINTABLE, LOG_ALL, LOG_PACKETS, LOG_SSHRAW };
enum { LOG_OVR, LOG_APN, LOG_ASK };
// X11 auth
enum { X11_MIT, X11_XDM };
// Serial parity / flow (SER_PAR_* / SER_FLOW_* in putty.h)
enum { PAR_NONE, PAR_ODD, PAR_EVEN, PAR_MARK, PAR_SPACE };
enum { FLOW_NONE, FLOW_XONXOFF, FLOW_RTSCTS, FLOW_DSRDTR };
// SUPDUP character set
enum { SUP_ASCII, SUP_ITS, SUP_WAITS };
// Bold style
enum { BOLD_FONT, BOLD_COLOUR, BOLD_BOTH };

struct TunnelRule {
    char kind = 'L';
    std::string source;
    std::string destination;
};

struct Settings {
    // Session
    std::string host;
    int port = 22;
    int proto = PROTO_SSH;
    std::string name;
    int close_on_exit = CLOSE_CLEAN;
    // Session/Logging
    int log_type = LOG_NONE;
    std::string log_file;
    int log_exists = LOG_ASK;
    bool log_flush = false;
    bool log_header = true;
    bool log_omit_pass = true;
    bool log_omit_data = false;
    // Terminal
    bool wrap_mode = true;
    bool dec_om = false;
    bool lfhascr = false, crhaslf = false;
    bool bce = true;
    bool blinktext = true;
    std::string answerback = "PuTTY";
    int local_echo = TRI_AUTO;
    int local_edit = TRI_AUTO;
    // Terminal/Keyboard
    bool bksp_is_delete = true;
    bool rxvt_homeend = false;
    int funky_type = FUNKY_TILDE;
    int sharrow_type = SHARROW_APPLICATION;
    bool app_cursor = false;
    int keypad_mode = 0;            // 0 normal, 1 application, 2 nethack
    // Terminal/Bell
    int beep = BELL_DEFAULT;
    bool bellovl = false;
    int bellovl_n = 5;
    int bellovl_t = 2;
    int bellovl_s = 5;
    // Terminal/Features
    bool no_applic_c = false, no_applic_k = false, no_mouse_rep = false;
    bool no_remote_resize = false, no_alt_screen = false;
    bool no_remote_wintitle = false;
    int remote_qtitle = TRI_ON;
    bool no_remote_clearscroll = false, no_dbackspace = false;
    bool no_remote_charset = false;
    bool no_arabicshaping = false, no_bidi = false;
    bool no_bracketed_paste = false;
    // Window
    int cols = 80, rows = 24;
    int scrollback = 10000;
    bool scrollbar = false;
    bool scroll_on_key = true, scroll_on_disp = false;
    bool erase_to_scrollback = false;
    // Window/Appearance
    std::string font;
    int cursor = CURSOR_BLOCK;
    bool cursor_blink = true;
    bool hide_mouseptr = false;
    int window_border = 1;
    // Window/Behaviour
    std::string wintitle;
    bool win_name_always = false;
    bool warn_on_close = true;
    bool alt_enter_fs = true;
    // Window/Translation
    std::string encoding = "UTF-8";
    bool cjk_wide = false;
    bool rawcnp = false;
    bool utf8linedraw = false;
    // Window/Selection
    bool mouse_override = true;
    bool mouse_autocopy = false;
    bool paste_controls = false;
    int right_button = 0;           // 0 extend(default) 1 paste 2 menu
    // Window/Selection/Copy
    std::string word_exceptions;
    // Window/Colours
    bool ansi_colour = true, xterm_256 = true, true_colour = true;
    int bold_style = BOLD_FONT;
    bool use_colors = false;
    std::string fg = "#f8e45c", bg = "#1e1e1e";
    bool use_cursor_color = false;
    std::string cursor_fg = "#000000", cursor_bg = "#ffffff";
    // Connection
    int ping_interval = 0;
    bool tcp_nodelay = true;
    bool tcp_keepalives = true;
    int address_family = ADDR_AUTO;
    std::string loghost;
    std::string pre_connect_cmd;
    // Connection/Data
    std::string user;
    bool username_from_env = false;
    std::string termtype = "xterm";
    std::string termspeed = "38400,38400";
    std::vector<std::pair<std::string, std::string>> env_vars;
    // Connection/Proxy
    int proxy_type = PROXY_NONE;
    std::string proxy_host;
    int proxy_port = 1080;
    std::string proxy_exclude;
    bool even_proxy_localhost = false;
    int proxy_dns = TRI_AUTO;
    std::string proxy_user, proxy_pass;
    std::string proxy_telnet_cmd;
    int proxy_log = TRI_AUTO;
    // Connection/SSH
    std::string remote_cmd;
    bool ssh_no_shell = false;
    bool compression = false;
    bool ssh_sharing = false;
    bool ssh_sharing_upstream = true;
    bool ssh_sharing_downstream = true;
    int sshprot = 2;                // 2 only (OpenSSH dropped SSH-1)
    // SSH/Kex
    std::string kex_prefs;          // comma list -> -o KexAlgorithms
    bool try_gssapi_kex = false;
    int rekey_time = 60;            // minutes, 0 = none
    int gssapi_rekey = 2;           // minutes
    std::string rekey_data = "1G";  // "1M"/"1G" etc, 0 = none
    // SSH/Host keys
    std::string hostkey_prefs;      // comma list -> HostKeyAlgorithms
    bool prefer_known_hostkeys = true;
    std::vector<std::string> accepted_hostkeys; // -> known_hosts file
    // SSH/Cipher
    std::string cipher_prefs;       // comma list -> Ciphers
    bool ssh2_des_cbc = false;      // OpenSSH lacks 3des-cbc by default
    // SSH/Auth
    bool show_banner = true;
    bool no_userauth = false;
    bool no_trivial_userauth = false;
    bool try_agent = true;
    bool try_tis = true;
    bool try_ki = true;
    bool agent_fwd = false;
    bool change_username = true;
    // SSH/Auth/Credentials
    std::string key_file;
    std::string detached_cert;
    std::string auth_plugin;
    // SSH/Auth/GSSAPI
    bool try_gssapi_auth = false;
    bool gssapi_fwd = false;
    std::string gss_custom;
    // SSH/TTY
    bool nopty = false;
    std::vector<std::pair<std::string, std::string>> tty_modes;
    // SSH/X11
    bool x11 = false;
    std::string x11_display;
    int x11_auth = X11_MIT;
    // SSH/Tunnels
    bool lport_acceptall = false;
    bool rport_acceptall = false;
    std::vector<TunnelRule> tunnels;
    // Connection/Serial
    std::string serline = "/dev/ttyS0";
    int serspeed = 9600;
    int serdatabits = 8;
    int serstopbits = 1;            // in half-bits *2? keep plain 1|2
    int serparity = PAR_NONE;
    int serflow = FLOW_XONXOFF;
    // Connection/Telnet
    bool rfc_environ = false;
    bool passive_telnet = false;
    bool telnet_keyboard = false;
    bool telnet_newline = false;
    // Connection/Rlogin
    std::string localusername;
    // Connection/SUPDUP
    std::string supdup_location;
    int supdup_ascii = SUP_ASCII;
    bool supdup_more = false;
    bool supdup_scroll = false;
    // Extra ssh args
    std::string jump;
    std::string extra_opts;
};

struct Session {
    GtkWidget *vte = nullptr;
    GtkWidget *label = nullptr;
    GtkWidget *scroll = nullptr;
    GPid pid = -1;
    std::string target;
    Settings settings;
    // bell-overload bookkeeping
    gint64 bell_window_start = 0;
    int bell_count = 0;
    gint64 bell_muted_until = 0;
    GdkRGBA saved_fg {}, saved_bg {};
    bool bell_flashing = false;
    bool closing = false;
};

struct PluginInstance {
    const Terminal9NativeHostV1 *host = nullptr;
    GtkWidget *window = nullptr;
    GtkWidget *root = nullptr;
    GtkWidget *notebook = nullptr;
    GtkWidget *config_expander = nullptr;
    GtkWidget *category_tree = nullptr;
    GtkWidget *pages = nullptr;
    // all panel controls, keyed by conf name
    GHashTable *widgets = nullptr;  // char* -> GtkWidget*
    // name -> panel label, in registration order (for `ssh keys`)
    std::vector<std::pair<std::string, std::string>> setting_index;
    std::string cur_page;
    // suppresses `set` announcements during build/load
    bool quiet = true;
    GtkWidget *proto_ssh = nullptr; // radio-group anchor
    GtkWidget *host_entry = nullptr;
    GtkWidget *port_spin = nullptr;
    GtkWidget *saved_list = nullptr;
    GtkWidget *tunnel_list = nullptr;
    GtkWidget *env_list = nullptr;
    GtkWidget *hostkey_list = nullptr;
    GtkWidget *ttymodes_list = nullptr;
    GtkWidget *colour_list = nullptr;
    std::vector<GdkRGBA> palette;   // 22-entry ANSI palette
    std::vector<Session *> sessions;
    gchar *data_dir = nullptr;
    bool private_mode = false;
    bool alt_fs_fullscreened = false;
    // Terminal9 integration: the top "control terminal" is a real
    // Terminal9 pane shell; PuTTY sessions open in the split below it.
    struct PluginTerm {              // a VTE with its own pane socket
        PluginInstance *in = nullptr;
        GtkWidget *vte = nullptr;
        std::string sock_dir;
        std::string sock_path;
        std::string priv_path;       // <sock>.private flag file
        GSocketService *listener = nullptr;
        GtkWidget *page = nullptr;   // notebook page (nullptr = top pane)
    };
    std::vector<PluginTerm *> terms;
    PluginTerm *control_term = nullptr;
    GtkWidget *control_vte = nullptr;
    GtkWidget *main_paned = nullptr;
    std::string upstream_sock;       // inherited TERMINAL9_PANE_SOCKET
    std::string pane_leaf;           // our pane id once the cgroup join lands
    guint pane_title_source = 0;
    int pane_title_ticks = 0;
    bool waiting_for_pane = false;
    std::string inherited_pane;
    std::string pending_target;
    GSocketService *cmd_listener = nullptr;
    std::string cmd_sock_path;
    std::vector<std::string> sock_dirs;  // for cleanup
};

/* Current cgroup leaf of this process, when it is a terminal9 pane. */
static std::string self_pane_leaf()
{
    gchar *cg = nullptr;
    if (!g_file_get_contents("/proc/self/cgroup", &cg, nullptr, nullptr) ||
        !cg)
        return {};
    g_strchomp(cg);
    const gchar *leaf = strrchr(cg, '/');
    leaf = leaf ? leaf + 1 : cg;
    std::string out =
        g_str_has_prefix(leaf, "pane") ? std::string(leaf) : std::string();
    g_free(cg);
    /* cgroup leaves use pane_XXXXXXXX; show the pane name form pane-XXXXXXXX
       so the title matches the approval popups */
    if (out.size() > 4 && out[4] == '_')
        out[4] = '-';
    return out;
}


// --------------------------------------------------------- widget registry

void term_announce(PluginInstance *in, const std::string &msg);
static std::string desc_value(GtkWidget *x);
static void on_widget_changed(GtkWidget *w, gpointer data);

void reg(PluginInstance *in, const char *name, GtkWidget *w)
{
    if (!g_hash_table_lookup(in->widgets, name))
        in->setting_index.emplace_back(name, in->cur_page);
    g_hash_table_insert(in->widgets, g_strdup(name), w);
    g_object_set_data_full(G_OBJECT(w), "conf-name", g_strdup(name),
                           g_free);
    if (GTK_IS_SPIN_BUTTON(w))
        g_signal_connect(w, "value-changed",
                         G_CALLBACK(on_widget_changed), in);
    else if (GTK_IS_COMBO_BOX(w)) {
        g_signal_connect(w, "changed", G_CALLBACK(on_widget_changed),
                         in);
        GtkWidget *child = gtk_bin_get_child(GTK_BIN(w));
        if (child && GTK_IS_ENTRY(child))
            g_signal_connect(child, "changed",
                             G_CALLBACK(on_widget_changed), in);
    } else if (GTK_IS_FONT_BUTTON(w))
        g_signal_connect(w, "font-set", G_CALLBACK(on_widget_changed),
                         in);
    else if (GTK_IS_COLOR_BUTTON(w))
        g_signal_connect(w, "color-set", G_CALLBACK(on_widget_changed),
                         in);
    else if (GTK_IS_RADIO_BUTTON(w)) {
        // reg is called on the group's first button — announce whichever
        // member the user picks.
        for (GSList *m = gtk_radio_button_get_group(GTK_RADIO_BUTTON(w));
             m; m = m->next) {
            GtkWidget *b = GTK_WIDGET(m->data);
            g_object_set_data_full(G_OBJECT(b), "conf-name",
                                   g_strdup(name), g_free);
            g_signal_connect(b, "toggled",
                             G_CALLBACK(on_widget_changed), in);
        }
    } else if (GTK_IS_ENTRY(w) || GTK_IS_TOGGLE_BUTTON(w))
        g_signal_connect(w, GTK_IS_ENTRY(w) ? "changed" : "toggled",
                         G_CALLBACK(on_widget_changed), in);
}

GtkWidget *w(PluginInstance *in, const char *name)
{
    return static_cast<GtkWidget *>(
        g_hash_table_lookup(in->widgets, name));
}

bool w_check(PluginInstance *in, const char *name)
{
    GtkWidget *x = w(in, name);
    return x ? gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(x)) : false;
}

std::string w_text(PluginInstance *in, const char *name)
{
    GtkWidget *x = w(in, name);
    if (!x) return "";
    if (GTK_IS_COMBO_BOX_TEXT(x)) {
        const gchar *t = gtk_entry_get_text(
            GTK_ENTRY(gtk_bin_get_child(GTK_BIN(x))));
        return t ? t : "";
    }
    const gchar *t = gtk_entry_get_text(GTK_ENTRY(x));
    return t ? t : "";
}

int w_int(PluginInstance *in, const char *name)
{
    GtkWidget *x = w(in, name);
    if (!x) return 0;
    return static_cast<int>(gtk_spin_button_get_value(GTK_SPIN_BUTTON(x)));
}

// radios/combos also stash their option labels for the text console.
void stash_labels(GtkWidget *anchor,
                  std::initializer_list<std::pair<const char *, int>> opts)
{
    std::string joined;
    for (auto &o : opts) {
        if (!joined.empty()) joined += "\t";
        joined += o.first;
    }
    g_object_set_data_full(G_OBJECT(anchor), "labels",
                           g_strdup(joined.c_str()), g_free);
}

void stash_labels_combo(GtkWidget *combo,
                        std::initializer_list<const char *> items)
{
    std::string joined;
    for (auto &it : items) {
        if (!joined.empty()) joined += "\t";
        joined += it;
    }
    g_object_set_data_full(G_OBJECT(combo), "labels",
                           g_strdup(joined.c_str()), g_free);
}

// radios: each button carries an int "value"; returns active value or def
int w_radio(PluginInstance *in, const char *name, int def = 0)
{
    GtkWidget *x = w(in, name);
    if (!x) return def;
    GSList *group = gtk_radio_button_get_group(GTK_RADIO_BUTTON(x));
    for (GSList *n = group; n; n = n->next)
        if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(n->data)))
            return GPOINTER_TO_INT(
                g_object_get_data(G_OBJECT(n->data), "value"));
    return def;
}

int w_combo(PluginInstance *in, const char *name, int def = 0)
{
    GtkWidget *x = w(in, name);
    if (!x) return def;
    int v = gtk_combo_box_get_active(GTK_COMBO_BOX(x));
    return v < 0 ? def : v;
}

void w_set_check(PluginInstance *in, const char *name, bool v)
{
    GtkWidget *x = w(in, name);
    if (x) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(x), v);
}

void w_set_text(PluginInstance *in, const char *name, const std::string &v)
{
    GtkWidget *x = w(in, name);
    if (!x) return;
    if (GTK_IS_COMBO_BOX_TEXT(x))
        gtk_entry_set_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(x))),
                           v.c_str());
    else
        gtk_entry_set_text(GTK_ENTRY(x), v.c_str());
}

void w_set_int(PluginInstance *in, const char *name, int v)
{
    GtkWidget *x = w(in, name);
    if (x) gtk_spin_button_set_value(GTK_SPIN_BUTTON(x), v);
}

void w_set_radio(PluginInstance *in, const char *name, int v)
{
    GtkWidget *x = w(in, name);
    if (!x) return;
    GSList *group = gtk_radio_button_get_group(GTK_RADIO_BUTTON(x));
    for (GSList *n = group; n; n = n->next)
        if (GPOINTER_TO_INT(g_object_get_data(G_OBJECT(n->data), "value"))
            == v)
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(n->data), TRUE);
}

void w_set_combo(PluginInstance *in, const char *name, int v)
{
    GtkWidget *x = w(in, name);
    if (x) gtk_combo_box_set_active(GTK_COMBO_BOX(x), v);
}

void w_sensitive(PluginInstance *in, const char *name, bool on)
{
    GtkWidget *x = w(in, name);
    if (x) gtk_widget_set_sensitive(x, on);
}

// Every action in the plugin — settings, connects, commands sent to a
// session, session exits — is echoed into the Terminal9 control terminal
// (the real pane at the top of the window).
void term_announce(PluginInstance *in, const std::string &msg)
{
    if (g_getenv("SSH_TERMINAL_DEBUG"))
        fprintf(stderr, "[announce] %s\n", msg.c_str());
    if (!in || !in->control_vte) return;
    std::string line =
        "\r\n\x1b[38;5;238m\xe2\x94\x80\xe2\x94\x80 " + msg + "\x1b[0m";
    vte_terminal_feed(VTE_TERMINAL(in->control_vte), line.c_str(), -1);
    // The display feed scrolled the shell's real prompt out of view; submit
    // a bare Return so bash repaints a fresh prompt right under the output
    // instead of leaving the pane sitting on a blank line. A lone CR is the
    // safest possible inject — even mid-command it can't corrupt a running
    // program's stdin the way injected text could.
    vte_terminal_feed_child(VTE_TERMINAL(in->control_vte), "\r", -1);
}

// Announces a GUI change as `set name = value` in the control terminal.
static void announce_now(PluginInstance *in, GtkWidget *w)
{
    if (in->quiet) return;
    const char *name = static_cast<const char *>(
        g_object_get_data(G_OBJECT(w), "conf-name"));
    if (name)
        term_announce(in, std::string("set ") + name + " = " +
                              desc_value(w));
}

// Owned by widget data "ann-pending": freed when the widget dies
// (which also removes the source), or cancelled on window teardown.
struct AnnPending {
    GtkWidget *w;
    PluginInstance *in;
    guint id;
};

static gboolean announce_debounced(gpointer data)
{
    auto *p = static_cast<AnnPending *>(data);
    p->id = 0;
    if (p->in) announce_now(p->in, p->w);
    return FALSE;
}

static void ann_pending_free(gpointer data)
{
    auto *p = static_cast<AnnPending *>(data);
    if (p->id) g_source_remove(p->id);
    delete p;
}

// Entries debounce (one line per pause in typing); radios announce only
// the newly selected button; everything else announces immediately.
static void on_widget_changed(GtkWidget *w, gpointer data)
{
    PluginInstance *in = static_cast<PluginInstance *>(data);
    if (in->quiet) return;
    if (GTK_IS_ENTRY(w)) {
        auto *p = static_cast<AnnPending *>(
            g_object_get_data(G_OBJECT(w), "ann-pending"));
        if (!p) {
            p = new AnnPending{w, in, 0};
            g_object_set_data_full(G_OBJECT(w), "ann-pending", p,
                                   ann_pending_free);
        } else if (p->id) {
            g_source_remove(p->id);
        }
        p->id = g_timeout_add(700, announce_debounced, p);
        return;
    }
    if (GTK_IS_RADIO_BUTTON(w) &&
        !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(w)))
        return;
    announce_now(in, w);
}

// ------------------------------------------------------------- tool lookup

bool have_binary(const char *name)
{
    g_autofree gchar *p = g_find_program_in_path(name);
    return p != nullptr;
}

// --------------------------------------------------------- settings <-> ui

Settings collect_settings(PluginInstance *in)
{
    Settings s;
    s.host = w_text(in, "host");
    s.port = w_int(in, "port");
    s.proto = w_radio(in, "proto", PROTO_SSH);
    s.name = w_text(in, "saved_sessions");
    s.close_on_exit = w_radio(in, "close_on_exit", CLOSE_CLEAN);
    s.log_type = w_radio(in, "logtype", LOG_NONE);
    s.log_file = w_text(in, "logfilename");
    s.log_exists = w_radio(in, "logxfovr", LOG_ASK);
    s.log_flush = w_check(in, "logflush");
    s.log_header = w_check(in, "logheader");
    s.log_omit_pass = w_check(in, "logomitpass");
    s.log_omit_data = w_check(in, "logomitdata");
    s.wrap_mode = w_check(in, "wrap_mode");
    s.dec_om = w_check(in, "dec_om");
    s.lfhascr = w_check(in, "lfhascr");
    s.crhaslf = w_check(in, "crhaslf");
    s.bce = w_check(in, "bce");
    s.blinktext = w_check(in, "blinktext");
    s.answerback = w_text(in, "answerback");
    s.local_echo = w_radio(in, "localecho", TRI_AUTO);
    s.local_edit = w_radio(in, "localedit", TRI_AUTO);
    s.bksp_is_delete = w_radio(in, "bksp_is_delete", 1);
    s.rxvt_homeend = w_radio(in, "rxvt_homeend", 0);
    s.funky_type = w_radio(in, "funky_type", FUNKY_TILDE);
    s.sharrow_type = w_radio(in, "sharrow_type", SHARROW_APPLICATION);
    s.app_cursor = w_radio(in, "app_cursor", 0);
    s.keypad_mode = w_radio(in, "keypad_mode", 0);
    s.beep = w_radio(in, "beep", BELL_DEFAULT);
    s.bellovl = w_check(in, "bellovl");
    s.bellovl_n = w_int(in, "bellovl_n");
    s.bellovl_t = w_int(in, "bellovl_t");
    s.bellovl_s = w_int(in, "bellovl_s");
    s.no_applic_c = w_check(in, "no_applic_c");
    s.no_applic_k = w_check(in, "no_applic_k");
    s.no_mouse_rep = w_check(in, "no_mouse_rep");
    s.no_remote_resize = w_check(in, "no_remote_resize");
    s.no_alt_screen = w_check(in, "no_alt_screen");
    s.no_remote_wintitle = w_check(in, "no_remote_wintitle");
    s.remote_qtitle = w_radio(in, "remote_qtitle", TRI_ON);
    s.no_remote_clearscroll = w_check(in, "no_remote_clearscroll");
    s.no_dbackspace = w_check(in, "no_dbackspace");
    s.no_remote_charset = w_check(in, "no_remote_charset");
    s.no_arabicshaping = w_check(in, "no_arabicshaping");
    s.no_bidi = w_check(in, "no_bidi");
    s.no_bracketed_paste = w_check(in, "no_bracketed_paste");
    s.cols = w_int(in, "width");
    s.rows = w_int(in, "height");
    s.scrollback = w_int(in, "savelines");
    s.scrollbar = w_check(in, "scrollbar");
    s.scroll_on_key = w_check(in, "scroll_on_key");
    s.scroll_on_disp = w_check(in, "scroll_on_disp");
    s.erase_to_scrollback = w_check(in, "erase_to_scrollback");
    {
        GtkWidget *fb = w(in, "font");
        if (fb) {
            g_autofree gchar *f =
                gtk_font_chooser_get_font(GTK_FONT_CHOOSER(fb));
            s.font = f ? f : "";
        }
    }
    s.cursor = w_radio(in, "cursor_type", CURSOR_BLOCK);
    s.cursor_blink = w_check(in, "blink_cur");
    s.hide_mouseptr = w_check(in, "hide_mouseptr");
    s.window_border = w_int(in, "window_border");
    s.wintitle = w_text(in, "wintitle");
    s.win_name_always = w_check(in, "win_name_always");
    s.warn_on_close = w_check(in, "warn_on_close");
    s.alt_enter_fs = w_check(in, "alt_enter_fs");
    {
        GtkWidget *ec = w(in, "line_codepage");
        if (ec) {
            const gchar *t = gtk_entry_get_text(
                GTK_ENTRY(gtk_bin_get_child(GTK_BIN(ec))));
            s.encoding = (t && *t) ? t : "UTF-8";
        }
    }
    s.cjk_wide = w_check(in, "cjk_ambig_wide");
    s.rawcnp = w_check(in, "rawcnp");
    s.utf8linedraw = w_check(in, "utf8linedraw");
    s.mouse_override = w_check(in, "mouse_override");
    s.mouse_autocopy = w_check(in, "mouseautocopy");
    s.paste_controls = w_check(in, "paste_controls");
    s.right_button = w_radio(in, "mouse_right", 0);
    s.word_exceptions = w_text(in, "word_chars");
    s.ansi_colour = w_check(in, "ansi_colour");
    s.xterm_256 = w_check(in, "xterm_256_colour");
    s.true_colour = w_check(in, "true_colour");
    s.bold_style = w_radio(in, "bold_style", BOLD_FONT);
    s.use_colors = w_check(in, "use_colours");
    {
        GtkWidget *fb = w(in, "fg_colour"), *bb = w(in, "bg_colour");
        GdkRGBA c {};
        if (fb) {
            gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(fb), &c);
            g_autofree gchar *str = gdk_rgba_to_string(&c);
            s.fg = str;
        }
        if (bb) {
            gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(bb), &c);
            g_autofree gchar *str = gdk_rgba_to_string(&c);
            s.bg = str;
        }
    }
    s.use_cursor_color = w_check(in, "use_cursor_colour");
    {
        GtkWidget *cb = w(in, "cursor_colour");
        if (cb) {
            GdkRGBA c {};
            gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(cb), &c);
            g_autofree gchar *str = gdk_rgba_to_string(&c);
            s.cursor_bg = str;
        }
    }
    s.ping_interval = w_int(in, "ping_interval");
    s.tcp_nodelay = w_check(in, "tcp_nodelay");
    s.tcp_keepalives = w_check(in, "tcp_keepalives");
    s.address_family = w_radio(in, "addressfamily", ADDR_AUTO);
    s.loghost = w_text(in, "loghost");
    s.pre_connect_cmd = w_text(in, "pre_connect");
    s.user = w_text(in, "username");
    s.username_from_env = w_radio(in, "username_from_env", 0) == 1;
    s.termtype = w_text(in, "termtype");
    s.termspeed = w_text(in, "termspeed");
    s.proxy_type = w_combo(in, "proxy_type", PROXY_NONE);
    s.proxy_host = w_text(in, "proxy_host");
    s.proxy_port = w_int(in, "proxy_port");
    s.proxy_exclude = w_text(in, "proxy_exclude");
    s.even_proxy_localhost = w_check(in, "even_proxy_localhost");
    s.proxy_dns = w_radio(in, "proxy_dns", TRI_AUTO);
    s.proxy_user = w_text(in, "proxy_username");
    s.proxy_pass = w_text(in, "proxy_password");
    s.proxy_telnet_cmd = w_text(in, "proxy_telnet_command");
    s.proxy_log = w_radio(in, "proxy_log", TRI_AUTO);
    s.remote_cmd = w_text(in, "remote_cmd");
    s.ssh_no_shell = w_check(in, "ssh_no_shell");
    s.compression = w_check(in, "compression");
    s.ssh_sharing = w_check(in, "ssh_connection_sharing");
    s.ssh_sharing_upstream = w_check(in, "sharing_upstream");
    s.ssh_sharing_downstream = w_check(in, "sharing_downstream");
    s.sshprot = w_radio(in, "sshprot", 2);
    s.kex_prefs = w_text(in, "kex_prefs");
    s.try_gssapi_kex = w_check(in, "try_gssapi_kex") ||
                       w_check(in, "try_gssapi_kex2");
    s.rekey_time = w_int(in, "rekey_time");
    s.gssapi_rekey = w_int(in, "gssapi_rekey");
    s.rekey_data = w_text(in, "rekey_data");
    s.hostkey_prefs = w_text(in, "hostkey_prefs");
    s.prefer_known_hostkeys = w_check(in, "prefer_known_hostkeys");
    s.cipher_prefs = w_text(in, "cipher_prefs");
    s.ssh2_des_cbc = w_check(in, "ssh2_des_cbc");
    s.show_banner = w_check(in, "ssh_show_banner");
    s.no_userauth = w_check(in, "ssh_no_userauth");
    s.no_trivial_userauth = w_check(in, "ssh_no_trivial_userauth");
    s.try_agent = w_check(in, "tryagent");
    s.try_tis = w_check(in, "try_tis_auth");
    s.try_ki = w_check(in, "try_ki_auth");
    s.agent_fwd = w_check(in, "agentfwd");
    s.change_username = w_check(in, "change_username");
    s.key_file = w_text(in, "keyfile");
    s.detached_cert = w_text(in, "detached_cert");
    s.auth_plugin = w_text(in, "auth_plugin");
    s.try_gssapi_auth = w_check(in, "try_gssapi_auth");
    s.gssapi_fwd = w_check(in, "gssapifwd");
    s.gss_custom = w_text(in, "gss_custom");
    s.nopty = w_check(in, "nopty");
    s.x11 = w_check(in, "x11_forward");
    s.x11_display = w_text(in, "x11_display");
    s.x11_auth = w_radio(in, "x11_auth", X11_MIT);
    s.lport_acceptall = w_check(in, "lport_acceptall");
    s.rport_acceptall = w_check(in, "rport_acceptall");
    s.serline = w_text(in, "serline");
    s.serspeed = w_int(in, "serspeed");
    s.serdatabits = w_int(in, "serdatabits");
    s.serstopbits = w_int(in, "serstopbits");
    s.serparity = w_combo(in, "serparity", PAR_NONE);
    s.serflow = w_combo(in, "serflow", FLOW_XONXOFF);
    s.rfc_environ = w_radio(in, "rfc_environ", 0);
    s.passive_telnet = w_radio(in, "passive_telnet", 0);
    s.telnet_keyboard = w_check(in, "telnet_keyboard");
    s.telnet_newline = w_check(in, "telnet_newline");
    s.localusername = w_text(in, "localusername");
    s.supdup_location = w_text(in, "supdup_location");
    s.supdup_ascii = w_radio(in, "supdup_ascii", SUP_ASCII);
    s.supdup_more = w_check(in, "supdup_more");
    s.supdup_scroll = w_check(in, "supdup_scroll");
    s.jump = w_text(in, "proxyjump");
    s.extra_opts = w_text(in, "extra_opts");

    // list widgets -> vectors
    auto list_rows = [&](GtkWidget *listbox, const char *key,
                         auto fn) {
        if (!listbox) return;
        GList *rows =
            gtk_container_get_children(GTK_CONTAINER(listbox));
        for (GList *n = rows; n; n = n->next) {
            const gchar *spec = static_cast<const gchar *>(
                g_object_get_data(G_OBJECT(n->data), key));
            if (spec) fn(spec);
        }
        g_list_free(rows);
    };
    list_rows(in->tunnel_list, "tunnel-spec", [&](const gchar *spec) {
        TunnelRule r;
        r.kind = spec[0];
        std::string rest = spec + 2;
        auto sep = rest.find('|');
        r.source = rest.substr(0, sep);
        r.destination =
            sep == std::string::npos ? "" : rest.substr(sep + 1);
        s.tunnels.push_back(r);
    });
    list_rows(in->env_list, "env-var", [&](const gchar *spec) {
        std::string e = spec;
        auto eq = e.find('\t');
        s.env_vars.emplace_back(
            e.substr(0, eq), eq == std::string::npos ? "" : e.substr(eq + 1));
    });
    list_rows(in->hostkey_list, "hostkey", [&](const gchar *spec) {
        s.accepted_hostkeys.emplace_back(spec);
    });
    list_rows(in->ttymodes_list, "ttymode", [&](const gchar *spec) {
        std::string e = spec;
        auto eq = e.find('\t');
        s.tty_modes.emplace_back(
            e.substr(0, eq), eq == std::string::npos ? "V" : e.substr(eq + 1));
    });
    return s;
}

void add_tunnel_row(PluginInstance *in, const TunnelRule &r);
void add_env_row(PluginInstance *in, const std::string &var,
                 const std::string &val);
void add_hostkey_row(PluginInstance *in, const std::string &key);
void add_ttymode_row(PluginInstance *in, const std::string &mode,
                     const std::string &val);
void refresh_saved_sessions(PluginInstance *in);
void clear_listbox(GtkWidget *lb);

void apply_settings(PluginInstance *in, const Settings &s)
{
    bool prev_quiet = in->quiet;
    in->quiet = true;
    w_set_text(in, "host", s.host);
    w_set_int(in, "port", s.port);
    w_set_radio(in, "proto", s.proto);
    w_set_text(in, "saved_sessions", s.name);
    w_set_radio(in, "close_on_exit", s.close_on_exit);
    w_set_radio(in, "logtype", s.log_type);
    w_set_text(in, "logfilename", s.log_file);
    w_set_radio(in, "logxfovr", s.log_exists);
    w_set_check(in, "logflush", s.log_flush);
    w_set_check(in, "logheader", s.log_header);
    w_set_check(in, "logomitpass", s.log_omit_pass);
    w_set_check(in, "logomitdata", s.log_omit_data);
    w_set_check(in, "wrap_mode", s.wrap_mode);
    w_set_check(in, "dec_om", s.dec_om);
    w_set_check(in, "lfhascr", s.lfhascr);
    w_set_check(in, "crhaslf", s.crhaslf);
    w_set_check(in, "bce", s.bce);
    w_set_check(in, "blinktext", s.blinktext);
    w_set_text(in, "answerback", s.answerback);
    w_set_radio(in, "localecho", s.local_echo);
    w_set_radio(in, "localedit", s.local_edit);
    w_set_radio(in, "bksp_is_delete", s.bksp_is_delete ? 1 : 0);
    w_set_radio(in, "rxvt_homeend", s.rxvt_homeend ? 1 : 0);
    w_set_radio(in, "funky_type", s.funky_type);
    w_set_radio(in, "sharrow_type", s.sharrow_type);
    w_set_radio(in, "app_cursor", s.app_cursor ? 1 : 0);
    w_set_radio(in, "keypad_mode", s.keypad_mode);
    w_set_radio(in, "beep", s.beep);
    w_set_check(in, "bellovl", s.bellovl);
    w_set_int(in, "bellovl_n", s.bellovl_n);
    w_set_int(in, "bellovl_t", s.bellovl_t);
    w_set_int(in, "bellovl_s", s.bellovl_s);
    w_set_check(in, "no_applic_c", s.no_applic_c);
    w_set_check(in, "no_applic_k", s.no_applic_k);
    w_set_check(in, "no_mouse_rep", s.no_mouse_rep);
    w_set_check(in, "no_remote_resize", s.no_remote_resize);
    w_set_check(in, "no_alt_screen", s.no_alt_screen);
    w_set_check(in, "no_remote_wintitle", s.no_remote_wintitle);
    w_set_radio(in, "remote_qtitle", s.remote_qtitle);
    w_set_check(in, "no_remote_clearscroll", s.no_remote_clearscroll);
    w_set_check(in, "no_dbackspace", s.no_dbackspace);
    w_set_check(in, "no_remote_charset", s.no_remote_charset);
    w_set_check(in, "no_arabicshaping", s.no_arabicshaping);
    w_set_check(in, "no_bidi", s.no_bidi);
    w_set_check(in, "no_bracketed_paste", s.no_bracketed_paste);
    w_set_int(in, "width", s.cols);
    w_set_int(in, "height", s.rows);
    w_set_int(in, "savelines", s.scrollback);
    w_set_check(in, "scrollbar", s.scrollbar);
    w_set_check(in, "scroll_on_key", s.scroll_on_key);
    w_set_check(in, "scroll_on_disp", s.scroll_on_disp);
    w_set_check(in, "erase_to_scrollback", s.erase_to_scrollback);
    if (!s.font.empty())
        gtk_font_chooser_set_font(
            GTK_FONT_CHOOSER(w(in, "font")), s.font.c_str());
    w_set_radio(in, "cursor_type", s.cursor);
    w_set_check(in, "blink_cur", s.cursor_blink);
    w_set_check(in, "hide_mouseptr", s.hide_mouseptr);
    w_set_int(in, "window_border", s.window_border);
    w_set_text(in, "wintitle", s.wintitle);
    w_set_check(in, "win_name_always", s.win_name_always);
    w_set_check(in, "warn_on_close", s.warn_on_close);
    w_set_check(in, "alt_enter_fs", s.alt_enter_fs);
    w_set_text(in, "line_codepage", s.encoding);
    w_set_check(in, "cjk_ambig_wide", s.cjk_wide);
    w_set_check(in, "rawcnp", s.rawcnp);
    w_set_check(in, "utf8linedraw", s.utf8linedraw);
    w_set_check(in, "mouse_override", s.mouse_override);
    w_set_check(in, "mouseautocopy", s.mouse_autocopy);
    w_set_check(in, "paste_controls", s.paste_controls);
    w_set_radio(in, "mouse_right", s.right_button);
    w_set_text(in, "word_chars", s.word_exceptions);
    w_set_check(in, "ansi_colour", s.ansi_colour);
    w_set_check(in, "xterm_256_colour", s.xterm_256);
    w_set_check(in, "true_colour", s.true_colour);
    w_set_radio(in, "bold_style", s.bold_style);
    w_set_check(in, "use_colours", s.use_colors);
    {
        GdkRGBA c {};
        GtkWidget *fb = w(in, "fg_colour"), *bb = w(in, "bg_colour");
        if (fb && gdk_rgba_parse(&c, s.fg.c_str()))
            gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(fb), &c);
        if (bb && gdk_rgba_parse(&c, s.bg.c_str()))
            gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(bb), &c);
    }
    w_set_check(in, "use_cursor_colour", s.use_cursor_color);
    {
        GdkRGBA c {};
        GtkWidget *cb = w(in, "cursor_colour");
        if (cb && gdk_rgba_parse(&c, s.cursor_bg.c_str()))
            gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(cb), &c);
    }
    w_set_int(in, "ping_interval", s.ping_interval);
    w_set_check(in, "tcp_nodelay", s.tcp_nodelay);
    w_set_check(in, "tcp_keepalives", s.tcp_keepalives);
    w_set_radio(in, "addressfamily", s.address_family);
    w_set_text(in, "loghost", s.loghost);
    w_set_text(in, "pre_connect", s.pre_connect_cmd);
    w_set_text(in, "username", s.user);
    w_set_radio(in, "username_from_env", s.username_from_env ? 1 : 0);
    w_set_text(in, "termtype", s.termtype);
    w_set_text(in, "termspeed", s.termspeed);
    w_set_combo(in, "proxy_type", s.proxy_type);
    w_set_text(in, "proxy_host", s.proxy_host);
    w_set_int(in, "proxy_port", s.proxy_port);
    w_set_text(in, "proxy_exclude", s.proxy_exclude);
    w_set_check(in, "even_proxy_localhost", s.even_proxy_localhost);
    w_set_radio(in, "proxy_dns", s.proxy_dns);
    w_set_text(in, "proxy_username", s.proxy_user);
    w_set_text(in, "proxy_password", s.proxy_pass);
    w_set_text(in, "proxy_telnet_command", s.proxy_telnet_cmd);
    w_set_radio(in, "proxy_log", s.proxy_log);
    w_set_text(in, "remote_cmd", s.remote_cmd);
    w_set_check(in, "ssh_no_shell", s.ssh_no_shell);
    w_set_check(in, "compression", s.compression);
    w_set_check(in, "ssh_connection_sharing", s.ssh_sharing);
    w_set_check(in, "sharing_upstream", s.ssh_sharing_upstream);
    w_set_check(in, "sharing_downstream", s.ssh_sharing_downstream);
    w_set_radio(in, "sshprot", s.sshprot);
    w_set_text(in, "kex_prefs", s.kex_prefs);
    w_set_check(in, "try_gssapi_kex", s.try_gssapi_kex);
    w_set_check(in, "try_gssapi_kex2", s.try_gssapi_kex);
    w_set_int(in, "rekey_time", s.rekey_time);
    w_set_int(in, "gssapi_rekey", s.gssapi_rekey);
    w_set_text(in, "rekey_data", s.rekey_data);
    w_set_text(in, "hostkey_prefs", s.hostkey_prefs);
    w_set_check(in, "prefer_known_hostkeys", s.prefer_known_hostkeys);
    w_set_text(in, "cipher_prefs", s.cipher_prefs);
    w_set_check(in, "ssh2_des_cbc", s.ssh2_des_cbc);
    w_set_check(in, "ssh_show_banner", s.show_banner);
    w_set_check(in, "ssh_no_userauth", s.no_userauth);
    w_set_check(in, "ssh_no_trivial_userauth", s.no_trivial_userauth);
    w_set_check(in, "tryagent", s.try_agent);
    w_set_check(in, "try_tis_auth", s.try_tis);
    w_set_check(in, "try_ki_auth", s.try_ki);
    w_set_check(in, "agentfwd", s.agent_fwd);
    w_set_check(in, "change_username", s.change_username);
    w_set_text(in, "keyfile", s.key_file);
    w_set_text(in, "detached_cert", s.detached_cert);
    w_set_text(in, "auth_plugin", s.auth_plugin);
    w_set_check(in, "try_gssapi_auth", s.try_gssapi_auth);
    w_set_check(in, "gssapifwd", s.gssapi_fwd);
    w_set_text(in, "gss_custom", s.gss_custom);
    w_set_check(in, "nopty", s.nopty);
    w_set_check(in, "x11_forward", s.x11);
    w_set_text(in, "x11_display", s.x11_display);
    w_set_radio(in, "x11_auth", s.x11_auth);
    w_set_check(in, "lport_acceptall", s.lport_acceptall);
    w_set_check(in, "rport_acceptall", s.rport_acceptall);
    w_set_text(in, "serline", s.serline);
    w_set_int(in, "serspeed", s.serspeed);
    w_set_int(in, "serdatabits", s.serdatabits);
    w_set_int(in, "serstopbits", s.serstopbits);
    w_set_combo(in, "serparity", s.serparity);
    w_set_combo(in, "serflow", s.serflow);
    w_set_radio(in, "rfc_environ", s.rfc_environ ? 1 : 0);
    w_set_radio(in, "passive_telnet", s.passive_telnet ? 1 : 0);
    w_set_check(in, "telnet_keyboard", s.telnet_keyboard);
    w_set_check(in, "telnet_newline", s.telnet_newline);
    w_set_text(in, "localusername", s.localusername);
    w_set_text(in, "supdup_location", s.supdup_location);
    w_set_radio(in, "supdup_ascii", s.supdup_ascii);
    w_set_check(in, "supdup_more", s.supdup_more);
    w_set_check(in, "supdup_scroll", s.supdup_scroll);
    w_set_text(in, "proxyjump", s.jump);
    w_set_text(in, "extra_opts", s.extra_opts);

    clear_listbox(in->tunnel_list);
    for (auto &t : s.tunnels)
        add_tunnel_row(in, t);
    clear_listbox(in->env_list);
    for (auto &e : s.env_vars)
        add_env_row(in, e.first, e.second);
    clear_listbox(in->hostkey_list);
    for (auto &k : s.accepted_hostkeys)
        add_hostkey_row(in, k);
    clear_listbox(in->ttymodes_list);
    for (auto &m : s.tty_modes)
        add_ttymode_row(in, m.first, m.second);
    in->quiet = prev_quiet;
    term_announce(in, "settings applied");
}

// ------------------------------------------------------ session files I/O

std::string sessions_dir(PluginInstance *in)
{
    std::string d = in->data_dir ? in->data_dir : ".";
    d += "/sessions";
    g_mkdir_with_parents(d.c_str(), 0700);
    return d;
}

// generic "set key" table: one Settings <-> file mapping driven by macros.
// Only non-default values are written; absent keys fall back to defaults.
// A busy demo port is window-specific. Keep the saved profile portable.
static int demo_port(const Settings &s)
{
    const char *port = g_getenv("TERMINAL9_SSH_DEMO_PORT");
    guint64 value;
    if (port && s.name == "localdemo" && s.host == "127.0.0.1" &&
        s.proto == PROTO_RAW &&
        g_ascii_string_to_unsigned(port, 10, 1, 65535, &value, nullptr))
        return static_cast<int>(value);
    return 0;
}

void save_session_file(PluginInstance *in, const Settings &s)
{
    if (s.name.empty())
        return;
    GKeyFile *kf = g_key_file_new();
    auto S = [&](const char *k, const std::string &v,
                 const std::string &def) {
        if (v != def) g_key_file_set_string(kf, "session", k, v.c_str());
    };
    auto I = [&](const char *k, int v, int def) {
        if (v != def) g_key_file_set_integer(kf, "session", k, v);
    };
    S("host", s.host, "");
    I("port", s.port == demo_port(s) ? 2324 : s.port, 22);
    I("proto", s.proto, 0);
    I("close_on_exit", s.close_on_exit, CLOSE_CLEAN);
    I("logtype", s.log_type, LOG_NONE); S("logfilename", s.log_file, "");
    I("logxfovr", s.log_exists, LOG_ASK);
    I("logflush", s.log_flush, 0); I("logheader", s.log_header, 1);
    I("logomitpass", s.log_omit_pass, 1); I("logomitdata", s.log_omit_data, 0);
    I("wrap_mode", s.wrap_mode, 1); I("dec_om", s.dec_om, 0);
    I("lfhascr", s.lfhascr, 0); I("crhaslf", s.crhaslf, 0);
    I("bce", s.bce, 1); I("blinktext", s.blinktext, 1);
    S("answerback", s.answerback, "PuTTY");
    I("localecho", s.local_echo, TRI_AUTO);
    I("localedit", s.local_edit, TRI_AUTO);
    I("bksp_is_delete", s.bksp_is_delete, 1);
    I("rxvt_homeend", s.rxvt_homeend, 0);
    I("funky_type", s.funky_type, 0);
    I("sharrow_type", s.sharrow_type, 0);
    I("app_cursor", s.app_cursor, 0); I("keypad_mode", s.keypad_mode, 0);
    I("beep", s.beep, BELL_DEFAULT); I("bellovl", s.bellovl, 0);
    I("bellovl_n", s.bellovl_n, 5); I("bellovl_t", s.bellovl_t, 2);
    I("bellovl_s", s.bellovl_s, 5);
    I("no_applic_c", s.no_applic_c, 0); I("no_applic_k", s.no_applic_k, 0);
    I("no_mouse_rep", s.no_mouse_rep, 0);
    I("no_remote_resize", s.no_remote_resize, 0);
    I("no_alt_screen", s.no_alt_screen, 0);
    I("no_remote_wintitle", s.no_remote_wintitle, 0);
    I("remote_qtitle", s.remote_qtitle, TRI_ON);
    I("no_remote_clearscroll", s.no_remote_clearscroll, 0);
    I("no_dbackspace", s.no_dbackspace, 0);
    I("no_remote_charset", s.no_remote_charset, 0);
    I("no_arabicshaping", s.no_arabicshaping, 0);
    I("no_bidi", s.no_bidi, 0); I("no_bracketed_paste", s.no_bracketed_paste, 0);
    I("width", s.cols, 80); I("height", s.rows, 24);
    I("savelines", s.scrollback, 10000);
    I("scrollbar", s.scrollbar, 0);
    I("scroll_on_key", s.scroll_on_key, 1);
    I("scroll_on_disp", s.scroll_on_disp, 0);
    I("erase_to_scrollback", s.erase_to_scrollback, 0);
    S("font", s.font, "");
    I("cursor_type", s.cursor, CURSOR_BLOCK);
    I("blink_cur", s.cursor_blink, 1);
    I("hide_mouseptr", s.hide_mouseptr, 0);
    I("window_border", s.window_border, 1);
    S("wintitle", s.wintitle, "");
    I("win_name_always", s.win_name_always, 0);
    I("warn_on_close", s.warn_on_close, 1);
    I("alt_enter_fs", s.alt_enter_fs, 1);
    S("line_codepage", s.encoding, "UTF-8");
    I("cjk_ambig_wide", s.cjk_wide, 0);
    I("rawcnp", s.rawcnp, 0); I("utf8linedraw", s.utf8linedraw, 0);
    I("mouse_override", s.mouse_override, 1);
    I("mouseautocopy", s.mouse_autocopy, 0);
    I("paste_controls", s.paste_controls, 0);
    I("mouse_right", s.right_button, 0);
    S("word_chars", s.word_exceptions, "");
    I("ansi_colour", s.ansi_colour, 1);
    I("xterm_256_colour", s.xterm_256, 1);
    I("true_colour", s.true_colour, 1);
    I("bold_style", s.bold_style, BOLD_FONT);
    I("use_colours", s.use_colors, 0);
    S("fg", s.fg, "#f8e45c"); S("bg", s.bg, "#1e1e1e");
    I("use_cursor_colour", s.use_cursor_color, 0);
    S("cursor_colour", s.cursor_bg, "#ffffff");
    I("ping_interval", s.ping_interval, 0);
    I("tcp_nodelay", s.tcp_nodelay, 1);
    I("tcp_keepalives", s.tcp_keepalives, 1);
    I("addressfamily", s.address_family, ADDR_AUTO);
    S("loghost", s.loghost, ""); S("pre_connect", s.pre_connect_cmd, "");
    S("username", s.user, "");
    I("username_from_env", s.username_from_env, 0);
    S("termtype", s.termtype, "xterm");
    S("termspeed", s.termspeed, "38400,38400");
    I("proxy_type", s.proxy_type, PROXY_NONE);
    S("proxy_host", s.proxy_host, ""); I("proxy_port", s.proxy_port, 1080);
    S("proxy_exclude", s.proxy_exclude, "");
    I("even_proxy_localhost", s.even_proxy_localhost, 0);
    I("proxy_dns", s.proxy_dns, TRI_AUTO);
    S("proxy_username", s.proxy_user, "");
    S("proxy_password", s.proxy_pass, "");
    S("proxy_telnet_command", s.proxy_telnet_cmd, "");
    I("proxy_log", s.proxy_log, TRI_AUTO);
    S("remote_cmd", s.remote_cmd, "");
    I("ssh_no_shell", s.ssh_no_shell, 0);
    I("compression", s.compression, 0);
    I("ssh_connection_sharing", s.ssh_sharing, 0);
    I("sharing_upstream", s.ssh_sharing_upstream, 1);
    I("sharing_downstream", s.ssh_sharing_downstream, 1);
    I("sshprot", s.sshprot, 2);
    S("kex_prefs", s.kex_prefs, "");
    I("try_gssapi_kex", s.try_gssapi_kex, 0);
    I("rekey_time", s.rekey_time, 60);
    I("gssapi_rekey", s.gssapi_rekey, 2);
    S("rekey_data", s.rekey_data, "1G");
    S("hostkey_prefs", s.hostkey_prefs, "");
    I("prefer_known_hostkeys", s.prefer_known_hostkeys, 1);
    S("cipher_prefs", s.cipher_prefs, "");
    I("ssh2_des_cbc", s.ssh2_des_cbc, 0);
    I("ssh_show_banner", s.show_banner, 1);
    I("ssh_no_userauth", s.no_userauth, 0);
    I("ssh_no_trivial_userauth", s.no_trivial_userauth, 0);
    I("tryagent", s.try_agent, 1);
    I("try_tis_auth", s.try_tis, 1); I("try_ki_auth", s.try_ki, 1);
    I("agentfwd", s.agent_fwd, 0);
    I("change_username", s.change_username, 1);
    S("keyfile", s.key_file, "");
    S("detached_cert", s.detached_cert, "");
    S("auth_plugin", s.auth_plugin, "");
    I("try_gssapi_auth", s.try_gssapi_auth, 0);
    I("gssapifwd", s.gssapi_fwd, 0);
    S("gss_custom", s.gss_custom, "");
    I("nopty", s.nopty, 0);
    I("x11_forward", s.x11, 0);
    S("x11_display", s.x11_display, "");
    I("x11_auth", s.x11_auth, X11_MIT);
    I("lport_acceptall", s.lport_acceptall, 0);
    I("rport_acceptall", s.rport_acceptall, 0);
    S("serline", s.serline, "/dev/ttyS0");
    I("serspeed", s.serspeed, 9600);
    I("serdatabits", s.serdatabits, 8);
    I("serstopbits", s.serstopbits, 1);
    I("serparity", s.serparity, PAR_NONE);
    I("serflow", s.serflow, FLOW_XONXOFF);
    I("rfc_environ", s.rfc_environ, 0);
    I("passive_telnet", s.passive_telnet, 0);
    I("telnet_keyboard", s.telnet_keyboard, 0);
    I("telnet_newline", s.telnet_newline, 0);
    S("localusername", s.localusername, "");
    S("supdup_location", s.supdup_location, "");
    I("supdup_ascii", s.supdup_ascii, SUP_ASCII);
    I("supdup_more", s.supdup_more, 0);
    I("supdup_scroll", s.supdup_scroll, 0);
    S("proxyjump", s.jump, ""); S("extra_opts", s.extra_opts, "");
    for (size_t i = 0; i < s.tunnels.size(); i++) {
        char key[32];
        g_snprintf(key, sizeof(key), "tunnel%zu", i);
        g_key_file_set_string(
            kf, "session", key,
            (std::string(1, s.tunnels[i].kind) + "|" + s.tunnels[i].source +
             "|" + s.tunnels[i].destination).c_str());
    }
    for (size_t i = 0; i < s.env_vars.size(); i++) {
        char key[32];
        g_snprintf(key, sizeof(key), "env%zu", i);
        g_key_file_set_string(
            kf, "session", key,
            (s.env_vars[i].first + "\t" + s.env_vars[i].second).c_str());
    }
    for (size_t i = 0; i < s.accepted_hostkeys.size(); i++) {
        char key[32];
        g_snprintf(key, sizeof(key), "hostkey%zu", i);
        g_key_file_set_string(kf, "session", key,
                              s.accepted_hostkeys[i].c_str());
    }
    for (size_t i = 0; i < s.tty_modes.size(); i++) {
        char key[32];
        g_snprintf(key, sizeof(key), "ttymode%zu", i);
        g_key_file_set_string(
            kf, "session", key,
            (s.tty_modes[i].first + "\t" + s.tty_modes[i].second).c_str());
    }
    std::string path = sessions_dir(in) + "/" + s.name;
    g_key_file_save_to_file(kf, path.c_str(), nullptr);
    g_key_file_free(kf);
}

bool load_session_file(PluginInstance *in, const std::string &name,
                       Settings *out)
{
    std::string path = sessions_dir(in) + "/" + name;
    GKeyFile *kf = g_key_file_new();
    if (!g_key_file_load_from_file(kf, path.c_str(), G_KEY_FILE_NONE,
                                   nullptr)) {
        g_key_file_free(kf);
        return false;
    }
    Settings s;
    s.name = name;
    auto S = [&](const char *k, std::string &v) {
        g_autofree gchar *t =
            g_key_file_get_string(kf, "session", k, nullptr);
        if (t) v = t;
    };
    auto I = [&](const char *k, int &v) {
        if (g_key_file_has_key(kf, "session", k, nullptr))
            v = g_key_file_get_integer(kf, "session", k, nullptr);
    };
    auto B = [&](const char *k, bool &v) {
        if (g_key_file_has_key(kf, "session", k, nullptr))
            v = g_key_file_get_boolean(kf, "session", k, nullptr);
    };
    S("host", s.host); I("port", s.port); I("proto", s.proto);
    if (int port = demo_port(s); port && s.port == 2324)
        s.port = port;
    I("close_on_exit", s.close_on_exit);
    I("logtype", s.log_type); S("logfilename", s.log_file);
    I("logxfovr", s.log_exists);
    B("logflush", s.log_flush); B("logheader", s.log_header);
    B("logomitpass", s.log_omit_pass); B("logomitdata", s.log_omit_data);
    B("wrap_mode", s.wrap_mode); B("dec_om", s.dec_om);
    B("lfhascr", s.lfhascr); B("crhaslf", s.crhaslf);
    B("bce", s.bce); B("blinktext", s.blinktext);
    S("answerback", s.answerback);
    I("localecho", s.local_echo); I("localedit", s.local_edit);
    B("bksp_is_delete", s.bksp_is_delete);
    B("rxvt_homeend", s.rxvt_homeend);
    I("funky_type", s.funky_type); I("sharrow_type", s.sharrow_type);
    B("app_cursor", s.app_cursor); I("keypad_mode", s.keypad_mode);
    I("beep", s.beep); B("bellovl", s.bellovl);
    I("bellovl_n", s.bellovl_n); I("bellovl_t", s.bellovl_t);
    I("bellovl_s", s.bellovl_s);
    B("no_applic_c", s.no_applic_c); B("no_applic_k", s.no_applic_k);
    B("no_mouse_rep", s.no_mouse_rep);
    B("no_remote_resize", s.no_remote_resize);
    B("no_alt_screen", s.no_alt_screen);
    B("no_remote_wintitle", s.no_remote_wintitle);
    I("remote_qtitle", s.remote_qtitle);
    B("no_remote_clearscroll", s.no_remote_clearscroll);
    B("no_dbackspace", s.no_dbackspace);
    B("no_remote_charset", s.no_remote_charset);
    B("no_arabicshaping", s.no_arabicshaping);
    B("no_bidi", s.no_bidi); B("no_bracketed_paste", s.no_bracketed_paste);
    I("width", s.cols); I("height", s.rows);
    I("savelines", s.scrollback); B("scrollbar", s.scrollbar);
    B("scroll_on_key", s.scroll_on_key); B("scroll_on_disp", s.scroll_on_disp);
    B("erase_to_scrollback", s.erase_to_scrollback);
    S("font", s.font);
    I("cursor_type", s.cursor); B("blink_cur", s.cursor_blink);
    B("hide_mouseptr", s.hide_mouseptr);
    I("window_border", s.window_border);
    S("wintitle", s.wintitle);
    B("win_name_always", s.win_name_always);
    B("warn_on_close", s.warn_on_close);
    B("alt_enter_fs", s.alt_enter_fs);
    S("line_codepage", s.encoding);
    B("cjk_ambig_wide", s.cjk_wide);
    B("rawcnp", s.rawcnp); B("utf8linedraw", s.utf8linedraw);
    B("mouse_override", s.mouse_override);
    B("mouseautocopy", s.mouse_autocopy);
    B("paste_controls", s.paste_controls);
    I("mouse_right", s.right_button);
    S("word_chars", s.word_exceptions);
    B("ansi_colour", s.ansi_colour);
    B("xterm_256_colour", s.xterm_256); B("true_colour", s.true_colour);
    I("bold_style", s.bold_style);
    B("use_colours", s.use_colors); S("fg", s.fg); S("bg", s.bg);
    B("use_cursor_colour", s.use_cursor_color);
    S("cursor_colour", s.cursor_bg);
    I("ping_interval", s.ping_interval);
    B("tcp_nodelay", s.tcp_nodelay); B("tcp_keepalives", s.tcp_keepalives);
    I("addressfamily", s.address_family);
    S("loghost", s.loghost); S("pre_connect", s.pre_connect_cmd);
    S("username", s.user);
    B("username_from_env", s.username_from_env);
    S("termtype", s.termtype); S("termspeed", s.termspeed);
    I("proxy_type", s.proxy_type);
    S("proxy_host", s.proxy_host); I("proxy_port", s.proxy_port);
    S("proxy_exclude", s.proxy_exclude);
    B("even_proxy_localhost", s.even_proxy_localhost);
    I("proxy_dns", s.proxy_dns);
    S("proxy_username", s.proxy_user); S("proxy_password", s.proxy_pass);
    S("proxy_telnet_command", s.proxy_telnet_cmd);
    I("proxy_log", s.proxy_log);
    S("remote_cmd", s.remote_cmd);
    B("ssh_no_shell", s.ssh_no_shell); B("compression", s.compression);
    B("ssh_connection_sharing", s.ssh_sharing);
    B("sharing_upstream", s.ssh_sharing_upstream);
    B("sharing_downstream", s.ssh_sharing_downstream);
    I("sshprot", s.sshprot);
    S("kex_prefs", s.kex_prefs); B("try_gssapi_kex", s.try_gssapi_kex);
    I("rekey_time", s.rekey_time); I("gssapi_rekey", s.gssapi_rekey);
    S("rekey_data", s.rekey_data);
    S("hostkey_prefs", s.hostkey_prefs);
    B("prefer_known_hostkeys", s.prefer_known_hostkeys);
    S("cipher_prefs", s.cipher_prefs); B("ssh2_des_cbc", s.ssh2_des_cbc);
    B("ssh_show_banner", s.show_banner);
    B("ssh_no_userauth", s.no_userauth);
    B("ssh_no_trivial_userauth", s.no_trivial_userauth);
    B("tryagent", s.try_agent);
    B("try_tis_auth", s.try_tis); B("try_ki_auth", s.try_ki);
    B("agentfwd", s.agent_fwd); B("change_username", s.change_username);
    S("keyfile", s.key_file); S("detached_cert", s.detached_cert);
    S("auth_plugin", s.auth_plugin);
    B("try_gssapi_auth", s.try_gssapi_auth); B("gssapifwd", s.gssapi_fwd);
    S("gss_custom", s.gss_custom);
    B("nopty", s.nopty);
    B("x11_forward", s.x11); S("x11_display", s.x11_display);
    I("x11_auth", s.x11_auth);
    B("lport_acceptall", s.lport_acceptall);
    B("rport_acceptall", s.rport_acceptall);
    S("serline", s.serline); I("serspeed", s.serspeed);
    I("serdatabits", s.serdatabits); I("serstopbits", s.serstopbits);
    I("serparity", s.serparity); I("serflow", s.serflow);
    B("rfc_environ", s.rfc_environ); B("passive_telnet", s.passive_telnet);
    B("telnet_keyboard", s.telnet_keyboard);
    B("telnet_newline", s.telnet_newline);
    S("localusername", s.localusername);
    S("supdup_location", s.supdup_location);
    I("supdup_ascii", s.supdup_ascii);
    B("supdup_more", s.supdup_more); B("supdup_scroll", s.supdup_scroll);
    S("proxyjump", s.jump); S("extra_opts", s.extra_opts);
    for (int i = 0;; i++) {
        char key[32];
        g_snprintf(key, sizeof(key), "tunnel%d", i);
        g_autofree gchar *v =
            g_key_file_get_string(kf, "session", key, nullptr);
        if (!v) break;
        TunnelRule r;
        r.kind = v[0];
        std::string rest = v + 2;
        auto a = rest.find('|');
        r.source = rest.substr(0, a);
        r.destination = a == std::string::npos ? "" : rest.substr(a + 1);
        s.tunnels.push_back(r);
    }
    for (int i = 0;; i++) {
        char key[32];
        g_snprintf(key, sizeof(key), "env%d", i);
        g_autofree gchar *v =
            g_key_file_get_string(kf, "session", key, nullptr);
        if (!v) break;
        std::string e = v;
        auto t = e.find('\t');
        s.env_vars.emplace_back(e.substr(0, t),
                                t == std::string::npos ? "" : e.substr(t + 1));
    }
    for (int i = 0;; i++) {
        char key[32];
        g_snprintf(key, sizeof(key), "hostkey%d", i);
        g_autofree gchar *v =
            g_key_file_get_string(kf, "session", key, nullptr);
        if (!v) break;
        s.accepted_hostkeys.emplace_back(v);
    }
    for (int i = 0;; i++) {
        char key[32];
        g_snprintf(key, sizeof(key), "ttymode%d", i);
        g_autofree gchar *v =
            g_key_file_get_string(kf, "session", key, nullptr);
        if (!v) break;
        std::string e = v;
        auto t = e.find('\t');
        s.tty_modes.emplace_back(e.substr(0, t),
                                 t == std::string::npos ? "V" : e.substr(t + 1));
    }
    g_key_file_free(kf);
    *out = s;
    return true;
}

// -------------------------------------------- PuTTY key-sequence formats
// Ported from putty/terminal/terminal.c: format_function_key,
// format_arrow_key, format_small_keypad_key, format_numeric_keypad_key.

static int shift_bitmap(bool shift, bool ctrl, bool alt)
{
    int bitmap = (shift ? 1 : 0) + (alt ? 2 : 0) + (ctrl ? 4 : 0);
    if (bitmap) bitmap++;
    return bitmap;
}

static std::string fmt_arrow(int xkey, const Settings &s, bool app_cur,
                             bool shift, bool ctrl, bool alt)
{
    bool app_flg = app_cur;
    int bitmap = 0;
    if (s.sharrow_type == SHARROW_APPLICATION) {
        if (ctrl) app_flg = !app_flg;
    } else {
        bitmap = shift_bitmap(shift, ctrl, alt);
    }
    char buf[32];
    if (app_flg)
        g_snprintf(buf, sizeof(buf), "\x1BO%c", xkey);
    else if (bitmap)
        g_snprintf(buf, sizeof(buf), "\x1B[1;%d%c", bitmap, xkey);
    else
        g_snprintf(buf, sizeof(buf), "\x1B[%c", xkey);
    return buf;
}

// F1..F20, PuTTY format_function_key
static std::string fmt_function_key(int fn, const Settings &s, bool vt52,
                                    bool shift, bool ctrl, bool alt)
{
    static const int tilde_code[] = {
        -1, 11, 12, 13, 14, 15, 17, 18, 19, 20, 21,
        23, 24, 25, 26, 28, 29, 31, 32, 33, 34,
    };
    if (fn < 1 || fn > 20) return "";
    int index = fn;
    if (s.funky_type != FUNKY_XTERM_216 && s.funky_type != FUNKY_SCO) {
        if (shift && index <= 10) { shift = false; index += 10; }
    }
    int code = tilde_code[index];
    char buf[32];
    if (s.funky_type == FUNKY_SCO) {
        static const char sco[] =
            "MNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz@[\\]^_`{";
        int i = (fn >= 1 && fn <= 12) ? fn - 1 : 0;
        if (shift) i += 12;
        if (ctrl) i += 24;
        g_snprintf(buf, sizeof(buf), "\x1B[%c", sco[i]);
        return buf;
    }
    if ((vt52 || s.funky_type == FUNKY_VT100P) && code >= 11 && code <= 24) {
        int offt = (code > 15) + (code > 21);
        g_snprintf(buf, sizeof(buf), vt52 ? "\x1B%c" : "\x1BO%c",
                   code + 'P' - 11 - offt);
        return buf;
    }
    if (s.funky_type == FUNKY_LINUX && code >= 11 && code <= 15) {
        g_snprintf(buf, sizeof(buf), "\x1B[[%c", code + 'A' - 11);
        return buf;
    }
    if ((s.funky_type == FUNKY_XTERM || s.funky_type == FUNKY_XTERM_216) &&
        code >= 11 && code <= 14) {
        int bitmap =
            s.funky_type == FUNKY_XTERM_216
                ? shift_bitmap(shift, ctrl, alt) : 0;
        if (vt52)
            g_snprintf(buf, sizeof(buf), "\x1B%c", code + 'P' - 11);
        else if (bitmap)
            g_snprintf(buf, sizeof(buf), "\x1B[1;%d%c", bitmap,
                       code + 'P' - 11);
        else
            g_snprintf(buf, sizeof(buf), "\x1BO%c", code + 'P' - 11);
        return buf;
    }
    int bitmap = s.funky_type == FUNKY_XTERM_216
                     ? shift_bitmap(shift, ctrl, alt) : 0;
    if (bitmap)
        g_snprintf(buf, sizeof(buf), "\x1B[%d;%d~", code, bitmap);
    else
        g_snprintf(buf, sizeof(buf), "\x1B[%d~", code);
    return buf;
}

// Small keypad: 0 Home,1 Ins,2 Del,3 End,4 PgUp,5 PgDn — PuTTY order 1..6
static std::string fmt_small_keypad(int code, const Settings &s, bool vt52,
                                    bool app_keypad, bool shift, bool ctrl,
                                    bool alt)
{
    // code arrives as PuTTY code: 1 Home 2 Ins 3 Del 4 End 5 PgUp 6 PgDn
    if (s.funky_type == FUNKY_VT400 && code <= 6)
        code = "\0\2\1\4\5\3\6"[code];
    char buf[32];
    if (vt52 && code > 0 && code <= 6) {
        g_snprintf(buf, sizeof(buf), "\x1B%c", " HLMEIG"[code]);
    } else if (s.funky_type == FUNKY_SCO) {
        static const char codes[] = "HL.FIG";
        if (code == 3) return "\x7F";
        g_snprintf(buf, sizeof(buf), "\x1B[%c", codes[code - 1]);
    } else if ((code == 1 || code == 4) && s.rxvt_homeend) {
        return code == 1 ? "\x1B[H" : "\x1BOw";
    } else if (vt52) {
        g_snprintf(buf, sizeof(buf), "\x1B[%d~", code);
    } else {
        int bitmap = s.funky_type == FUNKY_XTERM_216
                         ? shift_bitmap(shift, ctrl, alt) : 0;
        if (bitmap)
            g_snprintf(buf, sizeof(buf), "\x1B[%d;%d~", code, bitmap);
        else
            g_snprintf(buf, sizeof(buf), "\x1B[%d~", code);
    }
    return buf;
}

// Numeric keypad char -> sequence (app keypad) / nethack letter
static std::string fmt_numeric_keypad(char key, const Settings &s,
                                      bool app_keypad, bool shift, bool ctrl)
{
    if (s.keypad_mode == 2 && key >= '1' && key <= '9') {
        static const char nh[] = "bjnh.lyku";
        char c = nh[key - '1'];
        if (ctrl && c != '.') c &= 0x1F;
        else if (shift && c != '.') c += 'A' - 'a';
        return std::string(1, c);
    }
    if (!app_keypad) return "";
    int xkey = 0;
    if (s.funky_type == FUNKY_VT400 ||
        (s.funky_type <= FUNKY_LINUX && app_keypad)) {
        switch (key) {
          case 'G': xkey = 'P'; break;
          case '/': xkey = 'Q'; break;
          case '*': xkey = 'R'; break;
          case '-': xkey = 'S'; break;
        }
    }
    if (app_keypad) {
        switch (key) {
          case '0': xkey = 'p'; break; case '1': xkey = 'q'; break;
          case '2': xkey = 'r'; break; case '3': xkey = 's'; break;
          case '4': xkey = 't'; break; case '5': xkey = 'u'; break;
          case '6': xkey = 'v'; break; case '7': xkey = 'w'; break;
          case '8': xkey = 'x'; break; case '9': xkey = 'y'; break;
          case '.': xkey = 'n'; break; case '\r': xkey = 'M'; break;
          case '+':
            xkey = s.funky_type == FUNKY_XTERM ? (shift ? 'l' : 'k')
                                               : (shift ? 'm' : 'l');
            break;
          case '/': if (s.funky_type == FUNKY_XTERM) xkey = 'o'; break;
          case '*': if (s.funky_type == FUNKY_XTERM) xkey = 'j'; break;
          case '-': if (s.funky_type == FUNKY_XTERM) xkey = 'm'; break;
        }
    }
    if (!xkey) return "";
    char buf[8];
    g_snprintf(buf, sizeof(buf), "\x1BO%c", xkey);
    return buf;
}

// -------------------------------------------------- session <-> VTE wiring

struct SessionCtx {
    PluginInstance *in;
    Session *sess;
    guint bell_source = 0;   // pending bell_unflash timeout, if any
};

static void sess_feed(SessionCtx *ctx, const std::string &seq)
{
    vte_terminal_feed_child(VTE_TERMINAL(ctx->sess->vte), seq.c_str(),
                            seq.size());
}

// key-press interception implementing the Keyboard panel.
static gboolean t9_paste_check(PluginInstance *in, GtkWidget *vte,
                               GdkEventKey *ev);
static gboolean sess_key_press(GtkWidget *widget, GdkEventKey *ev,
                               gpointer data)
{
    SessionCtx *ctx = static_cast<SessionCtx *>(data);
    const Settings &s = ctx->sess->settings;
    bool shift = ev->state & GDK_SHIFT_MASK;
    bool ctrl = ev->state & GDK_CONTROL_MASK;
    bool alt = ev->state & GDK_MOD1_MASK;

    // Clipboard: Ctrl+Shift+C / Ctrl+Insert copy, Ctrl+Shift+A select
    // all, Ctrl+Shift+V / Shift+Insert / Ctrl+Shift+Insert paste — with
    // Terminal9's multiline-paste confirmation (9paste).
    if (ctrl && shift && ev->keyval == GDK_KEY_C) {
        vte_terminal_copy_clipboard_format(VTE_TERMINAL(widget),
                                           VTE_FORMAT_TEXT);
        return TRUE;
    }
    if (ctrl && ev->keyval == GDK_KEY_Insert && !shift) {
        vte_terminal_copy_clipboard_format(VTE_TERMINAL(widget),
                                           VTE_FORMAT_TEXT);
        return TRUE;
    }
    if (ctrl && shift && ev->keyval == GDK_KEY_A) {
        vte_terminal_select_all(VTE_TERMINAL(widget));
        return TRUE;
    }
    if ((ctrl && shift && (ev->keyval == GDK_KEY_V ||
                           ev->keyval == GDK_KEY_Insert)) ||
        (shift && !ctrl && ev->keyval == GDK_KEY_Insert)) {
        if (!t9_paste_check(ctx->in, widget, ev))
            vte_terminal_paste_clipboard(VTE_TERMINAL(widget));
        return TRUE;
    }

    // Backspace -> ^H vs ^?  (VTE default sends ^?; honour the setting
    // explicitly so saved sessions behave identically.)
    if (ev->keyval == GDK_KEY_BackSpace) {
        sess_feed(ctx, s.bksp_is_delete ? "\x7F" : "\x08");
        return TRUE;
    }
    // Telnet "Return sends New Line" => CR LF.
    if ((ev->keyval == GDK_KEY_Return || ev->keyval == GDK_KEY_KP_Enter) &&
        s.proto == PROTO_TELNET && s.telnet_newline) {
        sess_feed(ctx, "\r\n");
        return TRUE;
    }
    // Arrows.
    int xkey = 0;
    switch (ev->keyval) {
      case GDK_KEY_Up: xkey = 'A'; break;
      case GDK_KEY_Down: xkey = 'B'; break;
      case GDK_KEY_Right: xkey = 'C'; break;
      case GDK_KEY_Left: xkey = 'D'; break;
    }
    if (xkey) {
        sess_feed(ctx, fmt_arrow(xkey, s, s.app_cursor, shift, ctrl, alt));
        return TRUE;
    }
    // F1..F12.
    if (ev->keyval >= GDK_KEY_F1 && ev->keyval <= GDK_KEY_F12) {
        sess_feed(ctx,
                  fmt_function_key(ev->keyval - GDK_KEY_F1 + 1, s, false,
                                   shift, ctrl, alt));
        return TRUE;
    }
    // Small keypad cluster.
    int skk = 0;
    switch (ev->keyval) {
      case GDK_KEY_Home: case GDK_KEY_KP_Home: skk = 1; break;
      case GDK_KEY_Insert: case GDK_KEY_KP_Insert: skk = 2; break;
      case GDK_KEY_Delete: case GDK_KEY_KP_Delete: skk = 3; break;
      case GDK_KEY_End: case GDK_KEY_KP_End: skk = 4; break;
      case GDK_KEY_Page_Up: case GDK_KEY_KP_Page_Up: skk = 5; break;
      case GDK_KEY_Page_Down: case GDK_KEY_KP_Page_Down: skk = 6; break;
    }
    if (skk) {
        sess_feed(ctx, fmt_small_keypad(skk, s, false,
                                        s.keypad_mode == 1, shift, ctrl,
                                        alt));
        return TRUE;
    }
    // NetHack keypad digit mapping.
    if (s.keypad_mode == 2 &&
        ev->keyval >= GDK_KEY_KP_1 && ev->keyval <= GDK_KEY_KP_9) {
        char key = '0' + (ev->keyval - GDK_KEY_KP_0);
        sess_feed(ctx,
                  fmt_numeric_keypad(key, s, s.keypad_mode == 1, shift,
                                     ctrl));
        return TRUE;
    }
    return FALSE;
}

// ---------------------------------------------------------- bell handling

static gboolean bell_unflash(gpointer data)
{
    SessionCtx *ctx = static_cast<SessionCtx *>(data);
    ctx->bell_source = 0;
    Session *sess = ctx->sess;
    if (sess->bell_flashing) {
        vte_terminal_set_colors(VTE_TERMINAL(sess->vte), &sess->saved_fg,
                                &sess->saved_bg, nullptr, 0);
        sess->bell_flashing = false;
    }
    return G_SOURCE_REMOVE;
}

static void sess_bell(VteTerminal *term, gpointer data)
{
    SessionCtx *ctx = static_cast<SessionCtx *>(data);
    Session *sess = ctx->sess;
    const Settings &s = sess->settings;
    if (s.beep == BELL_DISABLED) return;

    // Bell-overload suppression (PuTTY Terminal/Bell panel).
    if (s.bellovl) {
        gint64 now = g_get_monotonic_time();
        if (now < sess->bell_muted_until) return;
        if (sess->bell_window_start == 0 ||
            now - sess->bell_window_start > (gint64)s.bellovl_t * G_USEC_PER_SEC) {
            sess->bell_window_start = now;
            sess->bell_count = 0;
        }
        if (++sess->bell_count >= s.bellovl_n) {
            sess->bell_muted_until =
                now + (gint64)s.bellovl_s * G_USEC_PER_SEC;
            sess->bell_count = 0;
            sess->bell_window_start = 0;
            return;
        }
    }

    if (s.beep == BELL_VISUAL) {
        // Visual bell: briefly flash the terminal (invert fg/bg).
        if (!sess->bell_flashing) {
            sess->bell_flashing = true;
            GdkRGBA fg = sess->saved_bg, bg = sess->saved_fg;
            vte_terminal_set_colors(term, &fg, &bg, nullptr, 0);
            ctx->bell_source = g_timeout_add(100, bell_unflash, ctx);
        }
    }
    // BELL_DEFAULT: VTE audible bell already handles it.
}

static void sess_title_changed(VteTerminal *term, gpointer data)
{
    SessionCtx *ctx = static_cast<SessionCtx *>(data);
    if (ctx->sess->settings.no_remote_wintitle) return;
    const gchar *t = vte_terminal_get_window_title(term);
    if (t && *t && ctx->sess->label)
        gtk_label_set_text(GTK_LABEL(ctx->sess->label), t);
}

// ----------------------------------------------------- spawn construction

// Build `ssh` argv for PROTO_SSH.
static void build_ssh_argv(const Settings &s, std::vector<char *> &argv,
                           PluginInstance *in, std::string *err)
{
    argv.push_back(const_cast<char *>("ssh"));
    if (s.address_family == ADDR_IPV4) argv.push_back(const_cast<char *>("-4"));
    if (s.address_family == ADDR_IPV6) argv.push_back(const_cast<char *>("-6"));
    argv.push_back(const_cast<char *>("-p"));
    argv.push_back(g_strdup_printf("%d", s.port));

    auto o = [&](const std::string &opt) {
        argv.push_back(const_cast<char *>("-o"));
        argv.push_back(g_strdup(opt.c_str()));
    };
    o(std::string("TCPKeepAlive=") +
      (s.tcp_keepalives ? "yes" : "no"));
    o(std::string("ClearAllForwardings=no"));
    if (s.ping_interval > 0) {
        o("ServerAliveInterval=" + std::to_string(s.ping_interval));
        o("ServerAliveCountMax=3");
    }
    if (s.compression) argv.push_back(const_cast<char *>("-C"));
    if (s.agent_fwd) argv.push_back(const_cast<char *>("-A"));
    if (s.x11)
        argv.push_back(const_cast<char *>(s.x11_auth == X11_XDM ? "-Y" : "-X"));
    if (!s.x11_display.empty())
        o("XAuthLocation=" + s.x11_display);
    if (s.nopty) argv.push_back(const_cast<char *>("-T"));
    if (s.ssh_no_shell) argv.push_back(const_cast<char *>("-N"));
    if (!s.kex_prefs.empty())
        o("KexAlgorithms=" + s.kex_prefs);
    if (!s.hostkey_prefs.empty())
        o("HostKeyAlgorithms=" + s.hostkey_prefs);
    if (!s.cipher_prefs.empty() || s.ssh2_des_cbc) {
        std::string c = s.cipher_prefs;
        if (s.ssh2_des_cbc) c += (c.empty() ? "+" : ",+") + std::string("3des-cbc");
        o("Ciphers=" + c);
    }
    if (!s.try_agent)
        o("IdentityAgent=none");
    if (!s.try_ki || !s.try_tis)
        o("KbdInteractiveAuthentication=" +
          std::string(s.try_ki || s.try_tis ? "yes" : "no"));
    if (s.no_userauth) o("PreferredAuthentications=none");
    if (!s.show_banner) o("LogLevel=QUIET");
    if (s.try_gssapi_auth) o("GSSAPIAuthentication=yes");
    if (s.try_gssapi_kex) o("GSSAPIKeyExchange=yes");
    if (s.gssapi_fwd) o("GSSAPIDelegateCredentials=yes");
    if (!s.key_file.empty()) {
        argv.push_back(const_cast<char *>("-i"));
        argv.push_back(g_strdup(s.key_file.c_str()));
        argv.push_back(const_cast<char *>("-o"));
        argv.push_back(g_strdup("IdentitiesOnly=yes"));
    }
    if (!s.detached_cert.empty())
        o("CertificateFile=" + s.detached_cert);
    if (s.ssh_sharing) {
        o("ControlMaster=auto");
        o("ControlPath=~/.ssh/cm-%C");
        o("ControlPersist=10m");
    }
    if (!s.jump.empty()) {
        argv.push_back(const_cast<char *>("-J"));
        argv.push_back(g_strdup(s.jump.c_str()));
    }
    if (s.rekey_time > 0)
        o("RekeyLimit=default " + std::to_string(s.rekey_time) + "m");
    else if (!s.rekey_data.empty() && s.rekey_data != "0")
        o("RekeyLimit=" + s.rekey_data);
    if (s.lport_acceptall) argv.push_back(const_cast<char *>("-g"));
    if (!s.env_vars.empty()) {
        std::string sv;
        for (auto &e : s.env_vars)
            sv += (sv.empty() ? "" : " ") + e.first;
        o("SendEnv=" + sv);
        for (auto &e : s.env_vars)
            o("SetEnv=" + e.first + "=" + e.second);
    }
    // Proxy -> -o ProxyCommand
    std::string pcmd;
    bool excluded = false;
    if (!s.proxy_exclude.empty()) {
        size_t p = 0;
        while (p <= s.proxy_exclude.size()) {
            auto comma = s.proxy_exclude.find(',', p);
            std::string pat = s.proxy_exclude.substr(
                p, comma == std::string::npos ? comma : comma - p);
            // trim spaces
            auto a = pat.find_first_not_of(" \t");
            auto b = pat.find_last_not_of(" \t");
            if (a != std::string::npos) {
                pat = pat.substr(a, b - a + 1);
                if (fnmatch(pat.c_str(), s.host.c_str(), 0) == 0 ||
                    pat == s.host)
                    excluded = true;
                // local host check
                if (pat == "localhost" || pat == "127.*" ||
                    pat == "[::1]") {
                    if (s.host == "localhost" ||
                        s.host.rfind("127.", 0) == 0 || s.host == "::1")
                        excluded = !s.even_proxy_localhost;
                }
            }
            if (comma == std::string::npos) break;
            p = comma + 1;
        }
    }
    bool is_local = (s.host == "localhost" ||
                     s.host.rfind("127.", 0) == 0 || s.host == "::1");
    if (is_local && !s.even_proxy_localhost) excluded = true;

    if (!excluded && s.proxy_type != PROXY_NONE && !s.proxy_host.empty() &&
        !is_local) {
        char pb[64];
        g_snprintf(pb, sizeof(pb), "%s:%d", s.proxy_host.c_str(),
                   s.proxy_port);
        std::string ph = pb;
        bool have_nc = have_binary("nc");
        bool have_socat = have_binary("socat");
        bool verbose = (s.proxy_log == TRI_ON);
        switch (s.proxy_type) {
          case PROXY_SOCKS4:
            if (have_nc) {
                pcmd = "nc -X 4 -x " + ph + (verbose ? " -v" : "") +
                       " %h %p";
                if (!s.proxy_user.empty())
                    pcmd = "nc -X 4 -x " + ph + " -P " + s.proxy_user +
                           " %h %p";
            } else if (have_socat) {
                pcmd = "socat STDIO SOCKS4:" + ph + ":%h:%p";
            }
            break;
          case PROXY_SOCKS5:
            if (have_nc) {
                pcmd = "nc -X 5 -x " + ph + (verbose ? " -v" : "") +
                       " %h %p";
                if (!s.proxy_user.empty())
                    pcmd = "nc -X 5 -x " + ph + " -P " + s.proxy_user +
                           " %h %p";
            } else if (have_socat) {
                pcmd = "socat STDIO SOCKS5:" + ph + ":%h:%p,socksport=" +
                       std::to_string(s.proxy_port);
                if (!s.proxy_user.empty())
                    pcmd += ",socksuser=" + s.proxy_user +
                            ",sockspassword=" + s.proxy_pass;
            }
            break;
          case PROXY_HTTP:
            if (have_nc) {
                pcmd = "nc -X connect -x " + ph +
                       (verbose ? " -v" : "") + " %h %p";
                if (!s.proxy_user.empty())
                    pcmd = "nc -X connect -x " + ph + " -P " +
                           s.proxy_user + " %h %p";
            } else if (have_socat) {
                pcmd = "socat STDIO PROXY:" + ph + ":%h:%p,proxyport=" +
                       std::to_string(s.proxy_port);
                if (!s.proxy_user.empty())
                    pcmd += ",proxyauth=" + s.proxy_user + ":" +
                            s.proxy_pass;
            }
            break;
          case PROXY_TELNET:
            if (have_nc) {
                std::string cmd = s.proxy_telnet_cmd;
                // PuTTY %host %port substitution
                auto rep = [&](const char *k, const std::string &v) {
                    size_t p;
                    while ((p = cmd.find(k)) != std::string::npos)
                        cmd.replace(p, strlen(k), v);
                };
                rep("%host", "%h");
                rep("%port", "%p");
                pcmd = "nc " + ph + (verbose ? " -v" : "") +
                       " -c 'echo \"" + cmd + "\"'";
            }
            break;
          case PROXY_LOCAL:
            if (!s.proxy_telnet_cmd.empty()) {
                pcmd = s.proxy_telnet_cmd;
                auto rep = [&](const char *k, const std::string &v) {
                    size_t p;
                    while ((p = pcmd.find(k)) != std::string::npos)
                        pcmd.replace(p, strlen(k), v);
                };
                rep("%host", "%h");
                rep("%port", "%p");
            }
            break;
        }
        if (pcmd.empty())
            *err = "Proxy needs `nc` (netcat) or `socat` installed";
        else if (s.proxy_dns == TRI_OFF && have_nc &&
                 s.proxy_type != PROXY_LOCAL) {
            // "Do DNS lookup at proxy end: No" — resolve the target
            // locally and feed the proxy the literal IP instead.
            struct addrinfo hints {}, *res = nullptr;
            hints.ai_family =
                s.address_family == ADDR_IPV4 ? AF_INET
                : s.address_family == ADDR_IPV6 ? AF_INET6 : AF_UNSPEC;
            hints.ai_socktype = SOCK_STREAM;
            if (getaddrinfo(s.host.c_str(), nullptr, &hints, &res) == 0 &&
                res) {
                char ip[INET6_ADDRSTRLEN] = {};
                void *addr = res->ai_family == AF_INET
                    ? (void *)&((struct sockaddr_in *)res->ai_addr)
                          ->sin_addr
                    : (void *)&((struct sockaddr_in6 *)res->ai_addr)
                          ->sin6_addr;
                if (inet_ntop(res->ai_family, addr, ip, sizeof(ip))) {
                    size_t p;
                    while ((p = pcmd.find("%h")) != std::string::npos)
                        pcmd.replace(p, 2, ip);
                }
                freeaddrinfo(res);
            }
            o("ProxyCommand=" + pcmd);
        } else {
            o("ProxyCommand=" + pcmd);
        }
    }

    if (!s.loghost.empty())
        o("HostKeyAlias=" + s.loghost);
    for (auto &t : s.tunnels) {
        argv.push_back(const_cast<char *>(
            t.kind == 'L' ? "-L" : t.kind == 'R' ? "-R" : "-D"));
        std::string spec = t.source;
        if (t.kind == 'R' && s.rport_acceptall &&
            spec.find(':') == std::string::npos)
            spec = "*:" + spec;
        if (t.kind == 'L' && s.lport_acceptall &&
            spec.find(':') == std::string::npos)
            spec = "*:" + spec;
        if (!t.destination.empty())
            spec += ":" + t.destination;
        argv.push_back(g_strdup(spec.c_str()));
    }
    if (!s.extra_opts.empty()) {
        gint argc = 0;
        gchar **parts = nullptr;
        if (g_shell_parse_argv(s.extra_opts.c_str(), &argc, &parts,
                               nullptr))
            for (int i = 0; i < argc; i++)
                argv.push_back(parts[i]);
    }
    std::string dest =
        s.user.empty() ? s.host : s.user + "@" + s.host;
    argv.push_back(g_strdup(dest.c_str()));
    if (!s.remote_cmd.empty()) {
        argv.push_back(const_cast<char *>("--"));
        argv.push_back(g_strdup(s.remote_cmd.c_str()));
    }
}

// Build socat argv for PROTO_SERIAL: the serial line is the second
// address, STDIO the first (rawer so bytes pass through untouched).
static void build_serial_argv(const Settings &s,
                              std::vector<char *> &argv,
                              std::string *err)
{
    if (!have_binary("socat")) {
        *err = "Serial connections need `socat` installed";
        return;
    }
    std::string opts = s.serline + ",b" + std::to_string(s.serspeed) +
                       ",cs" + std::to_string(s.serdatabits) + ",rawer";
    if (s.serstopbits == 2) opts += ",cstopb";
    if (s.serparity == PAR_ODD) opts += ",parenb,parodd";
    else if (s.serparity == PAR_EVEN) opts += ",parenb";
    if (s.serflow == FLOW_XONXOFF) opts += ",ixon,ixoff";
    else if (s.serflow == FLOW_RTSCTS) opts += ",crtscts";
    else if (s.serflow == FLOW_DSRDTR) opts += ",cdtrdsr";
    argv.push_back(const_cast<char *>("socat"));
    argv.push_back(const_cast<char *>("STDIO,rawer"));
    argv.push_back(g_strdup(opts.c_str()));
}

// Shell-quote one arg for embedding in a sh -c script.
static std::string shq(const std::string &in)
{
    std::string out = "'";
    for (char c : in) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    return out + "'";
}

// Build rlogin argv: the protocol handshake is 4 NUL-terminated fields
// (nul, local-user, nul, remote-user, nul, termtype/speed, nul) sent on
// connect — see otherbackends/rlogin.c. Injected via printf, then cat
// relays the pty into socat.
static void build_rlogin_argv(const Settings &s,
                              std::vector<char *> &argv,
                              std::string *err)
{
    if (!have_binary("socat")) {
        *err = "Rlogin needs `socat` installed";
        return;
    }
    std::string lu =
        s.localusername.empty() ? g_get_user_name() : s.localusername;
    std::string ru = s.user.empty() ? lu : s.user;
    std::string term = s.termtype.empty() ? "xterm" : s.termtype;
    std::string speed = "38400";
    auto comma = s.termspeed.find(',');
    if (comma != std::string::npos)
        speed = s.termspeed.substr(0, comma);
    std::string script =
        "{ printf '\\000" + lu + "\\000" + ru + "\\000" + term + "/" +
        speed + "\\000'; exec cat; } | socat STDIO TCP:" + s.host + ":" +
        std::to_string(s.port);
    argv.push_back(const_cast<char *>("sh"));
    argv.push_back(const_cast<char *>("-c"));
    argv.push_back(g_strdup(script.c_str()));
}

// Build SUPDUP argv: send the six 36-bit config words (packed as 6-bit
// bytes, otherbackends/supdup.c), then relay the pty. Server output
// uses %TD display codes; a tiny embedded python filter translates them
// to ANSI (the mapping PuTTY's term_out_supdup uses). The location
// string goes after the first server byte (Symbolics quirk).
static void supdup_pack36(std::string &out, unsigned long long w)
{
    for (int i = 5; i >= 0; i--)
        out += (char)((w >> (i * 6)) & 077);
}

static const char supdup_filter_py[] = R"PY(
import sys
i=sys.stdin.buffer;o=sys.stdout.buffer
ARGC={0o200:4,0o201:2,0o217:2,0o215:1,0o223:1,0o224:1,0o225:1,0o226:1}
code=0;need=0;args=[]
while True:
    b=i.read(1)
    if not b:break
    c=b[0]
    if need>0:
        args.append(c)
        if len(args)<need:continue
        if code==0o200:o.write(b'\x1b[%d;%dH'%(args[2]+1,args[3]+1))
        elif code in(0o201,0o217):o.write(b'\x1b[%d;%dH'%(args[0]+1,args[1]+1))
        elif code==0o215:o.write(bytes([args[0]]))
        elif code==0o223:o.write(b'\x1b[%dL'%args[0])
        elif code==0o224:o.write(b'\x1b[%dM'%args[0])
        elif code==0o225:o.write(b'\x1b[%d@'%args[0])
        elif code==0o226:o.write(b'\x1b[%dP'%args[0])
        o.flush();need=0;args=[]
        continue
    if c>=0o200:
        code=c;need=ARGC.get(c,0);args=[]
        if need:continue
        if code==0o202:o.write(b'\x1b[J')
        elif code==0o203:o.write(b'\x1b[K')
        elif code==0o204:o.write(b'\x1b[X')
        elif code==0o207:o.write(b'\r\n\x1b[K')
        elif code==0o210 or code==0o214:pass
        elif code==0o211:o.write(b'\x08')
        elif code==0o212:o.write(b'\x0a')
        elif code==0o213:o.write(b'\x0d')
        elif code==0o216:o.write(b'\x1b[C')
        elif code==0o220:o.write(b'\x1b[2J\x1b[H')
        elif code==0o221:o.write(b'\x07')
        elif code==0o227:o.write(b'\x1b[7m')
        elif code==0o230:o.write(b'\x1b[m')
        o.flush()
        continue
    if 0o40<=c<0o177 or c in(0o12,0o15,0o11,0o07):
        o.write(b)
        o.flush()
)PY";

static void build_supdup_argv(const Settings &s,
                              std::vector<char *> &argv,
                              PluginInstance *in, std::string *err)
{
    if (!have_binary("socat")) {
        *err = "SUPDUP needs `socat` installed";
        return;
    }
    const unsigned long long TOERS = 0040000000000ULL,
        TOMVB = 0010000000000ULL, TOSAI = 0004000000000ULL,
        TOSA1 = 0002000000000ULL, TOMVU = 0000400000000ULL,
        TOMOR = 0000200000000ULL, TOROL = 0000100000000ULL,
        TOLWR = 0000020000000ULL, TOFCI = 0000010000000ULL,
        TOLID = 0000002000000ULL, TOCID = 0000001000000ULL,
        TPCBS = 0000000000040ULL, TPORS = 0000000000010ULL,
        WORDS = 0777773000000ULL, TCTYP = 7, TTYROL = 1;
    unsigned long long ttyopt =
        TOERS | TOMVB | TOMVU | TOLWR | TOFCI | TOLID | TOCID | TPCBS |
        TPORS | (s.supdup_scroll ? TOROL : 0) |
        (s.supdup_more ? TOMOR : 0) |
        (s.supdup_ascii != SUP_ASCII ? (TOSAI | TOSA1) : 0);
    std::string blob;
    supdup_pack36(blob, WORDS);
    supdup_pack36(blob, TCTYP);
    supdup_pack36(blob, ttyopt);
    supdup_pack36(blob, (unsigned long long)s.rows);
    supdup_pack36(blob, (unsigned long long)(s.cols - 1));
    supdup_pack36(blob, TTYROL);
    // Location string (%TLTD = 0300 0302 + NUL-terminated string) is
    // sent right after the config words — close enough to PuTTY's
    // "after first server byte" timing for ITS servers.
    std::string payload = blob;
    payload += (char)0300;
    payload += (char)0302;
    payload += s.supdup_location + '\0';
    std::string esc;
    for (unsigned char c : payload) {
        char b[8];
        g_snprintf(b, sizeof(b), "\\%03o", c);
        esc += b;
    }
    // write the TD->ANSI filter into the data dir once
    std::string fp = std::string(in->data_dir ? in->data_dir : "/tmp") +
                     "/supdup-tty.py";
    if (!g_file_test(fp.c_str(), G_FILE_TEST_EXISTS))
        g_file_set_contents(fp.c_str(), supdup_filter_py, -1, nullptr);
    std::string py = have_binary("python3")
                         ? "python3 -u " + shq(fp)
                         : "cat";
    std::string script =
        "{ printf '" + esc + "'; exec cat; } | socat STDIO TCP:" +
        s.host + ":" + std::to_string(s.port) + " | " + py;
    argv.push_back(const_cast<char *>("sh"));
    argv.push_back(const_cast<char *>("-c"));
    argv.push_back(g_strdup(script.c_str()));
}

// telnet / raw / generic tcp protos
static void build_tcp_argv(const Settings &s,
                           std::vector<char *> &argv, const char *tool,
                           const char *desc)
{
    argv.push_back(const_cast<char *>(tool));
    argv.push_back(g_strdup(s.host.c_str()));
    argv.push_back(g_strdup_printf("%d", s.port));
    (void)desc;
}

// --------------------------------------------------------- VTE per-session

static const char *const encodings[] = {
    "UTF-8",
    "ISO-8859-1", "ISO-8859-2", "ISO-8859-3", "ISO-8859-4",
    "ISO-8859-5", "ISO-8859-6", "ISO-8859-7", "ISO-8859-8",
    "ISO-8859-9", "ISO-8859-10", "ISO-8859-11", "ISO-8859-13",
    "ISO-8859-14", "ISO-8859-15", "ISO-8859-16",
    "WINDOWS-1250", "WINDOWS-1251", "WINDOWS-1252", "WINDOWS-1253",
    "WINDOWS-1254", "WINDOWS-1255", "WINDOWS-1256", "WINDOWS-1257",
    "WINDOWS-1258",
    "IBM437", "IBM850", "IBM852", "IBM855", "IBM866", "IBM862", "IBM869",
    "KOI8-R", "KOI8-U", "KOI8-T", "PT154", "ARMSCII-8",
    "MAC-CYRILLIC", "MAC-ROMAN", "MAC-UKRAINIAN", "MAC-GREEK",
    "MAC-CENTRALEUROPE", "MAC-TURKISH", "MAC-CROATIAN", "MAC-ICELAND",
    "MAC-ROMANIAN", "MAC-HEBREW", "MAC-ARABIC", "MAC-FARSI",
    "BIG5", "BIG5-HKSCS", "EUC-JP", "SHIFT_JIS", "CP932",
    "EUC-KR", "UHC", "JOHAB", "EUC-CN", "GBK", "GB18030",
    "TIS-620", "ISO-IR-166", "VISCII", "TCVN",
    "GEORGIAN-ACADEMY", "GEORGIAN-PS", "HP-ROMAN8", "MULELAO-1",
    "DEC-MCS", "NEXTSTEP",
    nullptr,
};

void apply_terminal_settings(SessionCtx *ctx)
{
    Session *sess = ctx->sess;
    const Settings &s = sess->settings;
    VteTerminal *term = VTE_TERMINAL(sess->vte);

    vte_terminal_set_scrollback_lines(term, s.scrollback);
    vte_terminal_set_scroll_on_keystroke(term, s.scroll_on_key);
    vte_terminal_set_scroll_on_output(term, s.scroll_on_disp);
    if (!s.encoding.empty())
        vte_terminal_set_encoding(term, s.encoding.c_str(), nullptr);
    vte_terminal_set_audible_bell(term, s.beep == BELL_DEFAULT);
    vte_terminal_set_size(term, s.cols > 0 ? s.cols : 80,
                          s.rows > 0 ? s.rows : 24);
    if (!s.font.empty()) {
        PangoFontDescription *fd =
            pango_font_description_from_string(s.font.c_str());
        if (fd) {
            vte_terminal_set_font(term, fd);
            pango_font_description_free(fd);
        }
    }
    vte_terminal_set_cursor_shape(
        term,
        s.cursor == CURSOR_UNDERLINE ? VTE_CURSOR_SHAPE_UNDERLINE
        : s.cursor == CURSOR_IBEAM ? VTE_CURSOR_SHAPE_IBEAM
                                  : VTE_CURSOR_SHAPE_BLOCK);
    vte_terminal_set_cursor_blink_mode(
        term, s.cursor_blink ? VTE_CURSOR_BLINK_SYSTEM
                             : VTE_CURSOR_BLINK_OFF);
    vte_terminal_set_bold_is_bright(term, s.bold_style != BOLD_FONT);
    vte_terminal_set_mouse_autohide(term, s.hide_mouseptr);
    vte_terminal_set_cjk_ambiguous_width(term, s.cjk_wide ? 2 : 1);
#if VTE_CHECK_VERSION(0,60,0)
    vte_terminal_set_enable_bidi(term, !s.no_bidi);
    vte_terminal_set_enable_shaping(term, !s.no_arabicshaping);
#endif
#if VTE_CHECK_VERSION(0,78,0)
    vte_terminal_set_enable_sixel(term, TRUE);
#endif
    vte_terminal_set_backspace_binding(
        term, s.bksp_is_delete ? VTE_ERASE_ASCII_DELETE
                               : VTE_ERASE_ASCII_BACKSPACE);
    vte_terminal_set_delete_binding(term,
                                    VTE_ERASE_DELETE_SEQUENCE);
    if (!s.word_exceptions.empty())
        vte_terminal_set_word_char_exceptions(
            term, s.word_exceptions.c_str());
    if (s.use_colors) {
        GdkRGBA fg {}, bg {};
        gdk_rgba_parse(&fg, s.fg.c_str());
        gdk_rgba_parse(&bg, s.bg.c_str());
        vte_terminal_set_colors(term, &fg, &bg, nullptr, 0);
        sess->saved_fg = fg;
        sess->saved_bg = bg;
    } else {
        gdk_rgba_parse(&sess->saved_fg, "#f8e45c");
        gdk_rgba_parse(&sess->saved_bg, "#1e1e1e");
    }
    if (s.use_cursor_color) {
        GdkRGBA cc {};
        gdk_rgba_parse(&cc, s.cursor_bg.c_str());
        vte_terminal_set_color_cursor(term, &cc);
    }
    // initial DEC modes
    std::string init;
    init += s.wrap_mode ? "\x1B[?7h" : "\x1B[?7l";
    init += s.dec_om ? "\x1B[?6h" : "\x1B[?6l";
    init += s.app_cursor ? "\x1B[?1h" : "\x1B[?1l";
    init += s.keypad_mode == 1 ? "\x1B=" : "\x1B>";
    if (s.lfhascr) init += "\x1B[20h";   // LNM
    vte_terminal_feed(term, init.c_str(), init.size());
}

// --------------------------------------------------------- session mgmt

void refresh_saved_sessions(PluginInstance *in)
{
    if (!in->saved_list) return;
    clear_listbox(in->saved_list);
    std::vector<std::string> names;
    GDir *dir = g_dir_open(sessions_dir(in).c_str(), 0, nullptr);
    if (dir) {
        while (const gchar *name = g_dir_read_name(dir))
            names.emplace_back(name);
        g_dir_close(dir);
    }
    std::sort(names.begin(), names.end());
    for (const auto &name : names) {
        GtkWidget *label = gtk_label_new(name.c_str());
        gtk_label_set_xalign(GTK_LABEL(label), 0.0);
        gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
        gtk_widget_set_tooltip_text(label, name.c_str());
        gtk_list_box_insert(GTK_LIST_BOX(in->saved_list), label, -1);
    }
    gtk_widget_show_all(in->saved_list);
}

void clear_listbox(GtkWidget *lb)
{
    if (!lb) return;
    GList *rows = gtk_container_get_children(GTK_CONTAINER(lb));
    for (GList *n = rows; n; n = n->next)
        gtk_widget_destroy(GTK_WIDGET(n->data));
    g_list_free(rows);
}

static void sess_close_tab(PluginInstance *in, Session *sess);

static void on_tab_close(GtkButton *btn, gpointer data)
{
    SessionCtx *ctx = static_cast<SessionCtx *>(data);
    sess_close_tab(ctx->in, ctx->sess);
    (void)btn;
}

static bool confirm_close(PluginInstance *in, Session *sess)
{
    if (!sess->settings.warn_on_close || sess->pid <= 0)
        return true;
    GtkWidget *dlg = gtk_message_dialog_new(
        GTK_WINDOW(in->window), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING,
        GTK_BUTTONS_NONE, "This session is still running.");
    gtk_message_dialog_format_secondary_text(
        GTK_MESSAGE_DIALOG(dlg), "Close anyway?");
    gtk_dialog_add_buttons(GTK_DIALOG(dlg), "Cancel", GTK_RESPONSE_CANCEL,
                           "Close", GTK_RESPONSE_ACCEPT, nullptr);
    int r = gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
    return r == GTK_RESPONSE_ACCEPT;
}

static void sess_close_tab(PluginInstance *in, Session *sess)
{
    if (sess->closing) return;   /* re-entry via child-exited */
    if (!confirm_close(in, sess)) return;
    sess->closing = true;
    /* fetch ctx and detach all its vte signal handlers before removing
     * the page — the page destroy kills sess->vte, and a signal firing
     * on a finalized widget (or reading data off it) is a UAF */
    SessionCtx *ctx = static_cast<SessionCtx *>(
        g_object_get_data(G_OBJECT(sess->vte), "ctx"));
    g_signal_handlers_disconnect_by_data(sess->vte, ctx);
    if (ctx->bell_source) {
        g_source_remove(ctx->bell_source);
        ctx->bell_source = 0;
    }
    int idx = gtk_notebook_page_num(GTK_NOTEBOOK(in->notebook),
                                    sess->scroll);
    if (idx >= 0)
        gtk_notebook_remove_page(GTK_NOTEBOOK(in->notebook), idx);
    if (sess->pid > 0) {
        kill(static_cast<pid_t>(sess->pid), SIGHUP);
        g_spawn_close_pid(sess->pid);
    }
    delete ctx;
    in->sessions.erase(
        std::remove(in->sessions.begin(), in->sessions.end(), sess),
        in->sessions.end());
    delete sess;
}

static void on_child_exit(VteTerminal *term, gint status, gpointer data)
{
    SessionCtx *ctx = static_cast<SessionCtx *>(data);
    Session *sess = ctx->sess;
    if (sess->closing) return;
    sess->pid = -1;
    term_announce(
        ctx->in, "session exited (status " + std::to_string(status) + "): " +
                     gtk_label_get_text(GTK_LABEL(sess->label)));
    int coe = sess->settings.close_on_exit;
    bool clean = (status == 0);
    if (coe == CLOSE_ALWAYS || (coe == CLOSE_CLEAN && clean)) {
        sess_close_tab(ctx->in, sess);
    } else if (sess->label) {
        std::string t = std::string("[closed] ") +
                        gtk_label_get_text(GTK_LABEL(sess->label));
        gtk_label_set_text(GTK_LABEL(sess->label), t.c_str());
    }
    (void)term;
}

// log filename &Y &M &D &T &H &P expansion (PuTTY logging_filename)
static std::string expand_log_name(const std::string &tmpl,
                                   const Settings &s)
{
    char y[8], m[8], d[8], t[16];
    time_t now = time(nullptr);
    struct tm tmv;
    localtime_r(&now, &tmv);
    g_snprintf(y, sizeof(y), "%04d", tmv.tm_year + 1900);
    g_snprintf(m, sizeof(m), "%02d", tmv.tm_mon + 1);
    g_snprintf(d, sizeof(d), "%02d", tmv.tm_mday);
    g_snprintf(t, sizeof(t), "%02d%02d%02d", tmv.tm_hour, tmv.tm_min,
               tmv.tm_sec);
    std::string out = tmpl;
    auto rep = [&](const char *k, const std::string &v) {
        size_t p;
        while ((p = out.find(k)) != std::string::npos)
            out.replace(p, strlen(k), v);
    };
    rep("&Y", y); rep("&M", m); rep("&D", d); rep("&T", t);
    rep("&H", s.host);
    rep("&P", std::to_string(s.port));
    return out;
}

// Returns false if the user cancelled the "file exists" prompt.
static bool prepare_log_file(PluginInstance *in, const Settings &s,
                             std::string *path, bool *append)
{
    if (s.log_type == LOG_NONE || s.log_file.empty()) return true;
    std::string p = expand_log_name(s.log_file, s);
    *append = true;
    if (g_file_test(p.c_str(), G_FILE_TEST_EXISTS)) {
        if (s.log_exists == LOG_ASK) {
            GtkWidget *dlg = gtk_message_dialog_new(
                GTK_WINDOW(in->window), GTK_DIALOG_MODAL,
                GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
                "Session log file exists:");
            gtk_message_dialog_format_secondary_text(
                GTK_MESSAGE_DIALOG(dlg), "%s", p.c_str());
            gtk_dialog_add_buttons(GTK_DIALOG(dlg), "Cancel",
                                   GTK_RESPONSE_CANCEL, "Overwrite",
                                   1, "Append", 2, nullptr);
            int r = gtk_dialog_run(GTK_DIALOG(dlg));
            gtk_widget_destroy(dlg);
            if (r == GTK_RESPONSE_CANCEL) return false;
            *append = (r == 2);
        } else {
            *append = (s.log_exists == LOG_APN);
        }
        if (!*append) g_remove(p.c_str());
    }
    if (s.log_header) {
        FILE *f = fopen(p.c_str(), "a");
        if (f) {
            time_t now = time(nullptr);
            char *ts = ctime(&now);
            fprintf(f, "=~=~=~=~=~=~=~=~=~=~=~= PuTTY log %s"
                       " =~=~=~=~=~=~=~=~=~=~=~=\n",
                    ts ? ts : "");
            fclose(f);
        }
    }
    *path = p;
    return true;
}

void connect_ssh(PluginInstance *in)
{
    if (in->waiting_for_pane) {
        term_announce(in, "Network pane unavailable. Wait for the pane ID before connecting.");
        return;
    }
    Settings s = collect_settings(in);
    if (s.proto != PROTO_SERIAL && s.host.empty()) {
        in->host->show_message(
            in->window, "terminal9-SSH", "Please enter a host name.");
        return;
    }

    std::vector<char *> argv;
    std::string err;
    switch (s.proto) {
      case PROTO_SSH:
        if (!have_binary("ssh")) {
            in->host->show_message(
            in->window, "terminal9-SSH", "OpenSSH client `ssh` not found.");
            return;
        }
        build_ssh_argv(s, argv, in, &err);
        break;
      case PROTO_TELNET:
        if (!have_binary("telnet")) {
            in->host->show_message(
            in->window, "terminal9-SSH", "Telnet client not found (install `telnet`).");
            return;
        }
        build_tcp_argv(s, argv, "telnet", "telnet");
        break;
      case PROTO_RAW:
        if (!have_binary("nc")) {
            in->host->show_message(
            in->window, "terminal9-SSH", "Raw TCP needs `nc` (netcat).");
            return;
        }
        build_tcp_argv(s, argv, "nc", "netcat");
        break;
      case PROTO_SERIAL:
        build_serial_argv(s, argv, &err);
        break;
      case PROTO_RLOGIN:
        build_rlogin_argv(s, argv, &err);
        break;
      case PROTO_SUPDUP:
        build_supdup_argv(s, argv, in, &err);
        break;
    }
    if (!err.empty()) {
        in->host->show_message(
            in->window, "terminal9-SSH", err.c_str());
        return;
    }
    if (argv.empty()) return;
    argv.push_back(nullptr);

    // Session logging + pre-connect hook wrap the command in sh -c.
    std::string log_path;
    bool log_append = true;
    if (!prepare_log_file(in, s, &log_path, &log_append))
        return;
    std::vector<char *> wrapped;
    std::string script;
    if (!log_path.empty() || !s.pre_connect_cmd.empty()) {
        std::string cmd;
        for (size_t i = 0; argv[i]; i++)
            cmd += (i ? " " : "") + shq(argv[i]);
        if (!log_path.empty()) {
            std::string pipe =
                s.log_type == LOG_PRINTABLE
                    ? " | sed -u -e 's/\\x1b\\[[0-9;?]*[ -\\/]*[@-~]//g'"
                      " -e 's/\\x1b.//g'"
                      " | tr -d '\\000-\\010\\013\\014\\016-\\037\\177'"
                    : "";
            script = cmd + pipe + " | tee -a " + shq(log_path);
        } else {
            script = "exec " + cmd;
        }
        if (!s.pre_connect_cmd.empty())
            script = s.pre_connect_cmd + " && " + script;
        wrapped = {const_cast<char *>("sh"), const_cast<char *>("-c"),
                   g_strdup(script.c_str()), nullptr};
        argv = wrapped;
    }

    Session *sess = new Session();
    sess->settings = s;
    SessionCtx *ctx = new SessionCtx{in, sess};

    GtkWidget *vte = vte_terminal_new();
    sess->vte = vte;
    g_object_set_data(G_OBJECT(vte), "ctx", ctx);
    apply_terminal_settings(ctx);

    GtkWidget *container = sess->scroll = gtk_scrolled_window_new(
        nullptr, nullptr);
    if (s.scrollbar)
        gtk_scrolled_window_set_policy(
            GTK_SCROLLED_WINDOW(container), GTK_POLICY_AUTOMATIC,
            GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(container), vte);
    gtk_widget_set_margin_start(vte, s.window_border);
    gtk_widget_set_margin_end(vte, s.window_border);
    gtk_widget_set_margin_top(vte, s.window_border);
    gtk_widget_set_margin_bottom(vte, s.window_border);

    g_signal_connect(vte, "key-press-event",
                     G_CALLBACK(sess_key_press), ctx);
    g_signal_connect(vte, "bell", G_CALLBACK(sess_bell), ctx);
    g_signal_connect(vte, "window-title-changed",
                     G_CALLBACK(sess_title_changed), ctx);
    g_signal_connect(vte, "button-press-event",
                     G_CALLBACK(+[](GtkWidget *wgt, GdkEventButton *bev,
                                    gpointer data) -> gboolean {
                         SessionCtx *c = static_cast<SessionCtx *>(data);
                         if (bev->button != 3 ||
                             c->sess->settings.right_button != 1)
                             return FALSE;
                         vte_terminal_paste_clipboard(
                             VTE_TERMINAL(wgt));
                         return TRUE;
                     }),
                     ctx);
    g_signal_connect(vte, "child-exited", G_CALLBACK(on_child_exit),
                     ctx);

    // tab label: custom window title, else user@host
    std::string label = !s.wintitle.empty()
                            ? s.wintitle
                            : (s.proto == PROTO_SERIAL ? s.serline
                               : s.user.empty() ? s.host
                                                : s.user + "@" + s.host);
    if (s.proto == PROTO_TELNET) label = "telnet:" + label;
    else if (s.proto == PROTO_RLOGIN) label = "rlogin:" + label;
    else if (s.proto == PROTO_SUPDUP) label = "supdup:" + label;
    else if (s.proto == PROTO_RAW) label = "raw:" + label;
    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    sess->label = gtk_label_new(label.c_str());
    GtkWidget *x = gtk_button_new_from_icon_name("window-close-symbolic",
                                               GTK_ICON_SIZE_MENU);
    gtk_button_set_relief(GTK_BUTTON(x), GTK_RELIEF_NONE);
    g_signal_connect(x, "clicked", G_CALLBACK(on_tab_close), ctx);
    gtk_box_pack_start(GTK_BOX(hbox), sess->label, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(hbox), x, FALSE, FALSE, 0);
    gtk_widget_show_all(hbox);

    gtk_notebook_append_page(GTK_NOTEBOOK(in->notebook), container,
                             hbox);
    gtk_notebook_set_tab_reorderable(GTK_NOTEBOOK(in->notebook),
                                     container, TRUE);
    gtk_widget_show_all(container);
    gtk_notebook_set_current_page(
        GTK_NOTEBOOK(in->notebook),
        gtk_notebook_page_num(GTK_NOTEBOOK(in->notebook), container));
    /* the Session configuration expander keeps its position — opening
     * a session does not collapse it */

    // environment: TERM from Data panel + user env vars
    gchar **envv = g_get_environ();
    envv = g_environ_setenv(envv, "TERM", s.termtype.c_str(), TRUE);
    envv = g_environ_setenv(envv, "COLORTERM", "truecolor", TRUE);
    for (auto &e : s.env_vars)
        envv = g_environ_setenv(envv, e.first.c_str(), e.second.c_str(),
                                TRUE);
    envv = g_environ_setenv(envv, "SUPDUP_LOC", s.supdup_location.c_str(),
                            TRUE);

    GError *gerr = nullptr;
    if (!vte_terminal_spawn_sync(VTE_TERMINAL(vte), VTE_PTY_DEFAULT,
                                 nullptr, argv.data(), envv,
                                 G_SPAWN_DEFAULT, nullptr,
                                 nullptr, &sess->pid, nullptr, &gerr)) {
        in->host->show_message(
            in->window, "terminal9-SSH", gerr ? gerr->message : "spawn failed");
        if (gerr) g_error_free(gerr);
        sess->pid = -1;
    }
    g_strfreev(envv);
    in->sessions.push_back(sess);
    sess->target = s.host;
    term_announce(in, "session opened: " + label);
    gtk_widget_grab_focus(vte);

    if (in->host && in->host->set_window_title && !s.wintitle.empty()) {
        if (!in->pane_leaf.empty()) {
            auto t = s.wintitle + " [" + in->pane_leaf + "]";
            in->host->set_window_title(in->window, t.c_str());
        } else {
            in->host->set_window_title(in->window, s.wintitle.c_str());
        }
    }
}

// ------------------------------------------------------------ UI helpers

static GtkWidget *grid_new()
{
    GtkWidget *g = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(g), 8);
    gtk_grid_set_column_spacing(GTK_GRID(g), 10);
    gtk_widget_set_margin_start(g, 14);
    gtk_widget_set_margin_end(g, 14);
    gtk_widget_set_margin_top(g, 12);
    gtk_widget_set_margin_bottom(g, 12);
    return g;
}

static int grid_row(GtkWidget *g)
{
    int rows = 0;
    gtk_container_foreach(
        GTK_CONTAINER(g),
        [](GtkWidget *c, gpointer p) {
            int r = 0;
            gtk_container_child_get(
                GTK_CONTAINER(gtk_widget_get_parent(c)), c,
                "top-attach", &r, nullptr);
            if (r >= *(int *)p) *(int *)p = r + 1;
        },
        &rows);
    return rows;
}

static GtkWidget *mk_label(const char *text)
{
    GtkWidget *l = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(l), 0.0);
    return l;
}

static void row_entry(PluginInstance *in, GtkWidget *g, const char *name,
                      const char *label, const char *def = "")
{
    int r = grid_row(g);
    gtk_grid_attach(GTK_GRID(g), mk_label(label), 0, r, 1, 1);
    GtkWidget *e = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(e), def);
    gtk_grid_attach(GTK_GRID(g), e, 1, r, 2, 1);
    reg(in, name, e);
}

static void row_spin(PluginInstance *in, GtkWidget *g, const char *name,
                     const char *label, double lo, double hi, double def,
                     const char *tip = nullptr)
{
    int r = grid_row(g);
    gtk_grid_attach(GTK_GRID(g), mk_label(label), 0, r, 1, 1);
    GtkWidget *s = gtk_spin_button_new_with_range(lo, hi, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(s), def);
    gtk_grid_attach(GTK_GRID(g), s, 1, r, 2, 1);
    if (tip) gtk_widget_set_tooltip_text(s, tip);
    reg(in, name, s);
}

static void row_check(PluginInstance *in, GtkWidget *g, const char *name,
                      const char *label, bool def,
                      const char *tip = nullptr)
{
    GtkWidget *c = gtk_check_button_new_with_label(label);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(c), def);
    gtk_grid_attach(GTK_GRID(g), c, 0, grid_row(g), 3, 1);
    if (tip) gtk_widget_set_tooltip_text(c, tip);
    reg(in, name, c);
}

// Radios laid out as label + horizontal box; each option's int value is
// stashed on the button.
static void row_radio(PluginInstance *in, GtkWidget *g, const char *name,
                      const char *label,
                      std::initializer_list<std::pair<const char *, int>>
                          opts,
                      int def)
{
    int r = grid_row(g);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *first = nullptr;
    for (auto &o : opts) {
        GtkWidget *b = first ? gtk_radio_button_new_with_label_from_widget(
                                   GTK_RADIO_BUTTON(first), o.first)
                             : gtk_radio_button_new_with_label(nullptr,
                                                               o.first);
        g_object_set_data(G_OBJECT(b), "value", GINT_TO_POINTER(o.second));
        if (o.second == def)
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(b), TRUE);
        gtk_box_pack_start(GTK_BOX(box), b, FALSE, FALSE, 0);
        if (!first) first = b;
    }
    if (label)
        gtk_grid_attach(GTK_GRID(g), mk_label(label), 0, r, 1, 1);
    gtk_grid_attach(GTK_GRID(g), box, label ? 1 : 0, r, label ? 2 : 3, 1);
    stash_labels(first, opts);
    reg(in, name, first);
}

static void row_combo(PluginInstance *in, GtkWidget *g, const char *name,
                      const char *label,
                      std::initializer_list<const char *> items, int def)
{
    int r = grid_row(g);
    if (label)
        gtk_grid_attach(GTK_GRID(g), mk_label(label), 0, r, 1, 1);
    GtkWidget *c = gtk_combo_box_text_new();
    for (auto &it : items)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(c), it);
    gtk_combo_box_set_active(GTK_COMBO_BOX(c), def);
    gtk_grid_attach(GTK_GRID(g), c, label ? 1 : 0, r, label ? 2 : 3, 1);
    stash_labels_combo(c, items);
    reg(in, name, c);
}

static void row_filesel(PluginInstance *in, GtkWidget *g, const char *name,
                        const char *label)
{
    int r = grid_row(g);
    gtk_grid_attach(GTK_GRID(g), mk_label(label), 0, r, 1, 1);
    GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *e = gtk_entry_new();
    GtkWidget *b = gtk_button_new_with_label("Browse…");
    g_object_set_data(G_OBJECT(b), "entry", e);
    g_object_set_data(G_OBJECT(b), "instance", in);
    g_signal_connect(
        b, "clicked",
        G_CALLBACK(+[](GtkButton *btn, gpointer) {
            GtkWidget *e = static_cast<GtkWidget *>(
                g_object_get_data(G_OBJECT(btn), "entry"));
            PluginInstance *in = static_cast<PluginInstance *>(
                g_object_get_data(G_OBJECT(btn), "instance"));
            GtkWidget *d = gtk_file_chooser_dialog_new(
                "Select file", GTK_WINDOW(in->window),
                GTK_FILE_CHOOSER_ACTION_OPEN, "_Cancel",
                GTK_RESPONSE_CANCEL, "_Open", GTK_RESPONSE_ACCEPT,
                nullptr);
            if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
                g_autofree gchar *f =
                    gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
                gtk_entry_set_text(GTK_ENTRY(e), f);
            }
            gtk_widget_destroy(d);
        }),
        nullptr);
    gtk_box_pack_start(GTK_BOX(h), e, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(h), b, FALSE, FALSE, 0);
    gtk_grid_attach(GTK_GRID(g), h, 1, r, 2, 1);
    reg(in, name, e);
}

static void row_text(GtkWidget *g, const char *text)
{
    GtkWidget *l = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(l), 0.0);
    gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
    gtk_grid_attach(GTK_GRID(g), l, 0, grid_row(g), 3, 1);
}

static void row_sep(GtkWidget *g)
{
    gtk_grid_attach(GTK_GRID(g), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL),
                    0, grid_row(g), 3, 1);
}

static GtkWidget *scroll_page(GtkWidget *grid)
{
    GtkWidget *sw = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(sw), grid);
    return sw;
}

// insensitive "not applicable" note for options VTE/OpenSSH don't expose
static void row_na(GtkWidget *g, const char *label, const char *why)
{
    int r = grid_row(g);
    GtkWidget *c = gtk_check_button_new_with_label(label);
    gtk_widget_set_sensitive(c, FALSE);
    gtk_widget_set_tooltip_text(c, why);
    gtk_grid_attach(GTK_GRID(g), c, 0, r, 3, 1);
}

// ------------------------------------------------------------- list rows

void add_tunnel_row(PluginInstance *in, const TunnelRule &r)
{
    GtkWidget *row = gtk_list_box_row_new();
    std::string text =
        std::string(1, r.kind) + " " + r.source +
        (r.destination.empty() ? "" : " " + r.destination);
    gtk_container_add(GTK_CONTAINER(row), gtk_label_new(text.c_str()));
    g_object_set_data_full(G_OBJECT(row), "tunnel-spec",
                           g_strdup((std::string(1, r.kind) + "|" +
                                     r.source + "|" + r.destination)
                                        .c_str()),
                           g_free);
    gtk_container_add(GTK_CONTAINER(in->tunnel_list), row);
    gtk_widget_show_all(row);
}

void add_env_row(PluginInstance *in, const std::string &var,
                 const std::string &val)
{
    GtkWidget *row = gtk_list_box_row_new();
    std::string text = var + "\t" + val;
    gtk_container_add(GTK_CONTAINER(row), gtk_label_new(text.c_str()));
    g_object_set_data_full(G_OBJECT(row), "env-var",
                           g_strdup(text.c_str()), g_free);
    gtk_container_add(GTK_CONTAINER(in->env_list), row);
    gtk_widget_show_all(row);
}

void add_hostkey_row(PluginInstance *in, const std::string &key)
{
    GtkWidget *row = gtk_list_box_row_new();
    gtk_container_add(GTK_CONTAINER(row), gtk_label_new(key.c_str()));
    g_object_set_data_full(G_OBJECT(row), "hostkey", g_strdup(key.c_str()),
                           g_free);
    gtk_container_add(GTK_CONTAINER(in->hostkey_list), row);
    gtk_widget_show_all(row);
}

void add_ttymode_row(PluginInstance *in, const std::string &mode,
                     const std::string &val)
{
    GtkWidget *row = gtk_list_box_row_new();
    std::string text = mode + "\t" + val;
    gtk_container_add(GTK_CONTAINER(row), gtk_label_new(text.c_str()));
    g_object_set_data_full(G_OBJECT(row), "ttymode",
                           g_strdup(text.c_str()), g_free);
    gtk_container_add(GTK_CONTAINER(in->ttymodes_list), row);
    gtk_widget_show_all(row);
}

// =============== Terminal9 pane integration (text mode) ===============
//
// The top half of the window is a real Terminal9 pane — interactive bash
// started with the same terminal9.bashrc a pane uses (ble.sh, encrypted
// history, the bash-plugin loader) plus a per-terminal TERMINAL9_PANE_SOCKET
// served by this process, so every 9* command works unmodified. PuTTY
// sessions open in the split pane below. An `ssh` function in the pane
// drives this whole window over a unix socket: every setting, saved
// session, tunnel, env var and session control is reachable in text mode.

// Forward a pane op to the real Terminal9 pane that spawned this window
// (TERMINAL9_PANE_SOCKET is inherited through `sshterm`); the reply comes
// back verbatim, so 9sandbox/9vm/9netns/9save/9open/9delete act on the
// pane the user ran sshterm in — true two-way integration.
static std::string forward_pane_op(const std::string &sock, char op)
{
    GSocketClient *cli = g_socket_client_new();
    GSocketAddress *addr =
        G_SOCKET_ADDRESS(g_unix_socket_address_new(sock.c_str()));
    GError *err = nullptr;
    GSocketConnection *c = g_socket_client_connect(
        cli, G_SOCKET_CONNECTABLE(addr), nullptr, &err);
    g_object_unref(addr);
    g_object_unref(cli);
    if (!c) {
        std::string out = "Terminal9 pane unreachable";
        if (err) out += std::string(": ") + err->message;
        if (err) g_error_free(err);
        return out;
    }
    g_output_stream_write_all(
        g_io_stream_get_output_stream(G_IO_STREAM(c)), &op, 1, nullptr,
        nullptr, nullptr);
    char buf[257];
    gssize n = g_input_stream_read(
        g_io_stream_get_input_stream(G_IO_STREAM(c)), buf, 256, nullptr,
        nullptr);
    g_object_unref(c);
    return n > 0 ? std::string(buf, n) : std::string();
}

// Per-terminal pane socket: implements the Terminal9 pane-command
// protocol for the VTEs this window spawns. Private/clear are handled
// locally; pane-transforming ops relay to the originating Terminal9 pane.
static gboolean pane_op_incoming(GSocketService *,
                                 GSocketConnection *conn, GObject *,
                                 gpointer data)
{
    auto *t = static_cast<PluginInstance::PluginTerm *>(data);
    PluginInstance *in = t->in;
    char op = 0;
    if (g_input_stream_read(
            g_io_stream_get_input_stream(G_IO_STREAM(conn)), &op, 1,
            nullptr, nullptr) != 1)
        return TRUE;
    bool priv =
        g_file_test(t->priv_path.c_str(), G_FILE_TEST_EXISTS);
    std::string reply;
    switch (op) {
      case '?':
        reply = priv ? "Private mode on." : "Private mode off.";
        break;
      case 'P':
        g_file_set_contents(t->priv_path.c_str(), "1", 1, nullptr);
        reply = "Private mode on.";
        term_announce(in, "9private on");
        break;
      case 'p':
        g_remove(t->priv_path.c_str());
        reply = "Private mode off.";
        term_announce(in, "9private off");
        break;
      case 'C':
        vte_terminal_reset(VTE_TERMINAL(t->vte), TRUE, TRUE);
        reply = "Pane cleared.";
        break;
      default:
        reply = !in->upstream_sock.empty()
                    ? forward_pane_op(in->upstream_sock, op)
                    : "This command requires a Terminal9 pane (run "
                      "sshterm from inside Terminal9).";
        if (reply.empty()) reply = "Pane command did not complete.";
    }
    g_output_stream_write_all(
        g_io_stream_get_output_stream(G_IO_STREAM(conn)), reply.data(),
        reply.size(), nullptr, nullptr, nullptr);
    return TRUE;
}

// ----------------------------------------------------- generic set/get

static std::string desc_value(GtkWidget *x)
{
    if (GTK_IS_RADIO_BUTTON(x)) {
        GSList *grp = gtk_radio_button_get_group(GTK_RADIO_BUTTON(x));
        for (GSList *n = grp; n; n = n->next)
            if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(n->data))) {
                const gchar *l = gtk_button_get_label(
                    GTK_BUTTON(n->data));
                return l ? l : "?";
            }
        return "(none)";
    }
    if (GTK_IS_CHECK_BUTTON(x))
        return gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(x))
                   ? "on"
                   : "off";
    if (GTK_IS_SPIN_BUTTON(x))
        return std::to_string(
            (int)gtk_spin_button_get_value(GTK_SPIN_BUTTON(x)));
    if (GTK_IS_COMBO_BOX_TEXT(x)) {
        GtkWidget *child = gtk_bin_get_child(GTK_BIN(x));
        if (child && GTK_IS_ENTRY(child)) {
            const gchar *t = gtk_entry_get_text(GTK_ENTRY(child));
            return t ? t : "";
        }
        g_autofree gchar *t =
            gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(x));
        return t ? t : "";
    }
    if (GTK_IS_FONT_BUTTON(x)) {
        const gchar *f = gtk_font_button_get_font_name(GTK_FONT_BUTTON(x));
        return f ? f : "";
    }
    if (GTK_IS_COLOR_BUTTON(x)) {
        GdkRGBA c;
        gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(x), &c);
        g_autofree gchar *s = gdk_rgba_to_string(&c);
        return s ? s : "";
    }
    if (GTK_IS_ENTRY(x)) {
        const gchar *t = gtk_entry_get_text(GTK_ENTRY(x));
        return t ? t : "";
    }
    return "(unsupported)";
}

static std::string lower_of(std::string s)
{
    for (auto &c : s) c = (char)tolower((unsigned char)c);
    return s;
}

static std::string console_set(PluginInstance *in, const std::string &name,
                               const std::string &val)
{
    GtkWidget *x = w(in, name.c_str());
    if (!x) return "unknown setting: " + name + " (try `keys`)";
    std::string lv = lower_of(val);
    if (GTK_IS_RADIO_BUTTON(x)) {
        GSList *grp = gtk_radio_button_get_group(GTK_RADIO_BUTTON(x));
        GtkWidget *match = nullptr;
        int count = 0;
        for (GSList *n = grp; n; n = n->next) {
            const gchar *l = gtk_button_get_label(GTK_BUTTON(n->data));
            if (l && lower_of(l) == lv) {
                match = GTK_WIDGET(n->data);
                count = 1;
                break;
            }
        }
        if (!match) {
            match = nullptr;
            count = 0;
            for (GSList *n = grp; n; n = n->next) {
                const gchar *l = gtk_button_get_label(GTK_BUTTON(n->data));
                if (l && lower_of(l).rfind(lv, 0) == 0) {
                    match = GTK_WIDGET(n->data);
                    count++;
                }
            }
            if (count != 1) match = nullptr;
        }
        if (!match) {
            char *end = nullptr;
            long v = strtol(val.c_str(), &end, 10);
            if (end && *end == 0)
                for (GSList *n = grp; n && !match; n = n->next)
                    if (GPOINTER_TO_INT(g_object_get_data(
                            G_OBJECT(n->data), "value")) == v)
                        match = GTK_WIDGET(n->data);
        }
        if (!match) {
            const gchar *labels = static_cast<const gchar *>(
                g_object_get_data(G_OBJECT(x), "labels"));
            std::string opts;
            if (labels) {
                opts = labels;
                for (auto &c : opts) if (c == '\t') c = '|';
            }
            return "no option '" + val + "' for " + name +
                   (opts.empty() ? "" : " — choices: " + opts);
        }
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(match), TRUE);
    } else if (GTK_IS_COMBO_BOX_TEXT(x)) {
        GtkWidget *child = gtk_bin_get_child(GTK_BIN(x));
        if (child && GTK_IS_ENTRY(child)) {
            gtk_entry_set_text(GTK_ENTRY(child), val.c_str());
        } else {
            const gchar *labels = static_cast<const gchar *>(
                g_object_get_data(G_OBJECT(x), "labels"));
            std::string opts = labels ? labels : "";
            int idx = -1, i = 0;
            size_t p = 0;
            while (p <= opts.size()) {
                auto q = opts.find('\t', p);
                std::string o = opts.substr(
                    p, q == std::string::npos ? q : q - p);
                std::string lo = lower_of(o);
                if (lo == lv || lo.rfind(lv, 0) == 0) {
                    idx = i;
                    break;
                }
                if (q == std::string::npos) break;
                p = q + 1;
                i++;
            }
            if (idx < 0) {
                char *end = nullptr;
                long v = strtol(val.c_str(), &end, 10);
                if (end && *end == 0) idx = (int)v;
            }
            if (idx < 0) {
                for (auto &c : opts) if (c == '\t') c = '|';
                return "no option '" + val + "' for " + name +
                       " — choices: " + opts;
            }
            gtk_combo_box_set_active(GTK_COMBO_BOX(x), idx);
        }
    } else if (GTK_IS_CHECK_BUTTON(x)) {
        bool on = lv == "on" || lv == "yes" || lv == "true" || lv == "1";
        bool off = lv == "off" || lv == "no" || lv == "false" ||
                   lv == "0";
        if (!on && !off)
            return name + " expects on/off";
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(x), on);
    } else if (GTK_IS_SPIN_BUTTON(x)) {
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(x), atoi(val.c_str()));
    } else if (GTK_IS_FONT_BUTTON(x)) {
        gtk_font_button_set_font_name(GTK_FONT_BUTTON(x), val.c_str());
    } else if (GTK_IS_COLOR_BUTTON(x)) {
        GdkRGBA c;
        if (!gdk_rgba_parse(&c, val.c_str()))
            return "bad colour '" + val +
                   "' (use #rrggbb or rgb(r,g,b))";
        gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(x), &c);
    } else if (GTK_IS_ENTRY(x)) {
        gtk_entry_set_text(GTK_ENTRY(x), val.c_str());
    } else {
        return name + " is not settable";
    }
    return name + " = " + desc_value(x);
}

// ------------------------------------------------------- command engine

static bool parse_tunnel_spec(char kind, const std::string &spec,
                              TunnelRule *t)
{
    // PuTTY -L/-R: [bindaddr:]port:host:hostport ; -D: [bindaddr:]port
    t->kind = kind;
    if (kind == 'D') {
        t->source = spec;
        return !spec.empty();
    }
    std::vector<std::string> p;
    size_t s = 0;
    while (true) {
        auto q = spec.find(':', s);
        p.push_back(spec.substr(s, q == std::string::npos ? q : q - s));
        if (q == std::string::npos) break;
        s = q + 1;
    }
    if (p.size() == 3) {
        t->source = p[0];
        t->destination = p[1] + ":" + p[2];
    } else if (p.size() == 4) {
        t->source = p[0] + ":" + p[1];
        t->destination = p[2] + ":" + p[3];
    } else return false;
    return !t->source.empty();
}

static const char *ssh_help = R"HELP(PuTTY text commands — run in the Terminal9 pane above, prefixed
with `ssh` (or `sshterm`; `command ssh` = real OpenSSH):
  open                  list saved sessions
  open NAME | open @NAME           load saved session and connect
  open [flags] [user@]host[:port]   open a session below — flags:
      -ssh -telnet -rlogin -raw -serial -supdup     protocol
      -P port -l user -i keyfile -J jump -4 -6
      -L [bind:]port:host:dport   -R same   -D [bind:]port
      -A/-a -X/-x -C -N -T/-t -m cmdfile -load NAME
  set KEY VALUE      set any config option (radios/combos by label)
  get KEY | get      show an option (or all)
  keys [filter]      list every settable option, grouped by panel
  proto NAME         shortcut for `set proto`
  sessions           list saved sessions
  load NAME | save NAME | delete NAME
  tunnel add l|r|d SRC [DST] | tunnel list | tunnel remove N
  env NAME=VALUE | env list | env remove NAME
  hostkey add KEY | hostkey list | hostkey remove N
  ttymode K=V | ttymode list | ttymode remove N
  send TEXT          type TEXT + Enter into the current session
  close              close the current session tab
  new                reopen the config panels
  private [on|off]   stop saving sessions/history in this window
  clear              clear this pane
  quit               close the window

Examples:
  ssh open -ssh -P 2222 -l admin -i ~/.ssh/id_ed25519 server.example.com
  ssh open -L 8080:intranet:80 -L 8443:intranet:443 bastion
  ssh open -D 1080 -N -T gateway            # SOCKS proxy, no shell
  ssh open -serial -sercfg 115200,8,n,1,N /dev/ttyUSB0
  ssh set encoding ISO-8859-1
  ssh set beep "Visual bell"                # radios take their label
  ssh set funky_type SCO                    # function keys = SCO mode
  ssh set scrollback 50000
  ssh keys window                           # list all Window settings
  ssh load router-backup && ssh open
  ssh save work-vpn
  ssh tunnel add d 1080                     # dynamic SOCKS forward
  ssh env LANG=fr_FR.UTF-8
  ssh send "sudo systemctl restart nginx"
All Terminal9 pane commands (9private, 9sandbox, 9vm, 9netns, 9save,
9open, 9delete, 9sandbox-net, 9gui, 9history, 9paste, 9ram, 9signed-*,
plugin, list plugins, delete plugins) work here too.
)HELP";

static std::string run_text_command(PluginInstance *in,
                                    const std::vector<std::string> &a);
static std::string saved_sessions_text(PluginInstance *in)
{
    std::string out = "saved sessions:\n";
    GDir *d = g_dir_open(sessions_dir(in).c_str(), 0, nullptr);
    bool any = false;
    if (d) {
        const gchar *n;
        while ((n = g_dir_read_name(d))) {
            out += "  " + std::string(n) + "\n";
            any = true;
        }
        g_dir_close(d);
    }
    if (!any) out += "  (none — `save NAME` first)\n";
    return out;
}

static std::string console_open(PluginInstance *in,
                                const std::vector<std::string> &a)
{
    if (a.size() == 1) {
        // bare `open` — list what can be opened
        return saved_sessions_text(in) +
               "use `open NAME` or `open [user@]host[:port]`\n";
    }
    std::string target;
    bool pw_seen = false;
    for (size_t i = 1; i < a.size(); i++) {
        const std::string &f = a[i];
        auto arg = [&](const char *need) -> const char * {
            if (i + 1 >= a.size()) return nullptr;
            i++;
            return a[i].c_str();
        };
        if (f == "-ssh") w_set_radio(in, "proto", PROTO_SSH);
        else if (f == "-telnet") w_set_radio(in, "proto", PROTO_TELNET);
        else if (f == "-rlogin") w_set_radio(in, "proto", PROTO_RLOGIN);
        else if (f == "-raw") w_set_radio(in, "proto", PROTO_RAW);
        else if (f == "-serial") w_set_radio(in, "proto", PROTO_SERIAL);
        else if (f == "-supdup") w_set_radio(in, "proto", PROTO_SUPDUP);
        else if (f == "-P") {
            const char *v = arg("-P");
            if (!v) return "-P needs a port";
            w_set_int(in, "port", atoi(v));
        } else if (f == "-l") {
            const char *v = arg("-l");
            if (!v) return "-l needs a login name";
            w_set_text(in, "username", v);
        } else if (f == "-i") {
            const char *v = arg("-i");
            if (!v) return "-i needs a key file";
            w_set_text(in, "keyfile", v);
        } else if (f == "-J") {
            const char *v = arg("-J");
            if (!v) return "-J needs a jump host";
            w_set_text(in, "proxyjump", v);
        } else if (f == "-L" || f == "-R" || f == "-D") {
            const char *v = arg(f.c_str());
            if (!v) return f + " needs a forwarding spec";
            TunnelRule t;
            if (!parse_tunnel_spec(f[1], v, &t))
                return "bad " + f + " spec '" + v +
                       "' (want [bind:]port:host:dport)";
            add_tunnel_row(in, t);
            term_announce(in, std::string("tunnel -") + f[1] + " " + v);
        } else if (f == "-A") w_set_check(in, "agentfwd", true);
        else if (f == "-a") w_set_check(in, "agentfwd", false);
        else if (f == "-X") w_set_check(in, "x11_forward", true);
        else if (f == "-x") w_set_check(in, "x11_forward", false);
        else if (f == "-C") w_set_check(in, "compression", true);
        else if (f == "-N") w_set_check(in, "ssh_no_shell", true);
        else if (f == "-T") w_set_check(in, "nopty", true);
        else if (f == "-t") w_set_check(in, "nopty", false);
        else if (f == "-4") w_set_radio(in, "addressfamily", ADDR_IPV4);
        else if (f == "-6") w_set_radio(in, "addressfamily", ADDR_IPV6);
        else if (f == "-m") {
            const char *v = arg("-m");
            if (!v) return "-m needs a command file";
            g_autofree gchar *c = nullptr;
            if (!g_file_get_contents(v, &c, nullptr, nullptr))
                return std::string("cannot read command file: ") + v;
            w_set_text(in, "remote_cmd", c);
        } else if (f == "-load") {
            const char *v = arg("-load");
            if (!v) return "-load needs a session name";
            Settings s;
            if (!load_session_file(in, v, &s))
                return std::string("no such saved session: ") + v;
            apply_settings(in, s);
        } else if (f == "-pw") {
            arg("-pw");
            pw_seen = true;
        } else if (!f.empty() && f[0] == '-') {
            return "unknown option " + f + " (see `help`)";
        } else {
            target = f;
        }
    }
    if (!target.empty()) {
        // `open NAME` / `open @NAME` — a saved session, if it exists
        std::string sname =
            target[0] == '@' ? target.substr(1) : target;
        bool bare_word = target.find('@') == std::string::npos &&
                         target.find(':') == std::string::npos;
        if ((target[0] == '@' || bare_word) &&
            g_file_test((sessions_dir(in) + "/" + sname).c_str(),
                        G_FILE_TEST_IS_REGULAR)) {
            Settings s;
            if (!load_session_file(in, sname, &s))
                return "no such saved session: " + sname + "\n";
            apply_settings(in, s);
            term_announce(in, "loaded session " + sname);
        } else if (target[0] == '@') {
            return "no such saved session: " + sname + "\n";
        } else {
            // [user@]host[:port]
            std::string h = target;
            auto at = h.find('@');
            if (at != std::string::npos) {
                w_set_text(in, "username", h.substr(0, at));
                h = h.substr(at + 1);
            }
            // GLib accepts host:port, [IPv6]:port and bare IPv6 literals.
            GSocketConnectable *address = g_network_address_parse(
                h.c_str(), w_int(in, "port"), nullptr);
            if (!address)
                return "invalid host or port\n";
            auto *network = G_NETWORK_ADDRESS(address);
            w_set_text(in, "host", g_network_address_get_hostname(network));
            w_set_int(in, "port", g_network_address_get_port(network));
            g_object_unref(address);
        }
    }
    connect_ssh(in);
    std::string out = pw_seen
        ? "-pw is not supported (OpenSSH ignores stored passwords; "
          "use keys or the agent).\n"
        : "";
    return out;
}

static std::string list_rows_text(GtkWidget *listbox, const char *key)
{
    std::string out;
    int i = 0;
    if (listbox) {
        GList *rows =
            gtk_container_get_children(GTK_CONTAINER(listbox));
        for (GList *n = rows; n; n = n->next) {
            const gchar *spec = static_cast<const gchar *>(
                g_object_get_data(G_OBJECT(n->data), key));
            out += std::to_string(++i) + "  " +
                   (spec ? spec : "") + "\n";
        }
        g_list_free(rows);
    }
    if (out.empty()) out = "(none)\n";
    return out;
}

static bool remove_row_n(GtkWidget *listbox, int n)
{
    if (!listbox) return false;
    GList *rows = gtk_container_get_children(GTK_CONTAINER(listbox));
    int i = 0;
    GtkWidget *hit = nullptr;
    for (GList *r = rows; r; r = r->next)
        if (++i == n) hit = GTK_WIDGET(r->data);
    g_list_free(rows);
    if (!hit) return false;
    gtk_widget_destroy(hit);
    return true;
}

static Session *current_session(PluginInstance *in)
{
    int p = gtk_notebook_get_current_page(GTK_NOTEBOOK(in->notebook));
    if (p < 0) return nullptr;
    GtkWidget *pg = gtk_notebook_get_nth_page(GTK_NOTEBOOK(in->notebook), p);
    for (Session *s : in->sessions)
        if (s->scroll == pg) return s;
    return nullptr;
}

// Widget writes made on behalf of a command suppress the per-widget
// announce — the command path announces explicitly instead.
static std::string run_text_command_impl(PluginInstance *in,
                                         const std::vector<std::string> &a);

static std::string run_text_command(PluginInstance *in,
                                    const std::vector<std::string> &a)
{
    bool pq = in->quiet;
    in->quiet = true;
    std::string r = run_text_command_impl(in, a);
    in->quiet = pq;
    return r;
}

static std::string run_text_command_impl(PluginInstance *in,
                                         const std::vector<std::string> &a)
{
    if (a.empty()) return "";
    const std::string &cmd = a[0];
    auto join = [&](size_t from) {
        std::string s;
        for (size_t i = from; i < a.size(); i++)
            s += (s.empty() ? "" : " ") + a[i];
        return s;
    };
    if (cmd == "help" || cmd == "?") return ssh_help;
    if (cmd == "open" || cmd == "connect" || cmd == "ssh")
        return console_open(in, a);
    if (cmd == "set") {
        if (a.size() < 2) return "usage: set KEY VALUE";
        size_t vi = (a.size() > 2 && a[2] == "=") ? 3 : 2;
        std::string r = console_set(in, a[1], join(vi));
        term_announce(in, "set " + r);
        return r + "\n";
    }
    if (cmd == "get") {
        if (a.size() == 2) {
            GtkWidget *x = w(in, a[1].c_str());
            if (!x) return "unknown setting: " + a[1] + "\n";
            return a[1] + " = " + desc_value(x) + "\n";
        }
        std::vector<std::string> names;
        g_hash_table_iter_init(NULL, NULL);
        GList *ks = g_hash_table_get_keys(in->widgets);
        for (GList *n = ks; n; n = n->next)
            names.push_back(static_cast<const char *>(n->data));
        g_list_free(ks);
        std::sort(names.begin(), names.end());
        std::string out;
        for (auto &n : names) {
            GtkWidget *x = w(in, n.c_str());
            if (x) out += n + " = " + desc_value(x) + "\n";
        }
        return out;
    }
    if (cmd == "keys" || cmd == "options") {
        std::string filter = a.size() > 1 ? lower_of(a[1]) : "";
        std::string out, cur;
        std::string line;
        auto flush = [&]() {
            if (!line.empty()) out += line + "\n";
            line.clear();
        };
        for (auto &e : in->setting_index) {
            if (!filter.empty() &&
                lower_of(e.first).find(filter) == std::string::npos &&
                lower_of(e.second).find(filter) == std::string::npos)
                continue;
            if (e.second != cur) {
                flush();
                cur = e.second;
                if (!cur.empty())
                    out += "\n" + cur + ":\n";
            }
            std::string item = "  " + e.first;
            if (line.size() + item.size() + 2 > 76) {
                flush();
                line = item;
            } else {
                line += (line.empty() ? "" : "  ") + item;
            }
        }
        flush();
        if (out.empty())
            return filter.empty() ? "(no settable keys)\n"
                                  : "no settings matching '" + a[1] +
                                        "'\n";
        return out.substr(out[0] == '\n' ? 1 : 0);
    }
    if (cmd == "proto") {
        if (a.size() < 2) return "usage: proto ssh|telnet|rlogin|raw|serial|supdup\n";
        return console_set(in, "proto", a[1]) + "\n";
    }
    if (cmd == "sessions" || (cmd == "list" && a.size() == 1)) {
        std::string out;
        GError *e = nullptr;
        GDir *d = g_dir_open(sessions_dir(in).c_str(), 0, &e);
        if (d) {
            const gchar *name;
            while ((name = g_dir_read_name(d)))
                out += std::string(name) + "\n";
            g_dir_close(d);
        }
        if (e) g_error_free(e);
        return out.empty() ? "(no saved sessions)\n" : out;
    }
    if (cmd == "load") {
        if (a.size() < 2)
            /* bare `load` — list saved sessions to choose from */
            return saved_sessions_text(in) +
                   "use `load NAME` to fill the fields\n";
        Settings s;
        if (!load_session_file(in, a[1], &s))
            return "no such saved session: " + a[1] + "\n";
        apply_settings(in, s);
        /* keep the Session configuration panel in the down position */
        gtk_expander_set_expanded(GTK_EXPANDER(in->config_expander),
                                  TRUE);
        term_announce(in, "loaded session " + a[1]);
        return "loaded " + a[1] + "\n";
    }
    if (cmd == "save") {
        std::string name = a.size() > 1 ? a[1] : w_text(in, "saved_sessions");
        if (name.empty()) return "usage: save NAME\n";
        if (in->private_mode) return "private mode: sessions are not saved\n";
        Settings s = collect_settings(in);
        s.name = name;
        save_session_file(in, s);
        refresh_saved_sessions(in);
        term_announce(in, "saved session " + name);
        return "saved " + name + "\n";
    }
    if (cmd == "delete") {
        if (a.size() < 2) return "usage: delete NAME\n";
        std::string p = sessions_dir(in) + "/" + a[1];
        if (g_remove(p.c_str()) != 0)
            return "no such saved session: " + a[1] + "\n";
        refresh_saved_sessions(in);
        term_announce(in, "deleted session " + a[1]);
        return "deleted " + a[1] + "\n";
    }
    if (cmd == "tunnel") {
        if (a.size() < 2) return "usage: tunnel add|list|remove\n";
        if (a[1] == "list")
            return list_rows_text(in->tunnel_list, "tunnel-spec");
        if (a[1] == "remove" || a[1] == "del") {
            if (a.size() < 3) return "usage: tunnel remove N\n";
            if (!remove_row_n(in->tunnel_list, atoi(a[2].c_str())))
                return "no tunnel #" + a[2] + "\n";
            return "removed\n";
        }
        if (a[1] == "add") {
            if (a.size() < 4) return "usage: tunnel add l|r|d SRC [DST]\n";
            TunnelRule t;
            char k = 'L';
            if (a[2] == "l" || a[2] == "local" || a[2] == "L") k = 'L';
            else if (a[2] == "r" || a[2] == "remote" || a[2] == "R") k = 'R';
            else if (a[2] == "d" || a[2] == "dynamic" || a[2] == "D") k = 'D';
            else return "tunnel kind must be l, r or d\n";
            t.kind = k;
            t.source = a[3];
            t.destination = a.size() > 4 ? a[4] : "";
            add_tunnel_row(in, t);
            std::string r = std::string("added ") + k + " " + t.source +
                            (t.destination.empty()
                                 ? ""
                                 : " -> " + t.destination);
            term_announce(in, r);
            return r + "\n";
        }
        return "usage: tunnel add|list|remove\n";
    }
    if (cmd == "env") {
        if (a.size() < 2) return list_rows_text(in->env_list, "env-var");
        if (a[1] == "list") return list_rows_text(in->env_list, "env-var");
        if (a[1] == "remove" || a[1] == "del") {
            if (a.size() < 3) return "usage: env remove N\n";
            if (!remove_row_n(in->env_list, atoi(a[2].c_str())))
                return "no env row #" + a[2] + "\n";
            return "removed\n";
        }
        std::string kv = a[1];
        auto eq = kv.find('=');
        if (eq == std::string::npos)
            return "usage: env NAME=VALUE\n";
        add_env_row(in, kv.substr(0, eq), kv.substr(eq + 1));
        term_announce(in, "env " + kv);
        return "added " + kv.substr(0, eq) + "\n";
    }
    if (cmd == "hostkey") {
        if (a.size() < 2 || a[1] == "list")
            return list_rows_text(in->hostkey_list, "hostkey");
        if (a[1] == "add" && a.size() > 2) {
            add_hostkey_row(in, join(2));
            return "added\n";
        }
        if ((a[1] == "remove" || a[1] == "del") && a.size() > 2)
            return remove_row_n(in->hostkey_list, atoi(a[2].c_str()))
                       ? "removed\n"
                       : "no hostkey #" + a[2] + "\n";
        return "usage: hostkey add|list|remove\n";
    }
    if (cmd == "ttymode") {
        if (a.size() < 2 || a[1] == "list")
            return list_rows_text(in->ttymodes_list, "ttymode");
        if ((a[1] == "remove" || a[1] == "del") && a.size() > 2)
            return remove_row_n(in->ttymodes_list, atoi(a[2].c_str()))
                       ? "removed\n"
                       : "no ttymode #" + a[2] + "\n";
        {
            std::string kv = join(1);
            auto eq = kv.find('=');
            if (eq == std::string::npos)
                return "usage: ttymode K=V | list | remove N\n";
            add_ttymode_row(in, kv.substr(0, eq), kv.substr(eq + 1));
            return "added\n";
        }
    }
    if (cmd == "send" || cmd == "type") {
        Session *s = current_session(in);
        if (!s || !s->vte) return "no active session\n";
        std::string text = join(1) + "\n";
        vte_terminal_feed_child(VTE_TERMINAL(s->vte), text.c_str(), -1);
        term_announce(in, "sent to " + s->target + ": " + join(1));
        return "";
    }
    if (cmd == "close") {
        Session *s = current_session(in);
        if (!s) return "no active session\n";
        sess_close_tab(in, s);
        return "closed\n";
    }
    if (cmd == "new") {
        gtk_expander_set_expanded(GTK_EXPANDER(in->config_expander),
                                  TRUE);
        return "";
    }
    if (cmd == "clear") {
        if (in->control_vte)
            vte_terminal_reset(VTE_TERMINAL(in->control_vte), TRUE, TRUE);
        return "";
    }
    if (cmd == "private") {
        if (a.size() < 2 || a[1] == "status")
            return in->private_mode ? "private mode on\n"
                                    : "private mode off\n";
        in->private_mode = a[1] == "on";
        term_announce(in, in->private_mode ? "private mode on"
                                           : "private mode off");
        return in->private_mode ? "private mode on\n" : "private mode off\n";
    }
    if (cmd == "quit" || cmd == "exit") {
        if (in->host->close_window)
            in->host->close_window(in->window);
        return "";
    }
    return "unknown command: " + cmd + " (try `help`)\n";
}

static gboolean cmd_incoming(GSocketService *,
                             GSocketConnection *conn, GObject *,
                             gpointer data)
{
    PluginInstance *in = static_cast<PluginInstance *>(data);
    char buf[8192];
    std::string raw;
    gssize n;
    GInputStream *is =
        g_io_stream_get_input_stream(G_IO_STREAM(conn));
    while ((n = g_input_stream_read(is, buf, sizeof buf, nullptr,
                                    nullptr)) > 0)
        raw.append(buf, n);
    std::vector<std::string> args;
    size_t p = 0;
    while (p < raw.size()) {
        auto q = raw.find('\x1f', p);
        if (q == std::string::npos) q = raw.size();
        args.push_back(raw.substr(p, q - p));
        p = q + 1;
    }
    while (!args.empty() && args.back().empty()) args.pop_back();
    std::string out = run_text_command(in, args);
    g_output_stream_write_all(
        g_io_stream_get_output_stream(G_IO_STREAM(conn)), out.data(),
        out.size(), nullptr, nullptr, nullptr);
    return TRUE;
}

// Honor Terminal9's multiline-paste confirmation (9paste) in every VTE
// this window owns: Ctrl+Shift+V asks before pasting a newline unless the
// user turned the confirmation off.
// Clipboard check + multiline confirmation shared by the key handlers
// and the menu Paste item. TRUE = paste handled (or cancelled).
static gboolean t9_paste_confirm(PluginInstance *in, GtkWidget *vte)
{
    g_autofree gchar *flag = g_build_filename(
        g_get_user_config_dir(), "terminal9",
        "multiline-paste-confirmation-off", nullptr);
    if (g_file_test(flag, G_FILE_TEST_EXISTS)) return FALSE;
    GtkClipboard *cb = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
    g_autofree gchar *text = gtk_clipboard_wait_for_text(cb);
    if (!text || !strchr(text, '\n')) return FALSE;
    int lines = 1;
    for (const char *p = text; *p; p++)
        if (*p == '\n') lines++;
    GtkWidget *dlg = gtk_message_dialog_new(
        GTK_WINDOW(in->window), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING,
        GTK_BUTTONS_NONE, "Paste %d lines?", lines);
    gtk_message_dialog_format_secondary_text(
        GTK_MESSAGE_DIALOG(dlg),
        "The clipboard contains multiple lines. Disable this prompt with "
        "`9paste off`.");
    gtk_dialog_add_buttons(GTK_DIALOG(dlg), "_Cancel",
                           GTK_RESPONSE_CANCEL, "_Paste",
                           GTK_RESPONSE_YES, nullptr);
    int r = gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
    if (r == GTK_RESPONSE_YES)
        vte_terminal_paste_clipboard(VTE_TERMINAL(vte));
    return TRUE;
}

static gboolean t9_paste_check(PluginInstance *in, GtkWidget *vte,
                               GdkEventKey *ev)
{
    if (!(ev->state & GDK_CONTROL_MASK) ||
        !(ev->state & GDK_SHIFT_MASK) || ev->keyval != GDK_KEY_V)
        return FALSE;
    return t9_paste_confirm(in, vte);
}

static gboolean ctrl_vte_key(GtkWidget *vte, GdkEventKey *ev, gpointer data)
{
    PluginInstance *in = static_cast<PluginInstance *>(data);
    bool ctrl = ev->state & GDK_CONTROL_MASK;
    bool shift = ev->state & GDK_SHIFT_MASK;
    if (ctrl && shift && ev->keyval == GDK_KEY_C) {
        vte_terminal_copy_clipboard_format(VTE_TERMINAL(vte),
                                           VTE_FORMAT_TEXT);
        return TRUE;
    }
    if (ctrl && ev->keyval == GDK_KEY_Insert && !shift) {
        vte_terminal_copy_clipboard_format(VTE_TERMINAL(vte),
                                           VTE_FORMAT_TEXT);
        return TRUE;
    }
    if (ctrl && shift && ev->keyval == GDK_KEY_A) {
        vte_terminal_select_all(VTE_TERMINAL(vte));
        return TRUE;
    }
    if ((ctrl && shift && (ev->keyval == GDK_KEY_V ||
                           ev->keyval == GDK_KEY_Insert)) ||
        (shift && !ctrl && ev->keyval == GDK_KEY_Insert)) {
        if (!t9_paste_check(in, vte, ev))
            vte_terminal_paste_clipboard(VTE_TERMINAL(vte));
        return TRUE;
    }
    return FALSE;
}

// The generated rcfile sources the real terminal9.bashrc, so the pane
// gets ble.sh, encrypted history, the plugin loader and all pane shell
// behaviour, then adds the `ssh`/`sshterm` control command and the
// private-flag history sync driven by our pane socket.
static const char control_rc[] = R"RC(# generated by ssh-terminal — do not edit
if [[ -n ${TERMINAL9_MODE_SOCK-} && -S $TERMINAL9_MODE_SOCK ]]; then
  ( python3 - "$TERMINAL9_MODE_SOCK" "$PPID" 2>/dev/null <<'__ST_JOIN__' &
import array, os, socket, sys
mode, root = sys.argv[1], int(sys.argv[2])
tag = os.path.basename(mode).rsplit('-', 1)[-1]
def pane_leaf(pid):
    try:
        with open('/proc/%d/cgroup' % pid) as h:
            return h.read().strip().rsplit('/', 1)[-1]
    except OSError:
        return ''
handoff = os.environ.get('TERMINAL9_PANE_HANDOFF', '')
if not handoff:
    p = root
    for _ in range(16):
        try:
            with open('/proc/%d/stat' % p, 'rb') as h:
                p = int(h.read().rsplit(b')', 1)[1].split()[1])
        except (OSError, IndexError, ValueError):
            break
        if p <= 1:
            break
        leaf = pane_leaf(p)
        if leaf.startswith('pane') and tag not in leaf:
            handoff = leaf
            break
def foreign_pane(pid):
    leaf = pane_leaf(pid)
    if not leaf.startswith('pane') or tag in leaf:
        return False
    return not handoff or handoff not in leaf
def tree():
    ppid = {}
    for d in os.listdir('/proc'):
        if not d.isdigit():
            continue
        try:
            with open('/proc/' + d + '/stat', 'rb') as h:
                ppid[int(d)] = int(h.read().rsplit(b')', 1)[1].split()[1])
        except (OSError, IndexError, ValueError):
            pass
    todo, seen = [root], set()
    while todo:
        p = todo.pop()
        if p in seen or (p != root and foreign_pane(p)):
            continue
        seen.add(p)
        todo += [c for c, pp in ppid.items() if pp == p]
    return seen
import time
for _ in range(20):
    strays = [p for p in tree() if tag not in pane_leaf(p)]
    fds = array.array('i')
    for p in strays:
        try:
            fds.append(os.pidfd_open(p))
        except (OSError, AttributeError):
            pass
    if fds:
        try:
            s = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
            s.settimeout(3)
            s.connect(mode)
            s.sendmsg([b'join'], [(socket.SOL_SOCKET, socket.SCM_RIGHTS, fds)])
            s.close()
        except OSError:
            pass
    time.sleep(0.4)
__ST_JOIN__
  )
  if [[ $(terminal9-networkctl status 2>/dev/null) == *disabled* ]]; then
    printf '%s\n' 'Terminal9: per-connection approval is off; run terminal9-networkctl enable to turn it on.' >&2
  fi
fi

_st_src=
for _st_f in "$TERMINAL9_RESOURCE_ROOT/shell/terminal9.bashrc" \
             "$TERMINAL9_RESOURCE_ROOT/terminal9.bashrc" \
             "$TERMINAL9_SOURCE_ROOT/shell/terminal9.bashrc" \
             /usr/share/terminal9/terminal9.bashrc \
             "$HOME/.local/share/terminal9/terminal9.bashrc"; do
    [[ -f $_st_f ]] && { _st_src=$_st_f; break; }
done
if [[ -n $_st_src ]]; then source "$_st_src"; else
    [[ -f /etc/bash.bashrc ]] && source /etc/bash.bashrc
    [[ -f ~/.bashrc ]] && source ~/.bashrc
fi
unset _st_src _st_f

__st_priv_sync() {
    if [[ -f ${TERMINAL9_PANE_SOCKET:-/nonexistent}.private ]]; then
        _terminal9_history_in=
        HISTFILE=/dev/null
        set +o history 2>/dev/null
    else
        set -o history 2>/dev/null
    fi
}
__st_priv_sync
PROMPT_COMMAND="__st_priv_sync${PROMPT_COMMAND:+;$PROMPT_COMMAND}"

sshterm() {
    if [[ ! -S ${SSH_TERMINAL_SOCKET:-/nonexistent-t9-sock} ]]; then
        printf 'sshterm: no plugin window socket\n' >&2
        return 1
    fi
    local _st_l
    printf -v _st_l '%s\x1f' "$@"
    python3 - "$SSH_TERMINAL_SOCKET" "$_st_l" 2>/dev/null <<'__ST_PY__'
import socket, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.connect(sys.argv[1])
s.sendall(sys.argv[2].encode("utf-8"))
s.shutdown(socket.SHUT_WR)
out = b""
while True:
    d = s.recv(65536)
    if not d: break
    out += d
sys.stdout.write(out.decode("utf-8", "replace"))
__ST_PY__
}

# `ssh` is the PuTTY command in this pane: `ssh <verb> ...`,
# `ssh <key> = <val>`, `ssh [user@]host[:port]` opens a session below.
# `command ssh` still runs the real OpenSSH client.
ssh() {
    if [[ $# -ge 3 && $2 == "=" ]]; then
        sshterm set "$1" "${@:3}"
        return
    fi
    case " open set get keys proto sessions load save delete tunnel env hostkey ttymode send close new private clear quit help " in
        *" ${1:-} "*) sshterm "$@"; return ;;
    esac
    sshterm open "$@"
}

# bare `close` shuts the plugin window back to the parent pane
close() { sshterm quit; }

)RC";

static void write_control_rcfile(PluginInstance *in)
{
    std::string path =
        (in->data_dir ? in->data_dir : g_get_tmp_dir()) +
        std::string("/pane.rc");
    g_file_set_contents(path.c_str(), control_rc, -1, nullptr);
}

// A regular Terminal9 pane runs its shell under the network launcher
// (/usr/libexec/terminal9-network/launch): it registers the pane with
// the broker — cgroup policy + TERMINAL9_MODE_SOCK for 9netns /
// terminal9-networkctl — and hands the child a lease pipe on fd 3 so
// the broker releases the pane when it dies. Mirror that when the
// helpers are installed; fall back to a direct shell otherwise.
static void lease_fd3_setup(gpointer data)
{
    int rd = *static_cast<int *>(data);
    if (rd != 3)
        dup2(rd, 3);
}

static void lease_close_on_destroy(GtkWidget *, gpointer data)
{
    int *fds = static_cast<int *>(data);
    close(fds[0]);
    close(fds[1]);
    g_free(fds);
}

// Spawns the pane bash into an existing VTE — called once at window
// build and again from child-exited so `exit` doesn't brick the pane.
static void spawn_control_shell(PluginInstance *in,
                                PluginInstance::PluginTerm *t,
                                GtkWidget *vte)
{
    write_control_rcfile(in);
    std::string rc = (in->data_dir ? in->data_dir : g_get_tmp_dir()) +
                     std::string("/pane.rc");
    char *argv[] = {const_cast<char *>("/bin/bash"),
                    const_cast<char *>("--rcfile"),
                    const_cast<char *>(rc.c_str()),
                    const_cast<char *>("-i"), nullptr};
    const char *launcher = g_getenv("TERMINAL9_LAUNCHER");
    if (!launcher || !*launcher)
        launcher = "/usr/libexec/terminal9-network/launch";
    const bool have_launcher = g_file_test(launcher, G_FILE_TEST_IS_REGULAR);
    const bool have_broker = g_file_test("/run/terminal9-network/control", G_FILE_TEST_EXISTS);
    // Standalone installations without Terminal9 have neither component.
    in->inherited_pane = self_pane_leaf();
    in->waiting_for_pane = have_launcher || have_broker || !in->inherited_pane.empty();
    int lease[2] = {-1, -1};
    char *argv_net[] = {const_cast<char *>("/usr/bin/python3"),
                        const_cast<char *>("-I"),
                        const_cast<char *>(launcher),
                        const_cast<char *>("/bin/bash"),
                        const_cast<char *>("--rcfile"),
                        const_cast<char *>(rc.c_str()),
                        const_cast<char *>("-i"), nullptr};
    char **use_argv = argv;
    GSpawnChildSetupFunc setup = nullptr;
    gpointer setup_data = nullptr;
    if (have_launcher && have_broker && pipe2(lease, O_CLOEXEC) == 0) {
        use_argv = argv_net;
        setup = lease_fd3_setup;
        setup_data = &lease[0];
        int *keep = g_new(int, 2);
        keep[0] = lease[0];
        keep[1] = lease[1];
        g_signal_connect(vte, "destroy",
                         G_CALLBACK(lease_close_on_destroy), keep);
    }

    Settings cs = collect_settings(in);
    gchar **envv = g_get_environ();
    /* VTE merges envv over environ instead of replacing it, so the
       window-plugin marker can only be blanked, not removed. The broker's
       plugin check requires a non-empty value, so "" unmarks the pane. */
    envv = g_environ_setenv(envv, "TERMINAL9_WINDOW_PLUGIN", "", TRUE);
    /* The pane's join script cannot discover this window's starting pane
       by walking PPIDs — the window daemonizes (ppid 1) — so export our
       current cgroup leaf: it is the spawning pane the join must move our
       whole process tree out of. */
    {
        g_autofree gchar *cg = nullptr;
        if (g_file_get_contents("/proc/self/cgroup", &cg, nullptr, nullptr) &&
            cg) {
            g_strchomp(cg);
            const gchar *leaf = strrchr(cg, '/');
            leaf = leaf ? leaf + 1 : cg;
            if (g_str_has_prefix(leaf, "pane"))
                envv = g_environ_setenv(envv, "TERMINAL9_PANE_HANDOFF",
                                        leaf, TRUE);
        }
    }
    /* Self-owned: windows spawned from this pane chain under THIS window's
       pid, not the window/pane it was launched from. */
    {
        char self_id[32];
        snprintf(self_id, sizeof self_id, "%ld", (long)getpid());
        envv = g_environ_setenv(envv, "TERM9_OWNER", self_id, TRUE);
    }
    envv = g_environ_setenv(envv, "TERM",
                            cs.termtype.empty() ? "xterm-256color"
                                                : cs.termtype.c_str(),
                            TRUE);
    envv = g_environ_setenv(envv, "COLORTERM", "truecolor", TRUE);
    // TERMINAL9_HISTORY_BIN drives the unlock prompt + encrypted-history
    // session in terminal9.bashrc. In the plugin .so /proc/self/exe is
    // the terminal9 binary itself; standalone falls back to PATH/paths.
    if (!g_environ_getenv(envv, "TERMINAL9_HISTORY_BIN")) {
        const char *hist_bin = g_environ_getenv(envv, "TERMINAL9_BIN");
        g_autofree gchar *self =
            g_file_read_link("/proc/self/exe", nullptr);
        g_autofree gchar *base =
            self ? g_path_get_basename(self) : nullptr;
        g_autofree gchar *repo_bin = g_build_filename(
            g_get_home_dir(), "CascadeProjects", "terminal9-3.1",
            "terminal9", nullptr);
        if (!hist_bin || !*hist_bin) {
            if (base && g_str_has_prefix(base, "terminal9"))
                hist_bin = self;
            else if (g_file_test("/usr/bin/terminal9",
                                 G_FILE_TEST_IS_EXECUTABLE))
                hist_bin = "/usr/bin/terminal9";
            else if (g_file_test(repo_bin, G_FILE_TEST_IS_EXECUTABLE))
                hist_bin = repo_bin;
        }
        if (hist_bin && *hist_bin)
            envv = g_environ_setenv(envv, "TERMINAL9_HISTORY_BIN",
                                    hist_bin, TRUE);
    }
    if (!t->sock_path.empty())
        envv = g_environ_setenv(envv, "TERMINAL9_PANE_SOCKET",
                                t->sock_path.c_str(), TRUE);
    if (!in->cmd_sock_path.empty())
        envv = g_environ_setenv(envv, "SSH_TERMINAL_SOCKET",
                                in->cmd_sock_path.c_str(), TRUE);
    if (in->private_mode)
        envv = g_environ_setenv(envv, "SSH_TERM_PRIVATE", "1", TRUE);

    GError *err = nullptr;
    GPid pid = -1;
    vte_terminal_spawn_sync(VTE_TERMINAL(vte), VTE_PTY_DEFAULT,
                            g_get_home_dir(), use_argv, envv,
                            G_SPAWN_DEFAULT, setup, setup_data,
                            &pid, nullptr, &err);
    g_strfreev(envv);
    if (err) {
        std::string m = std::string("control shell failed: ") +
                        err->message;
        vte_terminal_feed(VTE_TERMINAL(vte), m.c_str(), -1);
        g_error_free(err);
    }
}

static void open_initial_target(PluginInstance *in, const std::string &target)
{
    if (target.empty()) return;
    const std::string message = console_open(in, {"open", target});
    if (!message.empty()) term_announce(in, message);
}

// Sockets retain the cgroup where they were created, even after a join.
static gboolean pane_title_poll(gpointer data)
{
    auto *in = static_cast<PluginInstance *>(data);
    std::string leaf = self_pane_leaf();
    if (leaf.empty() || leaf == in->inherited_pane) {
        if (++in->pane_title_ticks < 60) return G_SOURCE_CONTINUE;
        in->pane_title_source = 0;
        term_announce(in, "Network pane unavailable. Reopen the window to retry.");
        return G_SOURCE_REMOVE;
    }
    in->pane_title_source = 0;
    in->waiting_for_pane = false;
    in->pane_leaf = leaf;
    if (in->host && in->host->set_window_title) {
        std::string title = "terminal9-SSH [" + leaf + "]";
        in->host->set_window_title(in->window, title.c_str());
    }
    std::string target;
    target.swap(in->pending_target);
    open_initial_target(in, target);
    return G_SOURCE_REMOVE;
}

// Spawn a pane terminal: a VTE with its own pane-socket endpoint so the
// stock /usr/bin/9* commands work inside it unmodified.
static void spawn_control_terminal(PluginInstance *in, GtkWidget *scroll)
{
    auto *t = new PluginInstance::PluginTerm();
    t->in = in;
    g_autofree gchar *dir =
        g_dir_make_tmp("ssh-terminal-pane-XXXXXX", nullptr);
    if (dir) {
        t->sock_dir = dir;
        t->sock_path = t->sock_dir + "/s";
        t->priv_path = t->sock_path + ".private";
        GSocketAddress *addr = G_SOCKET_ADDRESS(
            g_unix_socket_address_new(t->sock_path.c_str()));
        t->listener = g_socket_service_new();
        g_socket_listener_add_address(
            G_SOCKET_LISTENER(t->listener), addr, G_SOCKET_TYPE_STREAM,
            G_SOCKET_PROTOCOL_DEFAULT, nullptr, nullptr, nullptr);
        g_object_unref(addr);
        g_signal_connect(t->listener, "incoming",
                         G_CALLBACK(pane_op_incoming), t);
        if (in->private_mode)
            g_file_set_contents(t->priv_path.c_str(), "1", 1, nullptr);
        in->sock_dirs.push_back(t->sock_dir);
    }
    in->terms.push_back(t);
    in->control_term = t;

    GtkWidget *vte = vte_terminal_new();
    t->vte = vte;
    in->control_vte = vte;

    // look exactly like a Terminal9 pane: Monospace 10, the signature
    // green palette (overridable via ~/.config/terminal9/text-color and
    // background-color), and the same VTE behaviour flags panes use.
    GdkRGBA fg {0.9725, 0.8941, 0.3608, 1};   // rgb(248,228,92)
    GdkRGBA bg {0.0824, 0.5059, 0.1098, 1};   // rgb(21,129,28)
    auto load_look = [](const char *name, GdkRGBA &c) {
        g_autofree gchar *path = g_build_filename(
            g_get_user_config_dir(), "terminal9", name, nullptr);
        g_autofree gchar *val = nullptr;
        GdkRGBA parsed;
        if (g_file_get_contents(path, &val, nullptr, nullptr) &&
            gdk_rgba_parse(&parsed, val))
            c = parsed;
    };
    load_look("text-color", fg);
    load_look("background-color", bg);
    vte_terminal_set_colors(VTE_TERMINAL(vte), &fg, &bg, nullptr, 0);
    // A pane declared private (TERMINAL9_PANE_PRIVATE=1 on the window's
    // environ — see terminal9-native-plugin.h) keeps no scrollback.
    vte_terminal_set_scrollback_lines(VTE_TERMINAL(vte),
        g_strcmp0(g_getenv("TERMINAL9_PANE_PRIVATE"), "1") == 0 ? 0 : 10000);
    vte_terminal_set_allow_hyperlink(VTE_TERMINAL(vte), FALSE);
    vte_terminal_set_enable_sixel(VTE_TERMINAL(vte), FALSE);
    vte_terminal_set_scroll_on_output(VTE_TERMINAL(vte), FALSE);
    vte_terminal_set_scroll_on_keystroke(VTE_TERMINAL(vte), TRUE);
    vte_terminal_set_rewrap_on_resize(VTE_TERMINAL(vte), TRUE);
    vte_terminal_set_mouse_autohide(VTE_TERMINAL(vte), TRUE);
    vte_terminal_set_audible_bell(VTE_TERMINAL(vte), TRUE);
    {
        PangoFontDescription *font =
            pango_font_description_from_string("Monospace 10");
        vte_terminal_set_font(VTE_TERMINAL(vte), font);
        pango_font_description_free(font);
    }
    gtk_container_add(GTK_CONTAINER(scroll), vte);
    gtk_widget_show_all(scroll);

    g_signal_connect(vte, "key-press-event",
                     G_CALLBACK(ctrl_vte_key), in);
    g_object_set_data(G_OBJECT(vte), "term", t);
    g_signal_connect(
        vte, "child-exited",
        G_CALLBACK(+[](VteTerminal *v, gint, gpointer data) {
            PluginInstance *in = static_cast<PluginInstance *>(data);
            // `exit`/Ctrl+D/crash → close the whole window back to the
            // parent. `quiet` means we're already tearing down.
            if (in->quiet) return;
            vte_terminal_feed(
                v,
                "\r\n[control shell exited — close the window]\r\n", -1);
            if (in->host->close_window)
                in->host->close_window(in->window);
        }),
        in);
    spawn_control_shell(in, t, vte);
    /* Once the broker's join moves this window into the pane cgroup, our
       /proc/self/cgroup leaf is the pane id — put it in the title bar so
       it's clear which pane's gate owns this window. */
    in->pane_title_ticks = 0;
    if (in->waiting_for_pane)
        in->pane_title_source = g_timeout_add(250, pane_title_poll, in);
    gtk_widget_grab_focus(vte);
    term_announce(in, "Terminal9 pane ready — type `sshterm help`");
}

static void cleanup_term_sockets(PluginInstance *in)
{
    for (PluginInstance::PluginTerm *t : in->terms) {
        if (t->listener) {
            g_socket_service_stop(t->listener);
            g_object_unref(t->listener);
        }
        if (!t->sock_path.empty()) g_remove(t->sock_path.c_str());
        if (!t->priv_path.empty()) g_remove(t->priv_path.c_str());
        if (!t->sock_dir.empty()) g_rmdir(t->sock_dir.c_str());
        delete t;
    }
    in->terms.clear();
    if (in->cmd_listener) {
        g_socket_service_stop(in->cmd_listener);
        g_object_unref(in->cmd_listener);
        in->cmd_listener = nullptr;
    }
    if (!in->cmd_sock_path.empty())
        g_remove(in->cmd_sock_path.c_str());
}

// ---------------------------------------------------------- page builders

static void build_session_page(PluginInstance *in, GtkWidget *g)
{
    gtk_grid_set_row_spacing(GTK_GRID(g), 5);
    int r = grid_row(g);
    gtk_grid_attach(GTK_GRID(g),
                    mk_label("Specify the destination you want to connect to"),
                    0, r, 3, 1);
    r = grid_row(g);
    gtk_grid_attach(GTK_GRID(g), mk_label("Host Name (or IP address)"), 0, r,
                    1, 1);
    GtkWidget *he = gtk_entry_new();
    gtk_grid_attach(GTK_GRID(g), he, 1, r, 2, 1);
    in->host_entry = he;
    reg(in, "host", he);

    r = grid_row(g);
    gtk_grid_attach(GTK_GRID(g), mk_label("Port"), 0, r, 1, 1);
    GtkWidget *ps = gtk_spin_button_new_with_range(1, 65535, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(ps), 22);
    gtk_grid_attach(GTK_GRID(g), ps, 1, r, 2, 1);
    in->port_spin = ps;
    reg(in, "port", ps);

    r = grid_row(g);
    gtk_grid_attach(GTK_GRID(g), mk_label("Connection type:"), 0, r, 1, 1);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    struct { const char *label; int proto; const char *req; } protos[] = {
        {"SSH", PROTO_SSH, "ssh"},
        {"Telnet", PROTO_TELNET, "telnet"},
        {"Rlogin", PROTO_RLOGIN, "socat"},
        {"Serial", PROTO_SERIAL, "socat"},
        {"Raw", PROTO_RAW, "nc"},
        {"SUPDUP", PROTO_SUPDUP, "socat"},
    };
    GtkWidget *first = nullptr;
    for (auto &p : protos) {
        GtkWidget *b =
            first ? gtk_radio_button_new_with_label_from_widget(
                        GTK_RADIO_BUTTON(first), p.label)
                  : gtk_radio_button_new_with_label(nullptr, p.label);
        g_object_set_data(G_OBJECT(b), "value", GINT_TO_POINTER(p.proto));
        gtk_box_pack_start(GTK_BOX(box), b, FALSE, FALSE, 0);
        if (!have_binary(p.req)) {
            gtk_widget_set_sensitive(b, FALSE);
            gtk_widget_set_tooltip_text(
                b, (std::string("requires `") + p.req + "`").c_str());
        }
        if (!first) first = b;
    }
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(first), TRUE);
    in->proto_ssh = first;
    reg(in, "proto", first);
    gtk_grid_attach(GTK_GRID(g), box, 1, r, 2, 1);

    row_sep(g);
    gtk_grid_attach(GTK_GRID(g), mk_label("Load, save or delete a stored session"),
                    0, grid_row(g), 3, 1);
    in->saved_list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(in->saved_list), GTK_SELECTION_SINGLE);
    GtkWidget *profiles = scroll_page(in->saved_list);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(profiles), 156);
    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(profiles), GTK_SHADOW_IN);
    gtk_widget_set_hexpand(profiles, TRUE);
    int srow = grid_row(g);
    gtk_grid_attach(GTK_GRID(g), profiles, 0, srow, 2, 1);
    GtkWidget *sbtn = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    struct { const char *l; int id; } acts[] = {
        {"Load", 1}, {"Save", 2}, {"Delete", 3},
    };
    for (auto &a : acts) {
        GtkWidget *b = gtk_button_new_with_label(a.l);
        g_object_set_data(G_OBJECT(b), "act", GINT_TO_POINTER(a.id));
        g_object_set_data(G_OBJECT(b), "instance", in);
        g_signal_connect(
            b, "clicked",
            G_CALLBACK(+[](GtkButton *btn, gpointer) {
                PluginInstance *in = static_cast<PluginInstance *>(
                    g_object_get_data(G_OBJECT(btn), "instance"));
                int act = GPOINTER_TO_INT(
                    g_object_get_data(G_OBJECT(btn), "act"));
                GtkListBoxRow *row = gtk_list_box_get_selected_row(
                    GTK_LIST_BOX(in->saved_list));
                std::string selected;
                if (row)
                    selected = gtk_label_get_text(GTK_LABEL(gtk_bin_get_child(GTK_BIN(row))));
                std::string name = w_text(in, "saved_sessions");
                std::string target = name.empty() ? selected : name;
                if (act == 1 && !selected.empty()) {
                    Settings s;
                    if (load_session_file(in, selected, &s))
                        apply_settings(in, s);
                } else if (act == 2 && !target.empty() &&
                           !in->private_mode) {
                    Settings s = collect_settings(in);
                    s.name = target;
                    save_session_file(in, s);
                    refresh_saved_sessions(in);
                } else if (act == 3 && !selected.empty()) {
                    std::string p = sessions_dir(in) + "/" + selected;
                    g_remove(p.c_str());
                    refresh_saved_sessions(in);
                }
            }),
            nullptr);
        gtk_box_pack_start(GTK_BOX(sbtn), b, TRUE, TRUE, 0);
    }
    gtk_grid_attach(GTK_GRID(g), sbtn, 2, srow, 1, 1);
    row_entry(in, g, "saved_sessions", "Profile name");

    row_radio(in, g, "close_on_exit", "Close window on exit:",
              {{"Always", CLOSE_ALWAYS},
               {"Never", CLOSE_NEVER},
               {"Only on clean exit", CLOSE_CLEAN}},
              CLOSE_CLEAN);

    row_sep(g);
    GtkWidget *open = gtk_button_new_with_mnemonic("_Open");
    gtk_widget_set_hexpand(open, TRUE);
    g_signal_connect(
        open, "clicked",
        G_CALLBACK(+[](GtkButton *, gpointer d) {
            connect_ssh(static_cast<PluginInstance *>(d));
        }),
        in);
    gtk_grid_attach(GTK_GRID(g), open, 0, grid_row(g), 3, 1);
}

static void build_logging_page(PluginInstance *in, GtkWidget *g)
{
    int r = grid_row(g);
    gtk_grid_attach(GTK_GRID(g), mk_label("Session logging:"), 0, r, 1, 1);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    struct { const char *l; int v; bool ok; } opts[] = {
        {"None", LOG_NONE, true},
        {"Printable output", LOG_PRINTABLE, true},
        {"All session output", LOG_ALL, true},
        {"SSH packets", LOG_PACKETS, false},
        {"SSH packets and raw data", LOG_SSHRAW, false},
    };
    GtkWidget *first = nullptr;
    for (auto &o : opts) {
        GtkWidget *b = first
            ? gtk_radio_button_new_with_label_from_widget(
                  GTK_RADIO_BUTTON(first), o.l)
            : gtk_radio_button_new_with_label(nullptr, o.l);
        g_object_set_data(G_OBJECT(b), "value", GINT_TO_POINTER(o.v));
        if (!o.ok) {
            gtk_widget_set_sensitive(b, FALSE);
            gtk_widget_set_tooltip_text(
                b, "SSH packet logging requires PuTTY's own SSH engine");
        }
        gtk_box_pack_start(GTK_BOX(box), b, FALSE, FALSE, 0);
        if (!first) first = b;
    }
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(first), TRUE);
    reg(in, "logtype", first);
    gtk_grid_attach(GTK_GRID(g), box, 1, r, 2, 1);

    row_entry(in, g, "logfilename", "Log file name:", "~/putty.log");
    row_text(g, "(Log file name can contain &Y, &M, &D for date,"
             " &T for time, &H for host name, and &P for port number)");
    row_radio(in, g, "logxfovr",
              "What to do if the log file already exists:",
              {{"Always overwrite it", LOG_OVR},
               {"Always append to the end of it", LOG_APN},
               {"Ask the user every time", LOG_ASK}},
              LOG_ASK);
    row_check(in, g, "logflush", "Flush log file frequently", false,
              "Handled by the tee pipe (always line-buffered)");
    row_check(in, g, "logheader", "Include header", true);
    row_check(in, g, "logomitpass", "Omit known password fields", true,
              "Passwords are prompted by ssh, not logged");
    row_check(in, g, "logomitdata", "Omit session data", false,
              "Only meaningful for SSH packet logging");
}

static void build_terminal_page(PluginInstance *in, GtkWidget *g)
{
    row_check(in, g, "wrap_mode", "Auto wrap mode initially on", true);
    row_check(in, g, "dec_om", "DEC Origin Mode initially on", false);
    row_check(in, g, "lfhascr", "Implicit CR in every LF", false);
    row_check(in, g, "crhaslf", "Implicit LF in every CR", false,
              "VTE handles CR/LF interpretation internally");
    row_check(in, g, "bce",
              "Use background colour to erase screen", true,
              "VTE always erases with background colour");
    row_check(in, g, "blinktext", "Enable blinking text", true);
    row_entry(in, g, "answerback", "Answerback to ^E:", "PuTTY");
    gtk_widget_set_tooltip_text(w(in, "answerback"),
                              "VTE does not expose answerback configuration");
    row_radio(in, g, "localecho", "Local echo:",
              {{"Auto", TRI_AUTO}, {"Force on", TRI_ON},
               {"Force off", TRI_OFF}},
              TRI_AUTO);
    gtk_widget_set_tooltip_text(w(in, "localecho"),
                              "Local echo is controlled by the remote pty");
    row_radio(in, g, "localedit", "Local line editing:",
              {{"Auto", TRI_AUTO}, {"Force on", TRI_ON},
               {"Force off", TRI_OFF}},
              TRI_AUTO);
    gtk_widget_set_tooltip_text(
        w(in, "localedit"),
        "Line editing happens in the remote shell, not the emulator");
}

static void build_keyboard_page(PluginInstance *in, GtkWidget *g)
{
    gtk_grid_attach(GTK_GRID(g), mk_label("Change the sequences sent by:"),
                    0, grid_row(g), 3, 1);
    row_radio(in, g, "bksp_is_delete", "The Backspace key",
              {{"Control-H", 0}, {"Control-? (127)", 1}}, 1);
    row_radio(in, g, "rxvt_homeend", "The Home and End keys",
              {{"Standard", 0}, {"rxvt", 1}}, 0);
    row_radio(in, g, "funky_type", "The Function keys and keypad",
              {{"ESC[n~", FUNKY_TILDE}, {"Linux", FUNKY_LINUX},
               {"Xterm R6", FUNKY_XTERM}, {"VT400", FUNKY_VT400},
               {"VT100+", FUNKY_VT100P}, {"SCO", FUNKY_SCO},
               {"Xterm 216+", FUNKY_XTERM_216}},
              FUNKY_TILDE);
    row_radio(in, g, "sharrow_type",
              "Shift/Ctrl/Alt with the arrow keys",
              {{"Ctrl toggles app mode", SHARROW_APPLICATION},
               {"xterm-style bitmap", SHARROW_BITMAP}},
              SHARROW_APPLICATION);
    gtk_grid_attach(GTK_GRID(g), mk_label("Application keypad settings:"),
                    0, grid_row(g), 3, 1);
    row_radio(in, g, "app_cursor", "Initial state of cursor keys:",
              {{"Normal", 0}, {"Application", 1}}, 0);
    row_radio(in, g, "keypad_mode", "Initial state of numeric keypad:",
              {{"Normal", 0}, {"Application", 1}, {"NetHack", 2}}, 0);
}

static void build_bell_page(PluginInstance *in, GtkWidget *g)
{
    gtk_grid_attach(GTK_GRID(g), mk_label("Set the style of bell"), 0,
                    grid_row(g), 3, 1);
    row_radio(in, g, "beep", "Action to happen when a bell occurs:",
              {{"None (bell disabled)", BELL_DISABLED},
               {"Make default system alert sound", BELL_DEFAULT},
               {"Visual bell (flash window)", BELL_VISUAL}},
              BELL_DEFAULT);
    gtk_grid_attach(GTK_GRID(g),
                    mk_label("Control the bell overload behaviour"), 0,
                    grid_row(g), 3, 1);
    row_check(in, g, "bellovl",
              "Bell is temporarily disabled when over-used", false);
    row_spin(in, g, "bellovl_n", "Over-use means this many bells...", 1,
             100, 5);
    row_spin(in, g, "bellovl_t", "... in this many seconds", 1, 600, 2);
    row_text(g, "The bell is re-enabled after a few seconds of silence.");
    row_spin(in, g, "bellovl_s", "Seconds of silence required", 1, 600,
             5);
}

static void build_features_page(PluginInstance *in, GtkWidget *g)
{
    row_check(in, g, "no_applic_c", "Disable application cursor keys mode",
              false, "VTE manages application modes internally");
    row_check(in, g, "no_applic_k", "Disable application keypad mode",
              false, "VTE manages application modes internally");
    row_check(in, g, "no_mouse_rep",
              "Disable xterm-style mouse reporting", false,
              "VTE manages mouse reporting internally");
    row_check(in, g, "no_remote_resize",
              "Disable remote-controlled terminal resizing", false,
              "VTE handles resize sequences internally");
    row_check(in, g, "no_alt_screen",
              "Disable switching to alternate terminal screen", false,
              "VTE manages the alternate screen internally");
    row_check(in, g, "no_remote_wintitle",
              "Disable remote-controlled window title changing", false);
    row_radio(in, g, "remote_qtitle",
              "Response to remote title query (SECURITY):",
              {{"None", TRI_OFF}, {"Empty string", TRI_AUTO},
               {"Window title", TRI_ON}},
              TRI_ON);
    gtk_widget_set_tooltip_text(w(in, "remote_qtitle"),
                              "VTE answers title queries itself");
    row_check(in, g, "no_remote_clearscroll",
              "Disable remote-controlled clearing of scrollback", false,
              "VTE manages scrollback clearing internally");
    row_check(in, g, "no_dbackspace",
              "Disable destructive backspace on server sending ^?", false,
              "VTE interprets ^? internally");
    row_check(in, g, "no_remote_charset",
              "Disable remote-controlled character set configuration",
              false, "VTE manages charset switching internally");
    row_check(in, g, "no_arabicshaping", "Disable Arabic text shaping",
              false);
    row_check(in, g, "no_bidi", "Disable bidirectional text display",
              false);
    row_check(in, g, "no_bracketed_paste",
              "Disable bracketed paste mode", false,
              "VTE manages bracketed paste internally");
}

static void build_window_page(PluginInstance *in, GtkWidget *g)
{
    row_spin(in, g, "width", "Columns", 20, 500, 80);
    row_spin(in, g, "height", "Rows", 5, 500, 24);
    row_spin(in, g, "savelines", "Lines of scrollback", 0, 2000000,
             10000);
    row_check(in, g, "scrollbar", "Display scrollbar", false);
    row_check(in, g, "scroll_on_key", "Reset scrollback on keypress",
              true);
    row_check(in, g, "scroll_on_disp",
              "Reset scrollback on display activity", false);
    row_na(g, "Push erased text into scrollback",
           "VTE has no API to push erased text into scrollback");
}

static void build_appearance_page(PluginInstance *in, GtkWidget *g)
{
    int r = grid_row(g);
    gtk_grid_attach(GTK_GRID(g), mk_label("Font used in the terminal window"),
                    0, r, 1, 1);
    GtkWidget *fb = gtk_font_button_new();
    reg(in, "font", fb);
    gtk_grid_attach(GTK_GRID(g), fb, 1, r, 2, 1);
    row_radio(in, g, "cursor_type", "Cursor appearance:",
              {{"Block", CURSOR_BLOCK}, {"Underline", CURSOR_UNDERLINE},
               {"Vertical line", CURSOR_IBEAM}},
              CURSOR_BLOCK);
    row_check(in, g, "blink_cur", "Cursor blinks", true);
    row_check(in, g, "hide_mouseptr",
              "Hide mouse pointer when typing in window", false);
    row_spin(in, g, "window_border",
             "Gap between text and window edge:", 0, 64, 1);
}

static void build_behaviour_page(PluginInstance *in, GtkWidget *g)
{
    row_entry(in, g, "wintitle", "Window title:", "");
    row_check(in, g, "win_name_always",
              "Separate window and icon titles", false,
              "Single title is used for both");
    row_check(in, g, "warn_on_close", "Warn before closing window", true);
    row_check(in, g, "alt_enter_fs", "Full screen on Alt-Enter", true);
}

static void build_translation_page(PluginInstance *in, GtkWidget *g)
{
    int r = grid_row(g);
    gtk_grid_attach(GTK_GRID(g), mk_label("Remote character set:"), 0, r,
                    1, 1);
    GtkWidget *ec = gtk_combo_box_text_new_with_entry();
    for (int i = 0; encodings[i]; i++)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(ec),
                                       encodings[i]);
    gtk_entry_set_text(
        GTK_ENTRY(gtk_bin_get_child(GTK_BIN(ec))), "UTF-8");
    reg(in, "line_codepage", ec);
    gtk_grid_attach(GTK_GRID(g), ec, 1, r, 2, 1);
    row_check(in, g, "cjk_ambig_wide",
              "Treat CJK ambiguous characters as wide", false);
    row_check(in, g, "rawcnp",
              "Copy and paste line drawing characters as lqqqk", false,
              "VTE maps line drawing on copy internally");
    row_check(in, g, "utf8linedraw",
              "Enable VT100 line drawing even in UTF-8 mode", false,
              "VTE always supports line-drawing glyphs");
}

static void build_selection_page(PluginInstance *in, GtkWidget *g)
{
    row_radio(in, g, "mouse_right",
              "Action of mouse buttons (right button):",
              {{"Extend selection (xterm)", 0}, {"Paste", 1},
               {"Show context menu", 2}},
              0);
    row_check(in, g, "mouse_override",
              "Shift overrides application's use of mouse", true,
              "VTE always honours Shift for selection");
    row_check(in, g, "mouseautocopy", "Auto-copy selected text", false,
              "VTE copies selection to the primary clipboard automatically");
    row_check(in, g, "paste_controls",
              "Permit control characters in pasted text", false,
              "Control characters are passed through as-is");
}

static void build_copy_page(PluginInstance *in, GtkWidget *g)
{
    row_text(g,
             "Character classes for word selection. Enter characters that"
             " should break words on double-click (VTE word-char"
             " exceptions):");
    row_entry(in, g, "word_chars", "Word separator characters:", "");
}

static void build_colours_page(PluginInstance *in, GtkWidget *g)
{
    row_check(in, g, "ansi_colour",
              "Allow terminal to specify ANSI colours", true);
    row_check(in, g, "xterm_256_colour",
              "Allow terminal to use xterm 256-colour mode", true);
    row_check(in, g, "true_colour",
              "Allow terminal to use 24-bit colours", true);
    row_radio(in, g, "bold_style", "Indicate bolded text by changing:",
              {{"The font", BOLD_FONT}, {"The colour", BOLD_COLOUR},
               {"Both", BOLD_BOTH}},
              BOLD_FONT);
    row_check(in, g, "use_colours",
              "Override terminal colours (below):", false);
    {
        int r = grid_row(g);
        gtk_grid_attach(GTK_GRID(g), mk_label("Foreground"), 0, r, 1, 1);
        GtkWidget *f = gtk_color_button_new();
        GdkRGBA c {};
        gdk_rgba_parse(&c, "#f8e45c");
        gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(f), &c);
        reg(in, "fg_colour", f);
        gtk_grid_attach(GTK_GRID(g), f, 1, r, 1, 1);
    }
    {
        int r = grid_row(g);
        gtk_grid_attach(GTK_GRID(g), mk_label("Background"), 0, r, 1, 1);
        GtkWidget *b = gtk_color_button_new();
        GdkRGBA c {};
        gdk_rgba_parse(&c, "#1e1e1e");
        gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(b), &c);
        reg(in, "bg_colour", b);
        gtk_grid_attach(GTK_GRID(g), b, 1, r, 1, 1);
    }
    row_check(in, g, "use_cursor_colour", "Custom cursor colour", false);
    {
        int r = grid_row(g);
        gtk_grid_attach(GTK_GRID(g), mk_label("Cursor colour"), 0, r, 1,
                        1);
        GtkWidget *c = gtk_color_button_new();
        GdkRGBA cc {};
        gdk_rgba_parse(&cc, "#ffffff");
        gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(c), &cc);
        reg(in, "cursor_colour", c);
        gtk_grid_attach(GTK_GRID(g), c, 1, r, 1, 1);
    }
}

static void build_connection_page(PluginInstance *in, GtkWidget *g)
{
    gtk_grid_attach(GTK_GRID(g),
                    mk_label("Sending of null packets to keep session active"),
                    0, grid_row(g), 3, 1);
    row_spin(in, g, "ping_interval",
             "Seconds between keepalives (0 to turn off)", 0, 3600, 0,
             "Mapped to ssh -o ServerAliveInterval");
    gtk_grid_attach(GTK_GRID(g), mk_label("Low-level TCP connection options"),
                    0, grid_row(g), 3, 1);
    row_check(in, g, "tcp_nodelay",
              "Disable Nagle's algorithm (TCP_NODELAY option)", true,
              "OpenSSH always sets TCP_NODELAY on interactive sessions");
    row_check(in, g, "tcp_keepalives",
              "Enable TCP keepalives (SO_KEEPALIVE option)", true);
    gtk_grid_attach(GTK_GRID(g), mk_label("Internet protocol version"), 0,
                    grid_row(g), 3, 1);
    row_radio(in, g, "addressfamily", nullptr,
              {{"Auto", ADDR_AUTO}, {"IPv4", ADDR_IPV4},
               {"IPv6", ADDR_IPV6}},
              ADDR_AUTO);
    gtk_grid_attach(GTK_GRID(g), mk_label("Logical name of remote host"), 0,
                    grid_row(g), 3, 1);
    row_entry(in, g, "loghost",
              "Logical name of remote host (e.g. for SSH key lookup):");
    gtk_grid_attach(GTK_GRID(g), mk_label("Command to run at connection event"),
                    0, grid_row(g), 3, 1);
    row_entry(in, g, "pre_connect", "Command to run before connection:");
}

static void build_data_page(PluginInstance *in, GtkWidget *g)
{
    gtk_grid_attach(GTK_GRID(g), mk_label("Login details"), 0,
                    grid_row(g), 3, 1);
    row_entry(in, g, "username", "Auto-login username");
    {
        std::string ul = "Use system username (" +
                         std::string(g_get_user_name()) + ")";
        row_radio(in, g, "username_from_env",
                  "When username is not specified:",
                  {{"Prompt", 0}, {ul.c_str(), 1}}, 0);
    }
    gtk_grid_attach(GTK_GRID(g), mk_label("Terminal details"), 0,
                    grid_row(g), 3, 1);
    row_entry(in, g, "termtype", "Terminal-type string", "xterm");
    row_entry(in, g, "termspeed", "Terminal speeds", "38400,38400");
    gtk_grid_attach(GTK_GRID(g), mk_label("Environment variables"), 0,
                    grid_row(g), 3, 1);
    in->env_list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(in->env_list),
                                    GTK_SELECTION_SINGLE);
    gtk_grid_attach(GTK_GRID(g), in->env_list, 0, grid_row(g), 3, 1);
    {
        int r = grid_row(g);
        GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        GtkWidget *var = gtk_entry_new(), *val = gtk_entry_new();
        GtkWidget *add = gtk_button_new_with_label("Add");
        GtkWidget *rem = gtk_button_new_with_label("Remove");
        reg(in, "env_var", var);
        reg(in, "env_val", val);
        gtk_entry_set_placeholder_text(GTK_ENTRY(var), "Variable");
        gtk_entry_set_placeholder_text(GTK_ENTRY(val), "Value");
        gtk_box_pack_start(GTK_BOX(h), var, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(h), val, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(h), add, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(h), rem, FALSE, FALSE, 0);
        g_object_set_data(G_OBJECT(add), "instance", in);
        g_object_set_data(G_OBJECT(rem), "instance", in);
        g_signal_connect(
            add, "clicked",
            G_CALLBACK(+[](GtkButton *btn, gpointer) {
                PluginInstance *in = static_cast<PluginInstance *>(
                    g_object_get_data(G_OBJECT(btn), "instance"));
                std::string v = w_text(in, "env_var");
                std::string x = w_text(in, "env_val");
                if (!v.empty()) add_env_row(in, v, x);
            }),
            nullptr);
        g_signal_connect(
            rem, "clicked",
            G_CALLBACK(+[](GtkButton *btn, gpointer) {
                PluginInstance *in = static_cast<PluginInstance *>(
                    g_object_get_data(G_OBJECT(btn), "instance"));
                GtkListBoxRow *row = gtk_list_box_get_selected_row(
                    GTK_LIST_BOX(in->env_list));
                if (row) gtk_widget_destroy(GTK_WIDGET(row));
            }),
            nullptr);
        gtk_grid_attach(GTK_GRID(g), h, 0, r, 3, 1);
    }
}

static void build_proxy_page(PluginInstance *in, GtkWidget *g)
{
    row_combo(in, g, "proxy_type", "Proxy type:",
              {"None", "SOCKS 4", "SOCKS 5", "HTTP", "Telnet",
               "Local"},
              PROXY_NONE);
    {
        int r = grid_row(g);
        gtk_grid_attach(GTK_GRID(g), mk_label("Proxy hostname"), 0, r, 1,
                        1);
        GtkWidget *e = gtk_entry_new();
        reg(in, "proxy_host", e);
        gtk_grid_attach(GTK_GRID(g), e, 1, r, 1, 1);
    }
    row_spin(in, g, "proxy_port", "Port", 1, 65535, 1080);
    row_entry(in, g, "proxy_exclude", "Exclude Hosts/IPs");
    row_check(in, g, "even_proxy_localhost",
              "Consider proxying local host connections", false);
    row_radio(in, g, "proxy_dns", "Do DNS name lookup at proxy end:",
              {{"No", TRI_OFF}, {"Auto", TRI_AUTO}, {"Yes", TRI_ON}},
              TRI_AUTO);
    row_entry(in, g, "proxy_username", "Username");
    {
        int r = grid_row(g);
        gtk_grid_attach(GTK_GRID(g), mk_label("Password"), 0, r, 1, 1);
        GtkWidget *p = gtk_entry_new();
        gtk_entry_set_visibility(GTK_ENTRY(p), FALSE);
        reg(in, "proxy_password", p);
        gtk_grid_attach(GTK_GRID(g), p, 1, r, 2, 1);
    }
    row_entry(in, g, "proxy_telnet_command",
              "Command to send to proxy (for some types)");
    row_radio(in, g, "proxy_log",
              "Print proxy diagnostics in the terminal window",
              {{"No", TRI_OFF}, {"Yes", TRI_ON},
               {"Only until session starts", TRI_AUTO}},
              TRI_AUTO);
}

static void build_telnet_page(PluginInstance *in, GtkWidget *g)
{
    row_radio(in, g, "rfc_environ",
              "Handling of OLD_ENVIRON ambiguity:",
              {{"BSD (commonplace)", 0}, {"RFC 1408 (unusual)", 1}}, 0);
    gtk_widget_set_tooltip_text(
        w(in, "rfc_environ"),
        "Environment negotiation is handled by the telnet client");
    row_radio(in, g, "passive_telnet", "Telnet negotiation mode:",
              {{"Passive", 1}, {"Active", 0}}, 0);
    gtk_widget_set_tooltip_text(
        w(in, "passive_telnet"),
        "The system telnet client performs active negotiation");
    row_check(in, g, "telnet_keyboard",
              "Keyboard sends Telnet special commands", false,
              "System telnet sends standard sequences");
    row_check(in, g, "telnet_newline",
              "Return key sends Telnet New Line instead of ^M", false);
}

static void build_rlogin_page(PluginInstance *in, GtkWidget *g)
{
    row_entry(in, g, "localusername", "Local username:",
              g_get_user_name());
}

static void build_supdup_page(PluginInstance *in, GtkWidget *g)
{
    row_entry(in, g, "supdup_location", "Location string");
    row_radio(in, g, "supdup_ascii", "Extended ASCII Character set:",
              {{"None", SUP_ASCII}, {"ITS", SUP_ITS},
               {"WAITS", SUP_WAITS}},
              SUP_ASCII);
    row_check(in, g, "supdup_more", "**MORE** processing", false);
    row_check(in, g, "supdup_scroll", "Terminal scrolling", false);
}

static void build_serial_page(PluginInstance *in, GtkWidget *g)
{
    gtk_grid_attach(GTK_GRID(g), mk_label("Select a serial line"), 0,
                    grid_row(g), 3, 1);
    row_entry(in, g, "serline", "Serial line to connect to",
              "/dev/ttyS0");
    gtk_grid_attach(GTK_GRID(g), mk_label("Configure the serial line"), 0,
                    grid_row(g), 3, 1);
    row_spin(in, g, "serspeed", "Speed (baud)", 50, 4000000, 9600);
    row_spin(in, g, "serdatabits", "Data bits", 5, 8, 8);
    row_spin(in, g, "serstopbits", "Stop bits", 1, 2, 1);
    row_combo(in, g, "serparity", "Parity",
              {"None", "Odd", "Even", "Mark", "Space"}, PAR_NONE);
    row_combo(in, g, "serflow", "Flow control",
              {"None", "XON/XOFF", "RTS/CTS", "DSR/DTR"},
              FLOW_XONXOFF);
}

static void build_ssh_page(PluginInstance *in, GtkWidget *g)
{
    row_entry(in, g, "remote_cmd", "Remote command:");
    row_check(in, g, "ssh_no_shell",
              "Don't start a shell or command at all", false);
    row_check(in, g, "compression", "Enable compression", false);
    row_check(in, g, "ssh_connection_sharing",
              "Share SSH connections if possible", false,
              "ssh -o ControlMaster=auto ControlPath=~/.ssh/cm-%C");
    gtk_grid_attach(GTK_GRID(g),
                    mk_label("Permitted roles in a shared connection:"),
                    0, grid_row(g), 3, 1);
    row_check(in, g, "sharing_upstream",
              "Upstream (connecting to the real server)", true,
              "ControlMaster=auto makes this connection usable as upstream");
    row_check(in, g, "sharing_downstream",
              "Downstream (connecting to the upstream PuTTY)", true);
    gtk_grid_attach(GTK_GRID(g), mk_label("SSH protocol version:"), 0,
                    grid_row(g), 3, 1);
    row_radio(in, g, "sshprot", nullptr,
              {{"2 only", 2}, {"1 only", 1}, {"2 preferred", 3}},
              2);
    gtk_widget_set_tooltip_text(
        w(in, "sshprot"),
        "OpenSSH no longer implements SSH-1; only '2 only' has an effect");
    row_sep(g);
    row_entry(in, g, "proxyjump", "ProxyJump host (-J):");
    row_entry(in, g, "extra_opts", "Extra ssh arguments:");
}

static void build_kex_page(PluginInstance *in, GtkWidget *g)
{
    row_text(g, "Key exchange algorithm selection policy — preference"
             " order, comma-separated (ssh -o KexAlgorithms):");
    row_entry(in, g, "kex_prefs", "Kex algorithms:");
    gtk_widget_set_tooltip_text(
        w(in, "kex_prefs"),
        "e.g. sntrup761x25519-sha512@openssh.com,curve25519-sha256,…");
    row_check(in, g, "try_gssapi_kex", "Attempt GSSAPI key exchange",
              false);
    row_spin(in, g, "rekey_time",
             "Max minutes before rekey (0 for no limit)", 0, 1440, 60,
             "ssh -o RekeyLimit data time");
    row_spin(in, g, "gssapi_rekey",
             "Minutes between GSS checks (0 for never)", 0, 1440, 2,
             "Not applicable to OpenSSH");
    row_entry(in, g, "rekey_data",
              "Max data before rekey (0 for no limit)", "1G");
    row_text(g, "(Use 1M for 1 megabyte, 1G for 1 gigabyte etc)");
}

static void build_hostkeys_page(PluginInstance *in, GtkWidget *g)
{
    row_text(g, "Host key algorithm selection policy — comma-separated"
             " (ssh -o HostKeyAlgorithms):");
    row_entry(in, g, "hostkey_prefs", "Host key algorithms:");
    row_check(in, g, "prefer_known_hostkeys",
              "Prefer algorithms for which a host key is known", true,
              "OpenSSH picks host-key algorithms from known_hosts itself");
    row_text(g, "Host keys or fingerprints to accept "
             "(appended to a session known_hosts file):");
    in->hostkey_list = gtk_list_box_new();
    gtk_grid_attach(GTK_GRID(g), in->hostkey_list, 0, grid_row(g), 3, 1);
    {
        int r = grid_row(g);
        GtkWidget *e = gtk_entry_new();
        GtkWidget *add = gtk_button_new_with_label("Add key");
        reg(in, "hostkey_entry", e);
        gtk_grid_attach(GTK_GRID(g), e, 0, r, 1, 1);
        g_object_set_data(G_OBJECT(add), "instance", in);
        g_signal_connect(
            add, "clicked",
            G_CALLBACK(+[](GtkButton *btn, gpointer) {
                PluginInstance *in = static_cast<PluginInstance *>(
                    g_object_get_data(G_OBJECT(btn), "instance"));
                std::string k = w_text(in, "hostkey_entry");
                if (!k.empty()) add_hostkey_row(in, k);
            }),
            nullptr);
        gtk_grid_attach(GTK_GRID(g), add, 1, r, 1, 1);
        GtkWidget *rem = gtk_button_new_with_label("Remove");
        g_object_set_data(G_OBJECT(rem), "instance", in);
        g_signal_connect(
            rem, "clicked",
            G_CALLBACK(+[](GtkButton *btn, gpointer) {
                PluginInstance *in = static_cast<PluginInstance *>(
                    g_object_get_data(G_OBJECT(btn), "instance"));
                GtkListBoxRow *row = gtk_list_box_get_selected_row(
                    GTK_LIST_BOX(in->hostkey_list));
                if (row) gtk_widget_destroy(GTK_WIDGET(row));
            }),
            nullptr);
        gtk_grid_attach(GTK_GRID(g), rem, 2, r, 1, 1);
    }
    row_text(g, "Host CA certificates: use extra ssh args, e.g."
             " -oHostKeyAlgorithms=… -oHostCertificate=…");
}

static void build_cipher_page(PluginInstance *in, GtkWidget *g)
{
    row_text(g, "Encryption cipher selection policy — comma-separated"
             " (ssh -o Ciphers):");
    row_entry(in, g, "cipher_prefs", "Ciphers:");
    row_check(in, g, "ssh2_des_cbc",
              "Enable legacy use of single-DES in SSH-2", false,
              "Appends +3des-cbc — most modern OpenSSH builds lack it");
}

static void build_auth_page(PluginInstance *in, GtkWidget *g)
{
    row_check(in, g, "ssh_show_banner",
              "Display pre-authentication banner (SSH-2 only)", true);
    row_check(in, g, "ssh_no_userauth",
              "Bypass authentication entirely (SSH-2 only)", false,
              "-o PreferredAuthentications=none");
    row_check(in, g, "ssh_no_trivial_userauth",
              "Disconnect if authentication succeeds trivially", false,
              "No OpenSSH equivalent — ignored");
    row_check(in, g, "tryagent",
              "Attempt authentication using agent", true,
              "-o IdentityAgent=none when off");
    row_check(in, g, "try_tis_auth", "Attempt TIS or CryptoCard auth",
              true, "-o KbdInteractiveAuthentication");
    row_check(in, g, "try_ki_auth",
              "Attempt 'keyboard-interactive' auth (SSH-2)", true,
              "-o KbdInteractiveAuthentication");
    row_check(in, g, "agentfwd", "Allow agent forwarding", false);
    row_check(in, g, "change_username",
              "Allow attempted changes of username in SSH-2", true,
              "OpenSSH retries authentication internally");
}

static void build_credentials_page(PluginInstance *in, GtkWidget *g)
{
    row_filesel(in, g, "keyfile", "Private key file for authentication:");
    row_filesel(in, g, "detached_cert",
                "Certificate to use with the private key:");
    row_entry(in, g, "auth_plugin", "Plugin command to run", "");
    gtk_widget_set_tooltip_text(w(in, "auth_plugin"),
                              "PuTTY-specific auth plugins; unused here");
}

static void build_gssapi_page(PluginInstance *in, GtkWidget *g)
{
    row_check(in, g, "try_gssapi_auth",
              "Attempt GSSAPI authentication (SSH-2 only)", false);
    row_check(in, g, "try_gssapi_kex2",
              "Attempt GSSAPI key exchange (SSH-2 only)", false);
    row_check(in, g, "gssapifwd",
              "Allow GSSAPI credential delegation", false);
    row_entry(in, g, "gss_custom",
              "User-supplied GSSAPI library path:", "");
    gtk_widget_set_tooltip_text(w(in, "gss_custom"),
                              "OpenSSH uses the system GSSAPI library");
}

static void build_tty_page(PluginInstance *in, GtkWidget *g)
{
    row_check(in, g, "nopty", "Don't allocate a pseudo-terminal", false,
              "ssh -T");
    row_text(g, "Terminal modes to send (name/value, sent with the pty"
             " request — passed through as extra ssh args):");
    in->ttymodes_list = gtk_list_box_new();
    gtk_grid_attach(GTK_GRID(g), in->ttymodes_list, 0, grid_row(g), 3, 1);
    {
        int r = grid_row(g);
        GtkWidget *mode = gtk_entry_new(), *val = gtk_entry_new();
        GtkWidget *set = gtk_button_new_with_label("Set");
        GtkWidget *rem = gtk_button_new_with_label("Remove");
        gtk_entry_set_placeholder_text(GTK_ENTRY(mode), "Mode");
        gtk_entry_set_placeholder_text(GTK_ENTRY(val), "Value");
        reg(in, "ttymode_mode", mode);
        reg(in, "ttymode_val", val);
        gtk_grid_attach(GTK_GRID(g), mode, 0, r, 1, 1);
        gtk_grid_attach(GTK_GRID(g), val, 1, r, 1, 1);
        GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_box_pack_start(GTK_BOX(h), set, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(h), rem, FALSE, FALSE, 0);
        gtk_grid_attach(GTK_GRID(g), h, 2, r, 1, 1);
        g_object_set_data(G_OBJECT(set), "instance", in);
        g_object_set_data(G_OBJECT(rem), "instance", in);
        g_signal_connect(
            set, "clicked",
            G_CALLBACK(+[](GtkButton *btn, gpointer) {
                PluginInstance *in = static_cast<PluginInstance *>(
                    g_object_get_data(G_OBJECT(btn), "instance"));
                std::string m = w_text(in, "ttymode_mode");
                std::string v = w_text(in, "ttymode_val");
                if (!m.empty()) add_ttymode_row(in, m, v);
            }),
            nullptr);
        g_signal_connect(
            rem, "clicked",
            G_CALLBACK(+[](GtkButton *btn, gpointer) {
                PluginInstance *in = static_cast<PluginInstance *>(
                    g_object_get_data(G_OBJECT(btn), "instance"));
                GtkListBoxRow *row = gtk_list_box_get_selected_row(
                    GTK_LIST_BOX(in->ttymodes_list));
                if (row) gtk_widget_destroy(GTK_WIDGET(row));
            }),
            nullptr);
    }
    row_text(g, "Sent via extra ssh args (-o SendEnv/-o SetEnv won't"
             " carry termios modes — OpenSSH passes modes itself).");
}

static void build_x11_page(PluginInstance *in, GtkWidget *g)
{
    row_check(in, g, "x11_forward", "Enable X11 forwarding", false);
    row_entry(in, g, "x11_display", "X display location");
    gtk_widget_set_tooltip_text(w(in, "x11_display"),
                              "Passed via -o XAuthLocation is not right;"
                              " use DISPLAY env var instead — kept for"
                              " parity");
    row_radio(in, g, "x11_auth", "Remote X11 authentication protocol",
              {{"MIT-MAGIC-COOKIE-1", X11_MIT},
               {"XDM-Authorization-1", X11_XDM}},
              X11_MIT);
    gtk_widget_set_tooltip_text(w(in, "x11_auth"),
                              "MIT→ssh -X (untrusted), XDM→ssh -Y (trusted)");
}

static void build_tunnels_page(PluginInstance *in, GtkWidget *g)
{
    row_check(in, g, "lport_acceptall",
              "Local ports accept connections from other hosts", false,
              "ssh -g");
    row_check(in, g, "rport_acceptall",
              "Remote ports do the same (SSH-2 only)", false,
              "-R *:port:host:hport");
    row_text(g, "Forwarded ports:");
    in->tunnel_list = gtk_list_box_new();
    gtk_grid_attach(GTK_GRID(g), in->tunnel_list, 0, grid_row(g), 3, 1);
    {
        int r = grid_row(g);
        GtkWidget *rem = gtk_button_new_with_label("Remove");
        g_object_set_data(G_OBJECT(rem), "instance", in);
        g_signal_connect(
            rem, "clicked",
            G_CALLBACK(+[](GtkButton *btn, gpointer) {
                PluginInstance *in = static_cast<PluginInstance *>(
                    g_object_get_data(G_OBJECT(btn), "instance"));
                GtkListBoxRow *row = gtk_list_box_get_selected_row(
                    GTK_LIST_BOX(in->tunnel_list));
                if (row) gtk_widget_destroy(GTK_WIDGET(row));
            }),
            nullptr);
        gtk_grid_attach(GTK_GRID(g), rem, 0, r, 1, 1);
    }
    row_text(g, "Add new forwarded port:");
    row_radio(in, g, "tunnel_dir", nullptr,
              {{"Local", 'L'}, {"Remote", 'R'}, {"Dynamic", 'D'}}, 'L');
    {
        int r = grid_row(g);
        GtkWidget *src = gtk_entry_new(), *dst = gtk_entry_new();
        GtkWidget *add = gtk_button_new_with_label("Add");
        gtk_entry_set_placeholder_text(GTK_ENTRY(src), "Source port");
        gtk_entry_set_placeholder_text(GTK_ENTRY(dst), "Destination");
        reg(in, "tunnel_src", src);
        reg(in, "tunnel_dst", dst);
        gtk_grid_attach(GTK_GRID(g), src, 0, r, 1, 1);
        gtk_grid_attach(GTK_GRID(g), dst, 1, r, 1, 1);
        g_object_set_data(G_OBJECT(add), "instance", in);
        g_signal_connect(
            add, "clicked",
            G_CALLBACK(+[](GtkButton *btn, gpointer) {
                PluginInstance *in = static_cast<PluginInstance *>(
                    g_object_get_data(G_OBJECT(btn), "instance"));
                TunnelRule t;
                t.kind = (char)w_radio(in, "tunnel_dir", 'L');
                t.source = w_text(in, "tunnel_src");
                t.destination = w_text(in, "tunnel_dst");
                if (!t.source.empty()) add_tunnel_row(in, t);
            }),
            nullptr);
        gtk_grid_attach(GTK_GRID(g), add, 2, r, 1, 1);
    }
}

static void build_bugs_page(PluginInstance *in, GtkWidget *g)
{
    const char *items[] = {
        "Chokes on SSH-2 ignore messages",
        "Handles SSH-2 key re-exchange badly",
        "Chokes on PuTTY's SSH-2 'winadj' requests",
        "Replies to requests on closed channels",
        "Ignores SSH-2 maximum packet size",
        "Discards data sent before its greeting",
        "Chokes on PuTTY's full KEXINIT",
    };
    row_text(g, "Workarounds for known server bugs — these are internal"
             " to PuTTY's SSH engine; OpenSSH applies its own handling"
             " automatically:");
    for (auto *it : items)
        row_na(g, it, "Handled internally by OpenSSH");
}

static void build_morebugs_page(PluginInstance *in, GtkWidget *g)
{
    const char *items[] = {
        "Old RSA/SHA2 cert algorithm naming",
        "Requires padding on SSH-2 RSA signatures",
        "Only supports pre-RFC4419 SSH-2 DH GEX",
        "Miscomputes SSH-2 HMAC keys",
        "Misuses the session ID in SSH-2 PK auth",
        "Miscomputes SSH-2 encryption keys",
        "Chokes on SSH-1 ignore messages",
        "Refuses all SSH-1 password camouflage",
        "Chokes on SSH-1 RSA authentication",
    };
    row_text(g, "Further workarounds — internal to PuTTY's SSH engine;"
             " OpenSSH handles these cases automatically:");
    for (auto *it : items)
        row_na(g, it, "Handled internally by OpenSSH");
}

// --------------------------------------------------- tree + stack wiring

static void on_tree_select(GtkTreeSelection *sel, gpointer data)
{
    PluginInstance *in = static_cast<PluginInstance *>(data);
    GtkTreeModel *model;
    GtkTreeIter iter;
    if (!gtk_tree_selection_get_selected(sel, &model, &iter)) return;
    gchar *page = nullptr;
    gtk_tree_model_get(model, &iter, 1, &page, -1);
    if (page) {
        gtk_stack_set_visible_child_name(GTK_STACK(in->pages), page);
        g_free(page);
    }
}

static GtkTreeIter add_cat(GtkTreeStore *store, GtkTreeIter *parent,
                           const gchar *label, const gchar *page)
{
    GtkTreeIter it;
    gtk_tree_store_append(store, &it, parent);
    gtk_tree_store_set(store, &it, 0, label, 1, page, -1);
    return it;
}

static void add_page(PluginInstance *in, GtkTreeStore *store,
                     GtkTreeIter *parent, const gchar *label,
                     const gchar *page,
                     void (*builder)(PluginInstance *, GtkWidget *))
{
    GtkWidget *g = grid_new();
    in->cur_page = label;
    builder(in, g);
    in->cur_page.clear();
    // Let the full Session form determine the expanded pane height.
    // Longer settings pages scroll independently inside that space.
    GtkWidget *content = builder == build_session_page ? g : scroll_page(g);
    gtk_stack_add_named(GTK_STACK(in->pages), content, page);
    add_cat(store, parent, label, page);
}

// ------------------------------------------------------------- actions

static void menu_new_session(GtkMenuItem *, gpointer data)
{
    PluginInstance *in = static_cast<PluginInstance *>(data);
    gtk_expander_set_expanded(GTK_EXPANDER(in->config_expander), TRUE);
    gtk_widget_grab_focus(in->host_entry);
}

static void menu_close_session(GtkMenuItem *, gpointer data)
{
    PluginInstance *in = static_cast<PluginInstance *>(data);
    int p = gtk_notebook_get_current_page(GTK_NOTEBOOK(in->notebook));
    if (p < 0) return;
    for (auto *s : in->sessions) {
        if (gtk_notebook_page_num(GTK_NOTEBOOK(in->notebook), s->scroll)
            == p) {
            sess_close_tab(in, s);
            return;
        }
    }
}

static void menu_restart_session(GtkMenuItem *, gpointer data)
{
    PluginInstance *in = static_cast<PluginInstance *>(data);
    int p = gtk_notebook_get_current_page(GTK_NOTEBOOK(in->notebook));
    if (p < 0) return;
    for (auto *s : in->sessions) {
        if (gtk_notebook_page_num(GTK_NOTEBOOK(in->notebook), s->scroll)
            == p) {
            apply_settings(in, s->settings);
            connect_ssh(in);
            return;
        }
    }
}

static void menu_change_settings(GtkMenuItem *, gpointer data)
{
    PluginInstance *in = static_cast<PluginInstance *>(data);
    gtk_expander_set_expanded(GTK_EXPANDER(in->config_expander), TRUE);
}

// The terminal that clipboard/menu actions should act on: whichever VTE
// has focus (control pane or session), else the current session tab.
static VteTerminal *focused_vte(PluginInstance *in)
{
    if (in->window) {
        GtkWidget *f =
            gtk_window_get_focus(GTK_WINDOW(in->window));
        if (f && f == in->control_vte) return VTE_TERMINAL(f);
    }
    int p = gtk_notebook_get_current_page(GTK_NOTEBOOK(in->notebook));
    for (auto *s : in->sessions)
        if (gtk_notebook_page_num(GTK_NOTEBOOK(in->notebook), s->scroll)
            == p)
            return VTE_TERMINAL(s->vte);
    return in->control_vte ? VTE_TERMINAL(in->control_vte) : nullptr;
}

static void menu_copy(GtkMenuItem *, gpointer data)
{
    PluginInstance *in = static_cast<PluginInstance *>(data);
    VteTerminal *v = focused_vte(in);
    if (v && vte_terminal_get_has_selection(v))
        vte_terminal_copy_clipboard_format(v, VTE_FORMAT_TEXT);
}

static void menu_copy_all(GtkMenuItem *, gpointer data)
{
    PluginInstance *in = static_cast<PluginInstance *>(data);
    VteTerminal *v = focused_vte(in);
    if (!v) return;
    vte_terminal_select_all(v);
    vte_terminal_copy_clipboard_format(v, VTE_FORMAT_TEXT);
    vte_terminal_unselect_all(v);
}

static void menu_paste(GtkMenuItem *, gpointer data)
{
    PluginInstance *in = static_cast<PluginInstance *>(data);
    VteTerminal *v = focused_vte(in);
    if (v && !t9_paste_confirm(in, GTK_WIDGET(v)))
        vte_terminal_paste_clipboard(v);
}

static void menu_clear_scrollback(GtkMenuItem *, gpointer data)
{
    PluginInstance *in = static_cast<PluginInstance *>(data);
    int p = gtk_notebook_get_current_page(GTK_NOTEBOOK(in->notebook));
    if (p < 0) return;
    for (auto *s : in->sessions)
        if (gtk_notebook_page_num(GTK_NOTEBOOK(in->notebook), s->scroll)
            == p)
            vte_terminal_reset(VTE_TERMINAL(s->vte), TRUE, TRUE);
}

static void menu_reset_terminal(GtkMenuItem *, gpointer data)
{
    PluginInstance *in = static_cast<PluginInstance *>(data);
    int p = gtk_notebook_get_current_page(GTK_NOTEBOOK(in->notebook));
    if (p < 0) return;
    for (auto *s : in->sessions)
        if (gtk_notebook_page_num(GTK_NOTEBOOK(in->notebook), s->scroll)
            == p)
            vte_terminal_reset(VTE_TERMINAL(s->vte), TRUE, FALSE);
}

static void menu_about(GtkMenuItem *, gpointer data)
{
    PluginInstance *in = static_cast<PluginInstance *>(data);
    in->host->show_message(
            in->window, "terminal9-SSH", "terminal9-SSH — a PuTTY-style multi-protocol terminal.\n\n"
        "SSH via OpenSSH, Telnet/Raw via system clients, Serial/Rlogin/"
        "SUPDUP via socat. Session model mirrors the PuTTY config box.");
}

static void menu_quit(GtkMenuItem *, gpointer data)
{
    PluginInstance *in = static_cast<PluginInstance *>(data);
    if (in->host->close_window)
        in->host->close_window(in->window);
}

static void menu_event_log(GtkMenuItem *, gpointer data)
{
    PluginInstance *in = static_cast<PluginInstance *>(data);
    std::string msg = "Sessions:\n";
    for (auto *s : in->sessions)
        msg += "  " + s->target + (s->pid > 0 ? " (running)" : " (closed)") +
               "\n";
    in->host->show_message(
            in->window, "terminal9-SSH", msg.c_str());
}

// Alt-Enter fullscreen toggle (Window/Behaviour)
static gboolean on_window_key_press(GtkWidget *, GdkEventKey *ev,
                                    gpointer data)
{
    PluginInstance *in = static_cast<PluginInstance *>(data);
    if ((ev->state & GDK_MOD1_MASK) &&
        (ev->keyval == GDK_KEY_Return || ev->keyval == GDK_KEY_KP_Enter)) {
        // check the setting of the current session, or last used
        bool enabled = true;
        int p = gtk_notebook_get_current_page(GTK_NOTEBOOK(in->notebook));
        for (auto *s : in->sessions)
            if (gtk_notebook_page_num(GTK_NOTEBOOK(in->notebook),
                                      s->scroll) == p)
                enabled = s->settings.alt_enter_fs;
        if (!enabled || !in->window) return FALSE;
        if (in->alt_fs_fullscreened)
            gtk_window_unfullscreen(GTK_WINDOW(in->window));
        else
            gtk_window_fullscreen(GTK_WINDOW(in->window));
        in->alt_fs_fullscreened = !in->alt_fs_fullscreened;
        return TRUE;
    }
    return FALSE;
}

// --------------------------------------------------------------- build()

static GtkWidget *build_plugin_window(PluginInstance *in)
{
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    in->root = root;

    // "Session configuration" expander — collapses like PuTTY's dialog.
    in->config_expander =
        gtk_expander_new_with_mnemonic("Session _configuration");
    gtk_expander_set_expanded(GTK_EXPANDER(in->config_expander), TRUE);
    gtk_box_pack_start(GTK_BOX(root), in->config_expander, FALSE, FALSE,
                       0);

    GtkWidget *pane = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_container_add(GTK_CONTAINER(in->config_expander), pane);

    // left: category tree
    GtkTreeStore *store =
        gtk_tree_store_new(2, G_TYPE_STRING, G_TYPE_STRING);
    in->category_tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(store));
    gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(in->category_tree),
                                      FALSE);
    GtkCellRenderer *cr = gtk_cell_renderer_text_new();
    gtk_tree_view_insert_column_with_attributes(
        GTK_TREE_VIEW(in->category_tree), -1, nullptr, cr, "text", 0,
        nullptr);
    GtkWidget *tsw = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(tsw),
                                   GTK_POLICY_AUTOMATIC,
                                   GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(tsw, 200, 320);
    gtk_container_add(GTK_CONTAINER(tsw), in->category_tree);
    gtk_paned_pack1(GTK_PANED(pane), tsw, FALSE, FALSE);

    // right: page stack
    in->pages = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(in->pages),
                                  GTK_STACK_TRANSITION_TYPE_CROSSFADE);
    gtk_paned_pack2(GTK_PANED(pane), in->pages, TRUE, FALSE);

    GtkTreeIter sess = add_cat(store, nullptr, "Session", "session");
    GtkTreeIter term = add_cat(store, nullptr, "Terminal", "terminal");
    GtkTreeIter winc = add_cat(store, nullptr, "Window", "window");
    GtkTreeIter conn = add_cat(store, nullptr, "Connection", "connection");

    add_page(in, store, &sess, "Session", "session", build_session_page);
    add_page(in, store, &sess, "Logging", "logging", build_logging_page);
    add_page(in, store, &term, "Terminal", "terminal",
             build_terminal_page);
    add_page(in, store, &term, "Keyboard", "keyboard",
             build_keyboard_page);
    add_page(in, store, &term, "Bell", "bell", build_bell_page);
    add_page(in, store, &term, "Features", "features",
             build_features_page);
    add_page(in, store, &winc, "Window", "window", build_window_page);
    add_page(in, store, &winc, "Appearance", "appearance",
             build_appearance_page);
    add_page(in, store, &winc, "Behaviour", "behaviour",
             build_behaviour_page);
    add_page(in, store, &winc, "Translation", "translation",
             build_translation_page);
    add_page(in, store, &winc, "Selection", "selection",
             build_selection_page);
    add_page(in, store, &winc, "Colours", "colours", build_colours_page);
    // PuTTY nests Copy under Selection
    {
        GtkTreeIter seli;
        gtk_tree_model_iter_children(
            GTK_TREE_MODEL(store), &seli, &winc);   // 0 = Window
        // walk to Selection
        GtkTreeIter it;
        gboolean ok = gtk_tree_model_iter_children(
            GTK_TREE_MODEL(store), &it, &winc);
        GtkTreeIter selnode {};
        while (ok) {
            gchar *lbl = nullptr;
            gtk_tree_model_get(GTK_TREE_MODEL(store), &it, 0, &lbl, -1);
            bool is_sel = g_strcmp0(lbl, "Selection") == 0;
            g_free(lbl);
            if (is_sel) { selnode = it; break; }
            ok = gtk_tree_model_iter_next(GTK_TREE_MODEL(store), &it);
        }
        add_page(in, store, &selnode, "Copy", "copy", build_copy_page);
    }
    add_page(in, store, &conn, "Connection", "connection",
             build_connection_page);
    add_page(in, store, &conn, "Data", "data", build_data_page);
    add_page(in, store, &conn, "Proxy", "proxy", build_proxy_page);
    add_page(in, store, &conn, "Telnet", "telnet", build_telnet_page);
    add_page(in, store, &conn, "Rlogin", "rlogin", build_rlogin_page);
    // SSH subtree
    GtkTreeIter sshnode;
    {
        GtkWidget *g = grid_new();
        in->cur_page = "SSH";
        build_ssh_page(in, g);
        in->cur_page.clear();
        gtk_stack_add_named(GTK_STACK(in->pages), scroll_page(g), "ssh");
        sshnode = add_cat(store, &conn, "SSH", "ssh");
    }
    add_page(in, store, &sshnode, "Kex", "kex", build_kex_page);
    add_page(in, store, &sshnode, "Host keys", "hostkeys",
             build_hostkeys_page);
    add_page(in, store, &sshnode, "Cipher", "cipher", build_cipher_page);
    GtkTreeIter authnode;
    {
        GtkWidget *g = grid_new();
        in->cur_page = "Auth";
        build_auth_page(in, g);
        in->cur_page.clear();
        gtk_stack_add_named(GTK_STACK(in->pages), scroll_page(g), "auth");
        authnode = add_cat(store, &sshnode, "Auth", "auth");
    }
    add_page(in, store, &authnode, "Credentials", "credentials",
             build_credentials_page);
    add_page(in, store, &authnode, "GSSAPI", "gssapi",
             build_gssapi_page);
    add_page(in, store, &sshnode, "TTY", "tty", build_tty_page);
    add_page(in, store, &sshnode, "X11", "x11", build_x11_page);
    add_page(in, store, &sshnode, "Tunnels", "tunnels",
             build_tunnels_page);
    add_page(in, store, &sshnode, "Bugs", "bugs", build_bugs_page);
    add_page(in, store, &sshnode, "More bugs", "morebugs",
             build_morebugs_page);
    add_page(in, store, &conn, "Serial", "serial", build_serial_page);
    add_page(in, store, &conn, "SUPDUP", "supdup", build_supdup_page);

    gtk_tree_view_expand_all(GTK_TREE_VIEW(in->category_tree));
    GtkTreeSelection *sel = gtk_tree_view_get_selection(
        GTK_TREE_VIEW(in->category_tree));
    g_signal_connect(sel, "changed", G_CALLBACK(on_tree_select), in);
    GtkTreeIter first;
    if (gtk_tree_model_get_iter_first(GTK_TREE_MODEL(store), &first))
        gtk_tree_selection_select_iter(sel, &first);

    // terminal notebook below the config pane — sessions open in the
    // split pane below the Terminal9 control terminal.
    in->notebook = gtk_notebook_new();
    gtk_notebook_set_scrollable(GTK_NOTEBOOK(in->notebook), TRUE);
    in->main_paned = gtk_paned_new(GTK_ORIENTATION_VERTICAL);
    GtkWidget *ctrl_scroll =
        gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(
        GTK_SCROLLED_WINDOW(ctrl_scroll), GTK_POLICY_AUTOMATIC,
        GTK_POLICY_AUTOMATIC);
    gtk_paned_pack1(GTK_PANED(in->main_paned), ctrl_scroll, FALSE,
                    TRUE);
    // bottom half: config expander above the session notebook
    GtkWidget *bottom = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    g_object_ref(in->config_expander);
    gtk_container_remove(GTK_CONTAINER(root), in->config_expander);
    gtk_box_pack_start(GTK_BOX(bottom), in->config_expander, FALSE,
                       FALSE, 0);
    g_object_unref(in->config_expander);
    gtk_box_pack_start(GTK_BOX(bottom), in->notebook, TRUE, TRUE, 0);
    gtk_paned_pack2(GTK_PANED(in->main_paned), bottom, TRUE, FALSE);
    gtk_box_pack_start(GTK_BOX(root), in->main_paned, TRUE, TRUE, 0);
    // the control terminal gets the top ~40% once the window is sized
    g_signal_connect(
        in->main_paned, "size-allocate",
        G_CALLBACK(+[](GtkWidget *paned, GdkRectangle *alloc,
                       gpointer data) {
            if (g_object_get_data(G_OBJECT(paned), "split-set"))
                return;
            /* the Terminal9 control pane gets ~10 lines of terminal */
            PluginInstance *in =
                static_cast<PluginInstance *>(data);
            int pos = 200;
            if (in->control_vte) {
                glong ch = vte_terminal_get_char_height(
                    VTE_TERMINAL(in->control_vte));
                if (ch > 0) pos = (int)(10 * ch) + 26;
            }
            if (pos > alloc->height / 2)
                pos = alloc->height / 3;
            if (pos < 1) pos = 1;
            g_object_set_data(G_OBJECT(paned), "split-set",
                              GINT_TO_POINTER(1));
            gtk_paned_set_position(GTK_PANED(paned), pos);
        }),
        in);

    gtk_widget_add_events(in->window, GDK_KEY_PRESS_MASK);
    g_signal_connect(in->window, "key-press-event",
                     G_CALLBACK(on_window_key_press), in);

    refresh_saved_sessions(in);
    in->quiet = false;
    return root;
}


// ------------------------------------------------------------ host glue

static GtkWidget *add_item(PluginInstance *in, GtkWidget *menu,
                           const char *label, GCallback cb,
                           const char *accel = nullptr)
{
    GtkWidget *item = gtk_menu_item_new_with_mnemonic(label);
    g_signal_connect(item, "activate", cb, in);
    if (accel && in->host->add_accelerator)
        in->host->add_accelerator(in->window, item, accel);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    gtk_widget_show(item);
    return item;
}

static GtkWidget *create_window_widget(
    const Terminal9NativeHostV1 *host, GtkWidget *window,
    const gchar *initial_target, gboolean private_mode,
    gpointer *instance_data, GError **error)
{
    if (!host || host->abi_version != TERMINAL9_NATIVE_PLUGIN_ABI_VERSION) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                    "unsupported host ABI");
        return nullptr;
    }
    t9_setup_window_controls(window, NULL, NULL, NULL);
    PluginInstance *in = new PluginInstance();
    in->host = host;
    in->window = window;
    gtk_window_set_default_size(GTK_WINDOW(window), 1200, 850);
    gtk_window_maximize(GTK_WINDOW(window));
    in->private_mode = private_mode;
    in->widgets =
        g_hash_table_new_full(g_str_hash, g_str_equal, g_free, nullptr);
    if (host->get_plugin_data_dir)
        in->data_dir = host->get_plugin_data_dir("ssh-terminal");
    if (host->set_window_title)
        host->set_window_title(window, "terminal9-SSH");

    if (host->add_menu) {
        GtkWidget *menu = host->add_menu(window, "ssh", "SSH");
        if (menu) {
            add_item(in, menu, "New _Session", G_CALLBACK(menu_new_session),
                     "<Ctrl><Shift>N");
            add_item(in, menu, "_Restart Session",
                     G_CALLBACK(menu_restart_session));
            add_item(in, menu, "Change _Settings",
                     G_CALLBACK(menu_change_settings),
                     "<Ctrl><Shift>E");
            gtk_menu_shell_append(GTK_MENU_SHELL(menu),
                                  gtk_separator_menu_item_new());
            add_item(in, menu, "Close _Session",
                     G_CALLBACK(menu_close_session), "<Ctrl><Shift>D");
            gtk_menu_shell_append(GTK_MENU_SHELL(menu),
                                  gtk_separator_menu_item_new());
            add_item(in, menu, "_Copy", G_CALLBACK(menu_copy),
                     "<Ctrl><Shift>C");
            add_item(in, menu, "_Copy All", G_CALLBACK(menu_copy_all));
            add_item(in, menu, "_Paste", G_CALLBACK(menu_paste),
                     "<Ctrl><Shift>V");
            add_item(in, menu, "Cl_ear Scrollback",
                     G_CALLBACK(menu_clear_scrollback));
            add_item(in, menu, "Reset _Terminal",
                     G_CALLBACK(menu_reset_terminal));
            gtk_menu_shell_append(GTK_MENU_SHELL(menu),
                                  gtk_separator_menu_item_new());
            add_item(in, menu, "Event _Log", G_CALLBACK(menu_event_log));
            add_item(in, menu, "_About", G_CALLBACK(menu_about));
            add_item(in, menu, "_Quit", G_CALLBACK(menu_quit),
                     "<Ctrl><Shift>Q");
            gtk_widget_show_all(menu);
        }
    }

    // capture the originating pane's socket before any child env changes
    const char *us = g_getenv("TERMINAL9_PANE_SOCKET");
    if (us) in->upstream_sock = us;

    // `ssh` command socket: the pane's bash function talks here
    const char *rundir = g_get_user_runtime_dir();
    if (!rundir) rundir = g_get_tmp_dir();
    in->cmd_sock_path =
        g_strdup_printf("%s/ssh-terminal-%ld.sock", rundir,
                        static_cast<long>(getpid()));
    in->cmd_listener = g_socket_service_new();
    GSocketAddress *caddr = G_SOCKET_ADDRESS(
        g_unix_socket_address_new(in->cmd_sock_path.c_str()));
    GError *sock_err = nullptr;
    if (!g_socket_listener_add_address(
            G_SOCKET_LISTENER(in->cmd_listener), caddr,
            G_SOCKET_TYPE_STREAM,
            G_SOCKET_PROTOCOL_DEFAULT, nullptr, nullptr, &sock_err)) {
        g_printerr("ssh-terminal: command socket failed: %s\n",
                   sock_err ? sock_err->message : "?");
        if (sock_err) g_error_free(sock_err);
        g_object_unref(in->cmd_listener);
        in->cmd_listener = nullptr;
        in->cmd_sock_path.clear();
    } else {
        g_signal_connect(in->cmd_listener, "incoming",
                         G_CALLBACK(cmd_incoming), in);
    }
    g_object_unref(caddr);

    GtkWidget *root = build_plugin_window(in);
    gtk_widget_show_all(root);
    *instance_data = in;

    // the Terminal9 control terminal fills the top pane
    GtkWidget *ctrl_scroll =
        gtk_paned_get_child1(GTK_PANED(in->main_paned));
    if (ctrl_scroll)
        spawn_control_terminal(in, ctrl_scroll);

    if (initial_target && *initial_target) {
        if (in->waiting_for_pane)
            in->pending_target = initial_target;
        else
            open_initial_target(in, initial_target);
    }
    return root;
}

static void destroy_window_widget(GtkWidget *widget,
                                  gpointer instance_data)
{
    PluginInstance *in = static_cast<PluginInstance *>(instance_data);
    if (!in) return;
    // silence change signals + cancel debounced announces during teardown
    in->quiet = true;
    if (in->control_vte)
        g_signal_handlers_disconnect_by_data(in->control_vte, in);
    g_hash_table_foreach(
        in->widgets,
        [](gpointer, gpointer val, gpointer) {
            gpointer p = g_object_get_data(G_OBJECT(val), "ann-pending");
            if (p) {
                auto *ap = static_cast<AnnPending *>(p);
                if (ap->id) { g_source_remove(ap->id); ap->id = 0; }
                ap->in = nullptr;
            }
        },
        nullptr);
    cleanup_term_sockets(in);
    if (in->pane_title_source) {
        g_source_remove(in->pane_title_source);
        in->pane_title_source = 0;
    }
    for (auto *s : in->sessions) {
        SessionCtx *ctx = static_cast<SessionCtx *>(
            g_object_get_data(G_OBJECT(s->vte), "ctx"));
        if (ctx && ctx->bell_source) {
            g_source_remove(ctx->bell_source);
            ctx->bell_source = 0;
        }
        delete ctx;
        if (s->pid > 0) {
            kill(static_cast<pid_t>(s->pid), SIGHUP);
            g_spawn_close_pid(s->pid);
        }
        delete s;
    }
    in->sessions.clear();
    g_hash_table_destroy(in->widgets);
    g_free(in->data_dir);
    delete in;
    (void)widget;
}

static const Terminal9NativePluginV1 plugin_v1 = {
    TERMINAL9_NATIVE_PLUGIN_ABI_VERSION,
    sizeof(Terminal9NativePluginV1),
    "ssh-terminal",
    "terminal9-SSH",
    &create_window_widget,
    &destroy_window_widget,
};

extern "C" const Terminal9NativePluginV1 *
terminal9_native_plugin_init_v1(const Terminal9NativeHostV1 *host)
{
    if (!host || host->abi_version != TERMINAL9_NATIVE_PLUGIN_ABI_VERSION)
        return nullptr;
    return &plugin_v1;
}

// -------------------------------------------------- standalone host impl

#ifdef SSH_TERMINAL_STANDALONE

static GtkWidget *sa_window = nullptr;
static GtkWidget *sa_menubar = nullptr;
static GtkAccelGroup *sa_accels = nullptr;

static void standalone_on_title(GtkWidget *window, const gchar *title)
{
    gtk_window_set_title(GTK_WINDOW(window), title ? title : "terminal9-SSH");
}

static void standalone_on_close(GtkWidget *window)
{
    standalone_app_quit = 1;
    gtk_widget_destroy(window);
    gtk_main_quit();
}

static GtkWidget *standalone_on_add_menu(GtkWidget *window,
                                         const gchar *id,
                                         const gchar *label)
{
    (void)id;
    GtkWidget *mi = gtk_menu_item_new_with_mnemonic(label);
    GtkWidget *menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(mi), menu);
    gtk_menu_shell_append(GTK_MENU_SHELL(sa_menubar), mi);
    gtk_widget_show_all(mi);
    (void)window;
    return menu;
}

static void standalone_on_add_accel(GtkWidget *window,
                                    GtkWidget *menu_item,
                                    const gchar *accelerator)
{
    guint key; GdkModifierType mods;
    gtk_accelerator_parse(accelerator, &key, &mods);
    gtk_widget_add_accelerator(menu_item, "activate", sa_accels, key, mods,
                               GTK_ACCEL_VISIBLE);
    (void)window;
}

static gchar *standalone_on_data_dir(const gchar *plugin_id)
{
    gchar *dir = g_build_filename(g_get_user_config_dir(), "terminal9",
                                  "plugin-data", plugin_id, nullptr);
    g_mkdir_with_parents(dir, 0700);
    return dir;
}

static void standalone_on_message(GtkWidget *parent, const gchar *title,
                                  const gchar *message)
{
    GtkWidget *d = gtk_message_dialog_new(
        parent ? GTK_WINDOW(parent) : nullptr, GTK_DIALOG_MODAL,
        GTK_MESSAGE_INFO, GTK_BUTTONS_OK, "%s", title);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s",
                                             message);
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
}

static const Terminal9NativeHostV1 standalone_host_v1 = {
    TERMINAL9_NATIVE_PLUGIN_ABI_VERSION,
    sizeof(Terminal9NativeHostV1),
    &standalone_on_title,
    &standalone_on_close,
    &standalone_on_add_menu,
    &standalone_on_add_accel,
    &standalone_on_data_dir,
    &standalone_on_message,
};

int main(int argc, char **argv)
{
    gtk_init(&argc, &argv);
    /* Self-owned: this window roots its own spawned-window chain; an
       ancestor window's close-child-windows must not reach it or the
       windows its pane spawns. */
    {
        char self_id[32];
        snprintf(self_id, sizeof self_id, "%ld", (long)getpid());
        g_setenv("TERM9_OWNER", self_id, TRUE);
    }
    const char *target = nullptr;
    gboolean priv = FALSE;
    for (int i = 1; i < argc; i++) {
        if (g_strcmp0(argv[i], "private") == 0)
            priv = TRUE;
        else if (g_strcmp0(argv[i], "--version") == 0) {
            g_print("ssh-terminal-app 1.8\n");
            return 0;
        } else
            target = argv[i];
    }
    sa_window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(sa_window), "terminal9-SSH");
    /* size comes from create_window_widget (workarea-fitting) */
    sa_menubar = gtk_menu_bar_new();
    sa_accels = gtk_accel_group_new();
    gtk_window_add_accel_group(GTK_WINDOW(sa_window), sa_accels);
    g_signal_connect(sa_window, "destroy", G_CALLBACK(gtk_main_quit),
                     nullptr);
    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_pack_start(GTK_BOX(vbox), sa_menubar, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(sa_window), vbox);
    gpointer inst = nullptr;
    GError *err = nullptr;
    GtkWidget *w = create_window_widget(&standalone_host_v1, sa_window,
                                        target, priv, &inst, &err);
    if (!w) {
        g_printerr("%s\n", err ? err->message : "init failed");
        return 1;
    }
    gtk_box_pack_start(GTK_BOX(vbox), w, TRUE, TRUE, 0);
    gtk_widget_show_all(sa_window);
    gtk_main();
    destroy_window_widget(w, inst);
    return 0;
}
#endif
