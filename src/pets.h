#pragma once

#include <windows.h>

#include <string>
#include <vector>

// Animated Pokémon sprites (embedded GIFs) used as session pets: animated while the session works,
// a still grey frame while it waits.
namespace Pets {
enum class Theme { Pokemon, Neon, CozyWitch, Michona, Margery };
void SetTheme(Theme theme);
Theme GetTheme();
inline constexpr unsigned NeonCastSize = 3;
enum class DanceStyle { Club, Funk, HipHop };
void SetDanceStyle(DanceStyle style);
DanceStyle GetDanceStyle();
unsigned DanceFrameMs();
bool IdleExpressionActive(ULONGLONG idleMs, unsigned tailMs = 0);
// The 151 first-generation names, in Pokédex order; sessions are named after them.
std::vector<std::wstring> Names();
// Cry of the session's pokémon (embedded mp3, played by the system decoder only while it sounds).
// `times` repeats it; the window gets MM_MCINOTIFY, which must call CryDone.
void PlayCry(HWND notify, const std::wstring& name, int times, int volume);
void CryDone(bool finished);
void StopCry();
// Extracts all cries into the app folder in a background thread (safe to call on every start).
void Install();
void Start();
void Stop();
// Draws the pet of a session name inside the square (x, y, size). Returns false when there is none.
// Draws the small agent logo (embedded PNG) in the square (x, y, size).
void DrawLogo(HDC dc, bool codex, int x, int y, int size);
// alert: not working but unseen news, so the still frame keeps its colours.
bool Draw(HDC dc, const std::wstring& name, int x, int y, int size, bool working, ULONGLONG now,
          bool alert = false, unsigned castVariant = 0, ULONGLONG idleMs = 0);
}
