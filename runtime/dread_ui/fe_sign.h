// Updates: is the release's file list (update.txt, update-linux.txt) really from this project? The list names every file
// with its SHA-256, so one signature over the list covers the whole release. <list>.sig holds an Ed25519 signature over the
// list's exact bytes: 128 hex digits per line, one line per key it was signed with; one good line is enough.
// Made by dread/sign_update.py; what the owner does is in docs/UPDATER.md (Signed updates).
#pragma once
#include <string>
#include "../ed25519/ed25519_verify.h"

namespace fe {

// Public keys, 64 hex digits each (dread/sign_update.py keygen prints the line; it and make_release.py read it from here).
// Both empty: updates aren't signed and nothing is checked. Two, so that a key can be replaced: see docs/UPDATER.md
static const char UPDATE_KEYS[2][65] = {"", ""};

static bool update_keys_set(const char (*keys)[65] = UPDATE_KEYS) { return keys[0][0] || keys[1][0]; }
static bool sign_hex(const std::string& s, unsigned char* out, size_t n) {
    if (s.size() != 2 * n) return false;
    for (size_t i = 0; i < 2 * n; i++) {
        char c = s[i]; int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (v < 0) return false;
        out[i / 2] = (unsigned char)(i & 1 ? out[i / 2] | v : v << 4);
    }
    return true;
}
// a key that isn't 64 hex digits checks nothing: such a build refuses every update instead of taking any
static bool update_signature_ok(const std::string& list, const std::string& sig, const char (*keys)[65] = UPDATE_KEYS) {
    size_t p = 0; int tried = 0;
    while (p < sig.size() && tried < 8) {
        size_t e = sig.find('\n', p); if (e == std::string::npos) e = sig.size();
        std::string l = sig.substr(p, e - p); p = e + 1;
        while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
        if (l.empty() || l[0] == '#') continue;
        unsigned char s[64], k[32]; tried++;
        if (!sign_hex(l, s, 64)) continue;
        for (int i = 0; i < 2; i++) if (sign_hex(keys[i], k, 32) && ed25519_verify(s, list.data(), list.size(), k)) return true;
    }
    return false;
}

} // namespace fe
