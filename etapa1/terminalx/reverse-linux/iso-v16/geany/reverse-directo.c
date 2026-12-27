// Complemento de Geany para Reverse D Linux: cada renglon se pinta directo en la ventana.
// Geany lo pintaba en un lienzo aparte y luego lo copiaba, para que no parpadeara; GTK3 ya guarda la ventana completa
// antes de ensenarla, asi que esa copia solo le costaba ordenes a la CPU: dos cambios de lienzo y una copia por renglon.
#include <geanyplugin.h>
static void quita(GeanyDocument* d) { if (DOC_VALID(d)) scintilla_send_message(d->editor->sci, SCI_SETBUFFEREDDRAW, 0, 0); }
static void al_abrir(GObject* o, GeanyDocument* d, gpointer x) { (void)o; (void)x; quita(d); }
static PluginCallback avisos[] = {{"document-new", G_CALLBACK(al_abrir), TRUE, NULL}, {"document-open", G_CALLBACK(al_abrir), TRUE, NULL}, {"document-activate", G_CALLBACK(al_abrir), TRUE, NULL}, {NULL, NULL, FALSE, NULL}};
static gboolean entra(GeanyPlugin* p, gpointer x) { (void)x; GeanyData* geany_data = p->geany_data; guint i; foreach_document(i) quita(documents[i]); return TRUE; }
static void sale(GeanyPlugin* p, gpointer x) { (void)p; (void)x; }
G_MODULE_EXPORT void geany_load_module(GeanyPlugin* p) {
  p->info->name = "Reverse: pintar directo"; p->info->description = "Cada renglon va directo a la grafica, sin lienzo aparte"; p->info->version = "1.0"; p->info->author = "Reverse D Linux";
  p->funcs->init = entra; p->funcs->cleanup = sale; p->funcs->callbacks = avisos; GEANY_PLUGIN_REGISTER(p, 225);
}
