// XIris: the smaller copies (mipmaps) of the game's block-compressed textures, made fast (mip_blocks.cpp).
#pragma once

#include <cstddef>
#include <cstdint>

namespace xi12::mip_blocks
{
	// One 4x4 block of colours (red, green, blue, alpha; 0 to 1) to a DXT1 (8 bytes) or DXT3 (16 bytes) block, as the
	// D3DX library inside the game's own file does it: the same steps, the same dithering.
	void encode_dxt1(uint8_t *block, const float (&colour)[16][4], bool cut_out = true);
	void encode_dxt3(uint8_t *block, const float (&colour)[16][4]);

	// A DXT1 or DXT3 picture of w x h (both multiples of 8) halved into dst: each pixel the plain average of four.
	// Large ones are shared out among the system's worker threads; it returns when all of it is done.
	void halve(uint8_t *dst, size_t dst_pitch, const uint8_t *src, size_t src_pitch, unsigned w, unsigned h, bool dxt1);
}
