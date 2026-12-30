/* Builds without the front end (Linux, or SWR_NO_FRONTEND / no runtime/imgui/libimgui.a): the hooks the backend and
   the GL queue call do nothing, so the game starts directly and F1 does nothing. */
int fe_should_show(int argc, char** argv, const char* exedir, const char* exename){ (void)argc; (void)argv; (void)exedir; (void)exename; return 0; }
int fe_run(void* hwnd){ (void)hwnd; return 0; }
int fe_used_flip(void){ return 0; }
int fe_wndproc(void* h, unsigned m, unsigned long long w, long long l, long long* r){ (void)h; (void)m; (void)w; (void)l; (void)r; return 0; }
int ov_wndproc(void* h, unsigned m, unsigned long long w, long long l){ (void)h; (void)m; (void)w; (void)l; return 0; }
int ov_is_open(void){ return 0; }
void ov_input_toggle(void){}
void ov_input_key(int ovk, int down){ (void)ovk; (void)down; }
void ov_input_char(unsigned c){ (void)c; }
void ov_input_mouse(float x, float y){ (void)x; (void)y; }
void ov_input_button(int b, int down){ (void)b; (void)down; }
void ov_input_wheel(float dy){ (void)dy; }
int ov_pad(unsigned long long phys, int lx, int ly){ (void)phys; (void)lx; (void)ly; return 0; }
void ov_pad_rs(int ry){ (void)ry; }
unsigned long long ov_hold_filter(unsigned long long b){ return b; }   /* no hold prompts without the menu */
void ov_gl_frame(void){}
int ov_vk_frame(void* f){ (void)f; return 0; }   /* native Vulkan menu pass (snxvk ui.c): no menu in this build */
/* no menu here: a second Esc within 2 seconds quits (#38) */
void backend_request_quit(void); extern void (*g_backend_status)(const char*); unsigned long long plat_ns(void);
void ov_escape(void){ static unsigned long long last; unsigned long long now=plat_ns(); if(last && now-last<2000000000ull){ backend_request_quit(); return; } last=now; if(g_backend_status) g_backend_status("Press Esc again to quit"); }
void ov_notice(const char* text, float seconds){ (void)text; (void)seconds; }   /* plugin notices: no menu, nothing drawn */
int ov_wants_cursor(void){ return 0; }
/* plugin API 7: no menu, so no images and no menu to open */
int ov_image_create(const unsigned char* rgba, int w, int h){ (void)rgba; (void)w; (void)h; return 0; }
void ov_image_free(int id){ (void)id; }
void ov_menu_open(const char* tab, const char* page){ (void)tab; (void)page; }
