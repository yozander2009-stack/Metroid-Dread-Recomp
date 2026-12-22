// Save restore and the system language (fe_sys.cpp on Windows, fe_sys_linux.cpp on Linux), next to fe.h's declarations.
#pragma once
#include <string>
#include <vector>

namespace fe {

struct SaveBackup { std::string path, name; long long bytes = 0; };
std::vector<SaveBackup> backups_list();   // the player's zips and the game's automatic auto-* folders (save_guard.inc), newest first
// replaces the saves with a backup, all or nothing: checks it first, backs up the current saves; refuses while the game runs
bool restore_backup(const std::string& path, std::string* err);
std::string system_locale();   // the system's language as "fr-FR" or "zh-Hant-TW"; empty when unknown

}
