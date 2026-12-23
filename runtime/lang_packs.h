/* Fan translations of the game's text: one row each. Metroid Dread has none of these languages itself, so the game is given
   US English (svc_core.c game_lang) and the translation, a mod folder the player adds on the Play screen (Display > Language),
   replaces the English files while its language is chosen (svc_fs.c lang_pack_apply); its plugin, if it has one, loads only
   then too (plugin/plugin.c). None is shipped: they are edits of the game's own files.
   A new one: a row here, its choice in dread_ui/ui.cpp ("language") and its texts in dread_ui/fe.cpp (LANG_TEXTS).
     lang    the "language" setting: the console's own number, else 100 and up (the console's list still grows)
     folder  the mod folder. A translation with a plugin that has hooks: letters, digits, "_", "-", "." only, at most 48
             (dread/plugin_hooks.py)
     name    as the log names it
     url     its download page or file, opened in the browser, or NULL */
#ifndef SWR_LANG_PACKS_H
#define SWR_LANG_PACKS_H
#include <string.h>
typedef struct { int lang; const char *folder, *name, *url; } LangPack;
static const LangPack LANG_PACKS[]={
  {9,"Portuguese (Brazil) - JumpmanClub Brasil","Portuguese (Brazil), fan translation by JumpmanClub Brasil","https://www.jumpmanclubbrasil.com.br/post/metroid-dread"},   /* GitHub #15 */
  {100,"Arabic-fan-translation","Arabic, fan translation by Hesham","https://github.com/7akeem0/Arabic_Hesham-Downloads/releases/download/localizations-2026-09/Arabic_Hesham_Metroid_Dread_PC.zip"},   /* GitHub #154 */
};
#define LANG_PACK_N ((int)(sizeof LANG_PACKS/sizeof LANG_PACKS[0]))
/* the row of a "language" setting (pt-BR, 17, is Portuguese too); NULL: a language the game has */
static inline const LangPack* lang_pack_of(int lang){
  if(lang==17) lang=9;
  for(int i=0;i<LANG_PACK_N;i++) if(LANG_PACKS[i].lang==lang) return &LANG_PACKS[i];
  return NULL; }
/* the row whose mod folder this is; NULL: an ordinary mod */
static inline const LangPack* lang_pack_named(const char* folder){
  for(int i=0;i<LANG_PACK_N;i++) if(!strcmp(LANG_PACKS[i].folder,folder)) return &LANG_PACKS[i];
  return NULL; }
#endif
