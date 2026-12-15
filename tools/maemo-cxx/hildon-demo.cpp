#include <hildon/hildon.h>
#include <format>
#include <string>
int main(int argc, char **argv) {
    hildon_gtk_init(&argc, &argv);
    GtkWidget *w = hildon_stackable_window_new(); gtk_window_set_title(GTK_WINDOW(w), "GCC 16 on Maemo");
    GtkWidget *box = gtk_vbox_new(FALSE, 8); gtk_container_add(GTK_CONTAINER(w), box);
    auto text = std::format("<span size='x-large'>Hildon from C++{}\nGCC {}.{}, glibc {}.{}</span>", __cplusplus / 100 % 100, __GNUC__, __GNUC_MINOR__, __GLIBC__, __GLIBC_MINOR__);
    GtkWidget *l = gtk_label_new(nullptr); gtk_label_set_markup(GTK_LABEL(l), text.c_str()); gtk_box_pack_start(GTK_BOX(box), l, TRUE, TRUE, 0);
    GtkWidget *b = hildon_button_new_with_text(HILDON_SIZE_FINGER_HEIGHT, HILDON_BUTTON_ARRANGEMENT_VERTICAL, "Native button", "works with touch"); gtk_box_pack_start(GTK_BOX(box), b, FALSE, FALSE, 0);
    g_signal_connect(b, "clicked", G_CALLBACK(+[](GtkWidget *, gpointer p) { hildon_banner_show_information(GTK_WIDGET(p), nullptr, "Hello from a C++ lambda"); }), w);
    g_signal_connect(w, "destroy", G_CALLBACK(gtk_main_quit), nullptr); gtk_widget_show_all(w); gtk_main(); }
