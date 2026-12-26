// XIris: the game's own making of smaller texture copies (game_mips.hpp).
// (local zonecull) The game calls D3DXLoadSurfaceFromSurface, built into FFXiMain.dll, once for every level below the first,
// with the box filter. Halving a DXT1 or DXT3 level goes to mip_blocks::halve; every other call goes on to D3DX.

#include "game_mips.hpp"
#include "game.hpp"
#include "mip_blocks.hpp"
#include "d3d8to9.hpp"

namespace xi12
{
	int cfg_int(const char *key, int def);
	void log(const char *fmt, ...);
}

namespace xi12::game_mips
{
	// (HRESULT: destination, its palette and part, source, its palette and part, filter, colour key)
	using Load = HRESULT(WINAPI *)(IDirect3DSurface8 *, const PALETTEENTRY *, const RECT *, IDirect3DSurface8 *,
		const PALETTEENTRY *, const RECT *, DWORD, D3DCOLOR);
	constexpr DWORD kBox = 5;   // D3DX_FILTER_BOX, no flags

	static game::Detour g_load;

	static bool halve(IDirect3DSurface8 *dst, IDirect3DSurface8 *src)
	{
		D3DSURFACE_DESC8 d, s;
		if (FAILED(dst->GetDesc(&d)) || FAILED(src->GetDesc(&s)) || d.Format != s.Format ||
			(s.Format != D3DFMT_DXT1 && s.Format != D3DFMT_DXT3) || (s.Width | s.Height) & 7 || !s.Width || !s.Height ||
			d.Width * 2 != s.Width || d.Height * 2 != s.Height)
			return false;
		D3DLOCKED_RECT from, to;
		if (FAILED(src->LockRect(&from, nullptr, D3DLOCK_READONLY)))
			return false;
		const bool ok = SUCCEEDED(dst->LockRect(&to, nullptr, 0));
		if (ok)
		{
			mip_blocks::halve(static_cast<uint8_t *>(to.pBits), size_t(to.Pitch), static_cast<const uint8_t *>(from.pBits),
				size_t(from.Pitch), s.Width, s.Height, s.Format == D3DFMT_DXT1);
			dst->UnlockRect();
		}
		src->UnlockRect();
		return ok;
	}

	static HRESULT WINAPI load(IDirect3DSurface8 *dst, const PALETTEENTRY *dst_palette, const RECT *dst_part,
		IDirect3DSurface8 *src, const PALETTEENTRY *src_palette, const RECT *src_part, DWORD filter, D3DCOLOR key)
	{
		if (filter == kBox && !key && dst && src && dst != src && !dst_palette && !src_palette && !dst_part && !src_part &&
			halve(dst, src))
			return D3D_OK;
		return reinterpret_cast<Load>(g_load.trampoline)(dst, dst_palette, dst_part, src, src_palette, src_part, filter, key);
	}

	void start()
	{
		const HMODULE module = GetModuleHandleW(L"FFXiMain.dll");
		uintptr_t text = 0;
		size_t size = 0;
		if (!module || !game::text_section(module, text, size))
			return;
		if (g_load.installed && g_load.target >= text && g_load.target < text + size && game::is_jump_to(g_load.target, g_load.hook))
			return;
		g_load = {};
		if (!cfg_int("native.fast_mips", 1))
		{
			log("fast mips: off in xiris.ini (native.fast_mips = 0): the game's own");
			return;
		}
		const uintptr_t at = game::find_unique(text, size,
			"55 8D 6C 24 A8 81 EC 9C 00 00 00 56 8D 4D 28 E8 ?? ?? ?? ?? 83 7D 60 00 75 0A BE 6C 08 76 88 E9 ?? ?? ?? ?? "
			"53 8B 5D 6C 85 DB 57 75 0A BE 6C 08 76 88 E9 ?? ?? ?? ?? 8B 45 78 25 FF FF 00 00 83 F8 05");
		if (!at)
			log("fast mips: the game's routine was not found in this game build: the game's own");
		else if (game::install(g_load, at, reinterpret_cast<void *>(&load), 11))
			log("fast mips: the game's smaller texture copies are made here (FFXiMain+0x%x)", unsigned(at - reinterpret_cast<uintptr_t>(module)));
		else
			log("fast mips: could not be installed: the game's own");
	}
}
