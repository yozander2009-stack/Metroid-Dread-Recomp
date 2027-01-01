/* achievements.c for the menus (fe.cpp, ov.cpp) */
#ifndef SWR_ACHIEVEMENTS_H
#define SWR_ACHIEVEMENTS_H
#ifdef __cplusplus
extern "C" {
#endif
typedef struct { const char *id, *title, *desc, *arg; int cat, points, hidden, early; long long when; float cur, goal; } AchView;   /* when: 0 = not earned */
void ach_load(void); int ach_count(void); int ach_get(int i, AchView* v);
int ach_block(void);          /* why nothing is earned now: 0 no reason, 1 cheats, 2 damage taken, 3 practice, 4 New Game+, 5 Randovania */
int ach_toast_waiting(void); int ach_toast_take(int* idx, int* n);   /* a pop-up: idx an achievement, -1: n found in the loaded save, -2: n taken back */
extern int g_opt_ach, g_opt_ach_popups;
#ifdef __cplusplus
}
#endif
#endif
