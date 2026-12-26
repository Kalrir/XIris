// XIris: the game's own making of smaller texture copies (mipmaps), taken over by mip_blocks.
#pragma once

namespace xi12::game_mips
{
	// Once the game's file is loaded; again after it was loaded anew. native.fast_mips = 0 in xiris.ini leaves the game's own.
	void start();
}
