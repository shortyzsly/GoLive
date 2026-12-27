/* SPDX-License-Identifier: GPL-3.0-or-later
 * A pretend PS5 interface: just enough of its Mono runtime and widgets for the
 * real renderer. Writes what is on the screen to $FAKE_DIR/screen.json.
 * FAKE is a list of words: noremove (widgets can only be hidden), noinplace, inplacethrows, decodethrows, nomic, micfails, muted. */
#include "../shellui/renderer.hpp"
#include "../wire.h"
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <vector>

static bool is(const char *word) { const char *f = getenv("FAKE"); return f && strstr(f, word); }
static std::string dir() { return getenv("FAKE_DIR"); }
static double now() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

struct MonoObject;
struct MonoClass { std::string name; };
struct MonoType { int kind; const char *name; };
struct MonoMethodSignature { std::vector<MonoType> params; };
struct MonoMethod { MonoClass *cls; std::string name; MonoMethodSignature sig; void *thunk; };
struct MonoProperty { MonoMethod *get, *set; };
struct MonoObject {
  MonoClass *cls = nullptr;
  std::map<std::string, float> numbers;
  std::string id, uri;
  MonoObject *image = nullptr, *texture = nullptr;
  std::vector<MonoObject *> children;
  std::vector<uint8_t> bytes; /* an array, or a texture's contents */
  bool disposed = false, hidden = false;
  float boxed = 0;
};
struct MonoString : MonoObject {};
struct MonoArray : MonoObject {};
struct MonoDomain {}; struct MonoThread {}; struct MonoAssembly {}; struct MonoImage {};

static MonoClass widget{"Widget"}, box{"ImageBox"}, scene{"Scene"}, layers{"LayerManager"}, texture{"Texture2D"}, asset{"ImageAsset"}, byte_class{"Byte"}, string_class{"String"};
static MonoObject *root, *game;
static int alive_textures, most_textures, exceptions;
static MonoObject thrown;
static std::map<uint32_t, MonoObject *> handles;
static pthread_t ui;
static void on_ui() { assert(pthread_equal(ui, pthread_self())); }

#define NUMBER(P) static void set_##P(MonoObject *o, float v) { on_ui(); o->numbers[#P] = v; }
NUMBER(X) NUMBER(Y) NUMBER(Width) NUMBER(Height)
static void set_scale(MonoObject *o, int v) { on_ui(); o->numbers["ImageScaleType"] = (float)v; }
static void set_visible(MonoObject *o, bool v) { on_ui(); o->hidden = !v; }
static void set_name(MonoObject *o, MonoString *s) { on_ui(); o->id = s->id; }

#define T_BOOL {0x02, "Boolean"}
#define T_INT {0x08, "Int32"}
#define T_ENUM {0x11, "PixelFormat"}
#define T_ARRAY {0x1d, "Byte[]"}
static std::vector<MonoMethod *> &methods() {
  static std::vector<MonoMethod *> all = {
    new MonoMethod{&widget, "AppendChild", {{{0x12, "Widget"}}}, nullptr}, new MonoMethod{&widget, "RemoveFromParent", {{}}, nullptr},
    new MonoMethod{&box, "LoadAsync", {{{0x0e, "String"}}}, nullptr}, new MonoMethod{&layers, "FindContainerSceneByPath", {{{0x0e, "String"}}}, nullptr},
    new MonoMethod{&texture, ".ctor", {{{0x0e, "String"}, T_BOOL}}, nullptr}, new MonoMethod{&texture, ".ctor", {{T_ARRAY, T_BOOL}}, nullptr},
    new MonoMethod{&texture, ".ctor", {{T_INT, T_INT, T_BOOL, T_ENUM}}, nullptr}, new MonoMethod{&texture, "Dispose", {{}}, nullptr},
    new MonoMethod{&texture, "SetPixels", {{T_INT, {0x12, "System.Array"}}}, nullptr}, new MonoMethod{&asset, ".ctor", {{{0x0e, "String"}}}, nullptr},
    new MonoMethod{&asset, ".ctor", {{{0x12, "Sce.PlayStation.Core.Graphics.Texture"}}}, nullptr}, new MonoMethod{&asset, "Dispose", {{}}, nullptr}};
  return all;
}

extern "C" {
MonoDomain *mono_get_root_domain() { static MonoDomain d; return &d; }
MonoDomain *mono_domain_get() { return mono_get_root_domain(); }
MonoThread *mono_thread_attach(MonoDomain *) { static MonoThread t; return &t; }
MonoAssembly *mono_domain_assembly_open(MonoDomain *, const char *) { static MonoAssembly a; return &a; }
MonoImage *mono_assembly_get_image(MonoAssembly *) { static MonoImage i; return &i; }
MonoClass *mono_class_from_name(MonoImage *, const char *, const char *name) {
  for (MonoClass *c : {&widget, &box, &scene, &layers, &texture, &asset}) if (c->name == name) return c;
  return nullptr;
}
MonoMethod *mono_class_get_method_from_name(MonoClass *c, const char *name, int n) {
  for (auto m : methods()) if ((m->cls == c || (m->cls == &widget && c == &box)) && m->name == name && (int)m->sig.params.size() == n) return m;
  return nullptr;
}
MonoMethod *mono_class_get_methods(MonoClass *c, void **at) {
  for (auto i = (size_t)*at; i < methods().size(); i++) {
    auto m = methods()[i];
    if (m->cls != c || (is("noinplace") && m->name == "SetPixels")) continue;
    *at = (void *)(i + 1);
    return m;
  }
  return nullptr;
}
const char *mono_method_get_name(MonoMethod *m) { return m->name.c_str(); }
MonoMethodSignature *mono_method_signature(MonoMethod *m) { return &m->sig; }
unsigned mono_signature_get_param_count(MonoMethodSignature *s) { return (unsigned)s->params.size(); }
MonoType *mono_signature_get_params(MonoMethodSignature *s, void **at) { auto i = (size_t)*at; if (i >= s->params.size()) return nullptr; *at = (void *)(i + 1); return &s->params[i]; }
int mono_type_get_type(MonoType *t) { return t->kind; }
char *mono_type_get_name(MonoType *t) { return strdup(t->name); }
void mono_free(void *p) { free(p); }
MonoProperty *mono_class_get_property_from_name(MonoClass *c, const char *name) {
  static std::map<std::string, MonoProperty> made;
  struct { const char *name; void *set; } known[] = {{"X", (void *)set_X}, {"Y", (void *)set_Y}, {"Width", (void *)set_Width}, {"Height", (void *)set_Height},
                                                    {"Name", (void *)set_name}, {"ImageScaleType", (void *)set_scale}, {"Visible", (void *)set_visible}, {"Image", nullptr}, {"RootWidget", nullptr}};
  for (auto &k : known) if (!strcmp(k.name, name)) {
    auto &p = made[c->name + "." + name];
    if (!p.get) p = {new MonoMethod{c, std::string("get_") + name, {}, nullptr}, new MonoMethod{c, std::string("set_") + name, {}, k.set}};
    return &p;
  }
  return nullptr;
}
MonoMethod *mono_property_get_get_method(MonoProperty *p) { return p->get; }
MonoMethod *mono_property_get_set_method(MonoProperty *p) { return p->set; }
void *mono_compile_method(MonoMethod *m) { return m->thunk; }
MonoString *mono_string_new(MonoDomain *, const char *s) { auto o = new MonoString; o->cls = &string_class; o->id = s; return o; }
MonoObject *mono_object_new(MonoDomain *, MonoClass *c) { auto o = new MonoObject; o->cls = c; return o; }
void mono_runtime_object_init(MonoObject *) {}
void *mono_object_unbox(MonoObject *o) { return &o->boxed; }
MonoClass *mono_get_byte_class() { return &byte_class; }
MonoArray *mono_array_new(MonoDomain *, MonoClass *c, uintptr_t n) { assert(c == &byte_class); auto a = new MonoArray; a->cls = c; a->bytes.resize(n); return a; }
char *mono_array_addr_with_size(MonoArray *a, int size, uintptr_t i) { return (char *)a->bytes.data() + (size_t)size * i; }
uint32_t mono_gchandle_new(MonoObject *o, int pinned) { static uint32_t next = 1; assert(pinned && o); handles[next] = o; return next++; }
MonoObject *mono_gchandle_get_target(uint32_t h) { auto i = handles.find(h); assert(i != handles.end()); return i->second; }
void mono_gchandle_free(uint32_t h) { assert(handles.erase(h) == 1); }

MonoObject *mono_runtime_invoke(MonoMethod *m, void *self, void **args, MonoObject **exception) {
  auto o = (MonoObject *)self;
  auto fail = [&]() -> MonoObject * { exceptions++; *exception = &thrown; return nullptr; };
  if (m->name == "FindContainerSceneByPath") return access((dir() + "/game").c_str(), F_OK) ? nullptr : game;
  on_ui();
  assert(o);
  if (m->name == "get_RootWidget") return root;
  if (m->name == "get_Width" || m->name == "get_Height") { o->boxed = o->numbers[m->name.substr(4)]; return o; }
  if (m->name == "AppendChild") { o->children.push_back((MonoObject *)args[0]); return nullptr; }
  if (m->name == "RemoveFromParent") {
    if (!is("noremove")) for (auto i = root->children.begin(); i != root->children.end(); ++i) if (*i == o) { root->children.erase(i); return nullptr; }
    return fail();
  }
  if (m->name == "LoadAsync") {
    o->uri = ((MonoString *)args[0])->id;
    assert(o->uri.rfind("file://", 0) == 0 && o->uri.find("file:///data") == std::string::npos);
    assert(!access(o->uri.c_str() + 7, R_OK));
    return nullptr;
  }
  if (m->name == "set_Image") {
    auto a = (MonoObject *)args[0];
    assert(a->cls == &asset && a->texture && !a->disposed && !a->texture->disposed);
    o->image = a;
    return nullptr;
  }
  if (m->cls == &texture && m->name == ".ctor") {
    if (m->sig.params[0].kind == 0x1d) {
      if (is("decodethrows")) return fail();
      o->bytes = ((MonoArray *)args[0])->bytes;
      if (memcmp(o->bytes.data(), "\x89PNG", 4)) return fail();
    } else {
      assert(m->sig.params.size() == 4 && *(int *)args[3] == 1 && !*(uint8_t *)args[2]);
      o->bytes.resize((size_t)*(int *)args[0] * (size_t)*(int *)args[1] * 4);
    }
    if (++alive_textures > most_textures) most_textures = alive_textures;
    return nullptr;
  }
  if (m->name == "SetPixels") {
    auto a = (MonoArray *)args[1];
    if (is("inplacethrows") || a->bytes.size() != o->bytes.size()) return fail();
    /* The picture on the screen must never be written to. */
    for (auto c : root->children) assert(c->hidden || !c->image || c->image->texture != o);
    o->bytes = a->bytes;
    return nullptr;
  }
  if (m->cls == &asset && m->name == ".ctor") { o->texture = (MonoObject *)args[0]; return nullptr; }
  if (m->name == "Dispose") {
    for (auto c : root->children) assert(c->hidden || !c->image || (c->image != o && c->image->texture != o));
    if (o->cls == &texture && !o->disposed) alive_textures--;
    o->disposed = true;
    return nullptr;
  }
  assert(!"unknown method");
  return nullptr;
}

/* The microphone. Without sound played in step it runs at a third of its speed. */
static std::atomic<int> played{0}, mic_open{0};
static int in_open(int user, unsigned type, unsigned index, unsigned grain, unsigned rate, unsigned format) {
  assert(user == 77 && !type && !index && grain == FX_GRAIN && rate == 48000 && !format);
  if (is("micfails")) return (int)0x809b0081;
  mic_open++;
  return 0x30000007;
}
static int in_read(int h, void *to) {
  static double due, phase;
  assert(h == 0x30000007 && mic_open == 1);
  double each = 256 / 48000.0 * (played.exchange(0) ? 1 : 3);
  due = due < now() - 0.1 ? now() + each : due + each;
  if (due > now()) usleep((useconds_t)((due - now()) * 1e6));
  for (int i = 0; i < 256; i++) { ((int16_t *)to)[i] = (int16_t)(8000 * sin(phase)); phase += 2 * M_PI * 440 / 48000; }
  return 256;
}
static int in_close(int) { mic_open--; return 0; }
static int in_silent(int) { return is("nomic") ? 5 : is("muted") ? 4 : 0; }
static int out_open(int user, int type, int index, unsigned grain, unsigned rate, unsigned format) { assert(user == 0xff && !type && !index && grain == 256 && rate == 48000 && format == 1); return 9; }
static int out_write(int h, const void *d) { assert(h == 9); for (int i = 0; i < 512; i++) assert(!((const int16_t *)d)[i]); played = 1; return 0; }
static int out_close(int h) { assert(h == 9); return 0; }
static int get_user(int *u) { *u = 77; return 0; }
extern const uint64_t test_calls[] = {(uint64_t)in_open, (uint64_t)in_read, (uint64_t)in_close, (uint64_t)in_silent, (uint64_t)out_open, (uint64_t)out_write, (uint64_t)out_close, (uint64_t)get_user, 0};
}

const char *test_folder() { return getenv("FAKE_DIR"); }
void common_fps::ps5::shellui::record_stage(const char *) noexcept {}

int main() {
  int rate = atoi(getenv("TICKS")), size = getenv("SCREEN") ? atoi(getenv("SCREEN")) : 1920;
  ui = pthread_self();
  root = new MonoObject; root->cls = &widget; root->numbers = {{"Width", (float)size}, {"Height", size * 9 / 16.0f}};
  game = new MonoObject; game->cls = &scene;
  using namespace common_fps::ps5::shellui;
  assert(initialize_runtime());
  FILE *f = fopen((dir() + "/marker").c_str(), "w"); fprintf(f, "%d", getpid()); fclose(f);
  start_threads();
  double due = now(), saved = 0;
  MonoObject *last = nullptr;
  std::vector<int> held;
  int ticks_shown = 0;
  for (;;) {
    due += 1.0 / rate;
    test_tick();
    MonoObject *picture = nullptr;
    for (auto c : root->children) if (c->id == "id_golive_picture" && !c->hidden) picture = c;
    if (picture && picture->image && last) { if (picture->image != last) { held.push_back(ticks_shown); ticks_shown = 0; } ticks_shown++; }
    last = picture ? picture->image : nullptr;
    if (now() - saved > 0.2) {
      saved = now();
      f = fopen((dir() + "/screen.new").c_str(), "w");
      fprintf(f, "{\"widgets\":[");
      const char *comma = "";
      for (auto c : root->children) {
        if (c->hidden) continue;
        fprintf(f, "%s{\"id\":\"%s\",\"x\":%g,\"y\":%g,\"w\":%g,\"h\":%g,\"uri\":\"%s\",\"scale\":%g}", comma, c->id.c_str(), c->numbers["X"], c->numbers["Y"], c->numbers["Width"],
                c->numbers["Height"], c->uri.c_str(), c->numbers["ImageScaleType"]);
        comma = ",";
      }
      double mean = 0; int most = 0; size_t from = held.size() > 30 ? held.size() - 30 : 0;
      for (size_t i = from; i < held.size(); i++) { mean += held[i]; if (held[i] > most) most = held[i]; }
      fprintf(f, "],\"held\":%g,\"most\":%d,\"textures\":%d,\"exceptions\":%d,\"handles\":%zu,\"mic\":%d}", held.size() > from ? mean / (double)(held.size() - from) : 0, most, most_textures, exceptions, handles.size(), (int)mic_open);
      fclose(f);
      rename((dir() + "/screen.new").c_str(), (dir() + "/screen.json").c_str());
      if (last) { f = fopen((dir() + "/picture.new").c_str(), "w"); fwrite(last->texture->bytes.data(), 1, last->texture->bytes.size(), f); fclose(f); rename((dir() + "/picture.new").c_str(), (dir() + "/picture").c_str()); }
    }
    if (due > now()) usleep((useconds_t)((due - now()) * 1e6)); else due = now();
  }
}
