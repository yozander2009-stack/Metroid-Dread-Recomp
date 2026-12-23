// Save restore and the system language (fe_sys.cpp on Windows, fe_sys_linux.cpp on Linux), next to fe.h's declarations.
#pragma once
#include <string>
#include <vector>

namespace fe {

struct SaveBackup { std::string path, name; long long bytes = 0; };
std::vector<SaveBackup> backups_list();   // the player's zips and the game's automatic auto-* folders (save_guard.inc), newest first
// replaces the saves with a backup, all or nothing: checks it first, backs up the current saves; refuses while the game runs
bool restore_backup(const std::string& path, std::string* err);
void restore_recover();                  // at the start: a restore the PC stopped between its two renames, the old saves go back
struct SaveSlot { int file, seconds; std::string area; };   // file 1-3; area: the game's scenario name (s010_cave)
struct SaveInfo { bool ok = false; std::vector<SaveSlot> slots; int seeds = 0; };
SaveInfo backup_info(const SaveBackup& b);   // what is in it; ok: it can be read whole
std::string backup_error();              // the last automatic backup failed: why (save_guard.inc), else ""
std::string system_locale();   // the system's language as "fr-FR" or "zh-Hant-TW"; empty when unknown

}
