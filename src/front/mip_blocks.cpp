// XIris: the smaller copies of the game's block-compressed textures (mip_blocks.hpp).
//
// The game makes every texture's smaller copies while it loads, with the D3DX library built into FFXiMain.dll: each level is
// taken apart, averaged and compressed again, one number at a time, on the game's own thread. That was 20 to 80 ms a frame
// for the characters that appear 2 to 3 s after a zone change, and most of the 0.3 s before it. This is the same method
// (error-diffused 565 colours, the best line through them, Newton steps, error-diffused picks) four numbers at a time.

#include "mip_blocks.hpp"

#include <windows.h>
#include <atomic>
#include <cfloat>
#include <cstring>
#include <emmintrin.h>

namespace xi12::mip_blocks
{
	namespace
	{
		constexpr float kLumR = 0.29703664779663086f, kLumB = 0.10078278183937073f;             // green counts 1
		constexpr float kInvR = 3.3665881156921387f, kInvB = 9.922329902648926f;

		inline __m128 splat(float f) { return _mm_set1_ps(f); }
		inline float low(__m128 v) { return _mm_cvtss_f32(v); }
		inline float sum4(__m128 v)
		{
			const __m128 a = _mm_add_ps(v, _mm_movehl_ps(v, v));
			return low(_mm_add_ss(a, _mm_shuffle_ps(a, a, 1)));
		}
		inline float sum3(__m128 v) { return sum4(_mm_and_ps(v, _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1)))); }

		// What is left over of pixel i goes to its neighbours in the block.
		inline void spread(__m128 (&error)[17], unsigned i, __m128 left)
		{
			const unsigned x = i & 3;
			if (x != 3)
				error[i + 1] = _mm_add_ps(error[i + 1], _mm_mul_ps(left, splat(7.0f / 16)));
			if (i >= 12)
				return;
			if (x)
				error[i + 3] = _mm_add_ps(error[i + 3], _mm_mul_ps(left, splat(3.0f / 16)));
			error[i + 4] = _mm_add_ps(error[i + 4], _mm_mul_ps(left, splat(5.0f / 16)));
			if (x != 3)
				error[i + 5] = _mm_add_ps(error[i + 5], _mm_mul_ps(left, splat(1.0f / 16)));
		}

		inline uint16_t pack565(__m128 c)
		{
			c = _mm_min_ps(_mm_max_ps(c, _mm_setzero_ps()), splat(1));
			const __m128i q = _mm_cvttps_epi32(_mm_add_ps(_mm_mul_ps(c, _mm_set_ps(0, 31, 63, 31)), splat(0.5f)));
			alignas(16) int v[4];
			_mm_store_si128(reinterpret_cast<__m128i *>(v), q);
			return uint16_t(v[0] << 11 | v[1] << 5 | v[2]);
		}
		inline __m128 unpack565(unsigned c)
		{
			return _mm_mul_ps(_mm_cvtepi32_ps(_mm_set_epi32(0, c & 31, c >> 5 & 63, c >> 11)),
				_mm_set_ps(0, 0.032258063554763794f, 0.01587301678955555f, 0.032258063554763794f));
		}

		// The two ends of the line that the block's colours (red, green and blue apart, four pixels each) lie closest to.
		void ends(__m128 &x, __m128 &y, const __m128 (&p)[16], unsigned steps)
		{
			constexpr float kSmall = 1.0f / 4096;
			x = _mm_set_ps(0, kLumB, 1, kLumR);
			y = _mm_setzero_ps();
			for (const __m128 &c : p)
				x = _mm_min_ps(c, x), y = _mm_max_ps(c, y);
			__m128 dir = _mm_sub_ps(y, x);
			const float length = sum3(_mm_mul_ps(dir, dir));
			if (length < FLT_MIN)
				return;

			__m128 r[4], g[4], b[4];
			for (int i = 0; i < 4; i++)
			{
				__m128 c0 = p[i * 4], c1 = p[i * 4 + 1], c2 = p[i * 4 + 2], c3 = p[i * 4 + 3];
				_MM_TRANSPOSE4_PS(c0, c1, c2, c3);
				r[i] = c0, g[i] = c1, b[i] = c2;
			}
			const auto lane = [](__m128 v, int i) { alignas(16) float f[4]; _mm_store_ps(f, v); return _mm_set1_ps(f[i]); };

			// Which of the box's four diagonals.
			const __m128 mid = _mm_mul_ps(_mm_add_ps(x, y), splat(0.5f)), d = _mm_div_ps(dir, splat(length));
			__m128 along[4] = { _mm_setzero_ps(), _mm_setzero_ps(), _mm_setzero_ps(), _mm_setzero_ps() };
			const __m128 mr = lane(mid, 0), mg = lane(mid, 1), mb = lane(mid, 2), dr = lane(d, 0), dg = lane(d, 1), db = lane(d, 2);
			for (int i = 0; i < 4; i++)
			{
				const __m128 pr = _mm_mul_ps(_mm_sub_ps(r[i], mr), dr), pg = _mm_mul_ps(_mm_sub_ps(g[i], mg), dg),
					pb = _mm_mul_ps(_mm_sub_ps(b[i], mb), db), plus = _mm_add_ps(pr, pg), minus = _mm_sub_ps(pr, pg);
				const __m128 f[4] = { _mm_add_ps(plus, pb), _mm_sub_ps(plus, pb), _mm_add_ps(minus, pb), _mm_sub_ps(minus, pb) };
				for (int k = 0; k < 4; k++)
					along[k] = _mm_add_ps(along[k], _mm_mul_ps(f[k], f[k]));
			}
			int best = 0;
			float most = sum4(along[0]);
			for (int k = 1; k < 4; k++)
				if (const float f = sum4(along[k]); f > most)
					most = f, best = k;
			if (best)
			{
				const __m128 swap = _mm_castsi128_ps(_mm_set_epi32(0, best & 1 ? -1 : 0, best & 2 ? -1 : 0, 0));
				const __m128 nx = _mm_or_ps(_mm_andnot_ps(swap, x), _mm_and_ps(swap, y));
				y = _mm_or_ps(_mm_andnot_ps(swap, y), _mm_and_ps(swap, x));
				x = nx;
			}
			if (length < kSmall)
				return;

			const float last = float(steps - 1);
			const __m128 vlast = splat(last), part = splat(1 / last), one = splat(1), eighth = splat(0.125f);
			for (int round = 0; round < 8; round++)
			{
				dir = _mm_sub_ps(y, x);
				const float len = sum3(_mm_mul_ps(dir, dir));
				if (len < kSmall)
					break;
				dir = _mm_mul_ps(dir, splat(last / len));
				const __m128 xr = lane(x, 0), xg = lane(x, 1), xb = lane(x, 2), yr = lane(y, 0), yg = lane(y, 1), yb = lane(y, 2);
				const __m128 vr = lane(dir, 0), vg = lane(dir, 1), vb = lane(dir, 2);
				__m128 xx = _mm_setzero_ps(), yy = xx, sxr = xx, sxg = xx, sxb = xx, syr = xx, syg = xx, syb = xx;
				for (int i = 0; i < 4; i++)
				{
					__m128 dot = _mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_sub_ps(g[i], xg), vg), _mm_mul_ps(_mm_sub_ps(r[i], xr), vr)),
						_mm_mul_ps(_mm_sub_ps(b[i], xb), vb));
					dot = _mm_min_ps(_mm_max_ps(dot, _mm_setzero_ps()), vlast);
					const __m128 step = _mm_cvtepi32_ps(_mm_cvttps_epi32(_mm_add_ps(dot, splat(0.5f))));
					const __m128 q = _mm_mul_ps(step, part), c = _mm_sub_ps(one, q);
					const __m128 er = _mm_sub_ps(_mm_add_ps(_mm_mul_ps(xr, c), _mm_mul_ps(yr, q)), r[i]);
					const __m128 eg = _mm_sub_ps(_mm_add_ps(_mm_mul_ps(xg, c), _mm_mul_ps(yg, q)), g[i]);
					const __m128 eb = _mm_sub_ps(_mm_add_ps(_mm_mul_ps(xb, c), _mm_mul_ps(yb, q)), b[i]);
					const __m128 fc = _mm_mul_ps(c, eighth), fq = _mm_mul_ps(q, eighth);
					xx = _mm_add_ps(xx, _mm_mul_ps(fc, c));
					yy = _mm_add_ps(yy, _mm_mul_ps(fq, q));
					sxr = _mm_add_ps(sxr, _mm_mul_ps(fc, er)), sxg = _mm_add_ps(sxg, _mm_mul_ps(fc, eg)), sxb = _mm_add_ps(sxb, _mm_mul_ps(fc, eb));
					syr = _mm_add_ps(syr, _mm_mul_ps(fq, er)), syg = _mm_add_ps(syg, _mm_mul_ps(fq, eg)), syb = _mm_add_ps(syb, _mm_mul_ps(fq, eb));
				}
				const float dxx = sum4(xx), dyy = sum4(yy);
				const __m128 dx = _mm_set_ps(0, sum4(sxb), sum4(sxg), sum4(sxr)), dy = _mm_set_ps(0, sum4(syb), sum4(syg), sum4(syr));
				if (dxx > 0)
					x = _mm_add_ps(x, _mm_mul_ps(dx, splat(-1 / dxx)));
				if (dyy > 0)
					y = _mm_add_ps(y, _mm_mul_ps(dy, splat(-1 / dyy)));
				const __m128 most2 = _mm_max_ps(_mm_mul_ps(dx, dx), _mm_mul_ps(dy, dy));
				if (_mm_movemask_ps(_mm_cmplt_ps(most2, splat(1.0f / 65536))) == 15)
					break;
			}
		}

		void colours(uint8_t *out, const __m128 (&in)[16], bool cut_out)
		{
			unsigned steps = 4;
			alignas(16) float a[16][4];
			if (cut_out)
			{
				unsigned clear = 0;
				for (int i = 0; i < 16; i++)
					_mm_store_ps(a[i], in[i]), clear += a[i][3] < 0.5f;
				if (clear == 16)
				{
					memset(out, 0xFF, 8);
					out[0] = out[1] = 0;
					return;
				}
				steps = clear ? 3 : 4;
			}
			const __m128 lum = _mm_set_ps(0, kLumB, 1, kLumR), half = splat(0.5f), many = _mm_set_ps(0, 31, 63, 31),
				each = _mm_set_ps(0, 0.032258063554763794f, 0.01587301678955555f, 0.032258063554763794f),
				rgb = _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1));

			__m128 p[16], error[17];
			memset(error, 0, sizeof error);
			for (unsigned i = 0; i < 16; i++)
			{
				const __m128 c = _mm_add_ps(_mm_and_ps(in[i], rgb), error[i]);
				const __m128 q = _mm_mul_ps(_mm_cvtepi32_ps(_mm_cvttps_epi32(_mm_add_ps(_mm_mul_ps(c, many), half))), each);
				spread(error, i, _mm_and_ps(_mm_sub_ps(c, q), rgb));
				p[i] = _mm_mul_ps(q, lum);
			}
			__m128 x, y;
			ends(x, y, p, steps);
			const __m128 back = _mm_set_ps(0, kInvB, 1, kInvR);
			const uint16_t wx = pack565(_mm_mul_ps(x, back)), wy = pack565(_mm_mul_ps(y, back));
			if (steps == 4 && wx == wy)
			{
				memcpy(out, &wx, 2), memcpy(out + 2, &wy, 2), memset(out + 4, 0, 4);
				return;
			}
			const bool as_is = (steps == 3) == (wx <= wy);
			const uint16_t w0 = as_is ? wx : wy, w1 = as_is ? wy : wx;
			memcpy(out, &w0, 2), memcpy(out + 2, &w1, 2);
			__m128 step[4];
			step[0] = _mm_mul_ps(unpack565(w0), lum), step[1] = _mm_mul_ps(unpack565(w1), lum);
			__m128 dir = _mm_sub_ps(step[1], step[0]);
			step[2] = _mm_add_ps(step[0], _mm_mul_ps(dir, splat(steps == 3 ? 0.5f : 1.0f / 3)));
			step[3] = _mm_add_ps(step[0], _mm_mul_ps(dir, splat(2.0f / 3)));
			static const uint8_t order3[3] = { 0, 2, 1 }, order4[4] = { 0, 2, 3, 1 };
			const uint8_t *order = steps == 3 ? order3 : order4;
			const float last = float(steps - 1);
			dir = _mm_mul_ps(dir, splat(wx != wy ? last / sum3(_mm_mul_ps(dir, dir)) : 0.0f));
			memset(error, 0, sizeof error);
			uint32_t bits = 0;
			for (unsigned i = 0; i < 16; i++)
			{
				if (steps == 3 && a[i][3] < 0.5f)
				{
					bits = bits >> 2 | 3u << 30;
					continue;
				}
				const __m128 c = _mm_add_ps(_mm_mul_ps(in[i], lum), error[i]);
				const float dot = sum3(_mm_mul_ps(_mm_sub_ps(c, step[0]), dir));
				const unsigned s = dot <= 0 ? 0 : dot >= last ? 1 : order[int(dot + 0.5f)];
				bits = bits >> 2 | s << 30;
				spread(error, i, _mm_sub_ps(c, step[s]));
			}
			memcpy(out + 4, &bits, 4);
		}

		void alphas(uint8_t *out, const __m128 (&in)[16])
		{
			float error[17] = {};
			uint32_t bits[2] = {};
			for (unsigned i = 0; i < 16; i++)
			{
				const float a = low(_mm_shuffle_ps(in[i], in[i], 0xFF)) + error[i];
				const uint32_t u = uint32_t(int(a * 15 + 0.5f));
				bits[i >> 3] = bits[i >> 3] >> 4 | u << 28;
				const float left = a - float(int(u)) * 0.06666667014360428f;
				const unsigned x = i & 3;
				if (x != 3)
					error[i + 1] += left * (7.0f / 16);
				if (i < 12)
				{
					if (x)
						error[i + 3] += left * (3.0f / 16);
					error[i + 4] += left * (5.0f / 16);
					if (x != 3)
						error[i + 5] += left * (1.0f / 16);
				}
			}
			memcpy(out, bits, 8);
		}

		void decode(__m128 (&out)[16], const uint8_t *in, bool dxt1)
		{
			const uint8_t *c = dxt1 ? in : in + 8;
			uint16_t w0, w1;
			uint32_t bits;
			memcpy(&w0, c, 2), memcpy(&w1, c + 2, 2), memcpy(&bits, c + 4, 4);
			const __m128 one = _mm_set_ps(1, 0, 0, 0);
			__m128 step[4] = { _mm_or_ps(unpack565(w0), one), _mm_or_ps(unpack565(w1), one) };
			const __m128 d = _mm_sub_ps(step[1], step[0]);
			if (w0 > w1)
			{
				step[2] = _mm_add_ps(step[0], _mm_mul_ps(d, splat(1.0f / 3)));
				step[3] = _mm_add_ps(step[0], _mm_mul_ps(d, splat(2.0f / 3)));
			}
			else
			{
				step[2] = _mm_add_ps(step[0], _mm_mul_ps(d, splat(0.5f)));
				step[3] = _mm_setzero_ps();
			}
			for (int i = 0; i < 16; i++, bits >>= 2)
				out[i] = step[bits & 3];
			if (dxt1)
				return;
			const __m128 rgb = _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1));
			for (int i = 0; i < 16; i++)
				out[i] = _mm_or_ps(_mm_and_ps(out[i], rgb), _mm_set_ps(float(in[i >> 1] >> (i & 1) * 4 & 15) * 0.06666667014360428f, 0, 0, 0));
		}

		struct Job
		{
			uint8_t *dst;
			const uint8_t *src;
			size_t dst_pitch, src_pitch;
			unsigned across, rows;
			bool dxt1;
			std::atomic<unsigned> next{ 0 };

			void row(unsigned r) const
			{
				const size_t size = dxt1 ? 8 : 16;
				for (unsigned b = 0; b < across; b++)
				{
					__m128 out[16];
					for (int q = 0; q < 4; q++)
					{
						__m128 in[16];
						decode(in, src + (r * 2 + (q >> 1)) * src_pitch + (b * 2 + (q & 1)) * size, dxt1);
						__m128 *to = out + (q >> 1) * 8 + (q & 1) * 2;
						for (int y = 0; y < 2; y++)
							for (int x = 0; x < 2; x++)
							{
								const __m128 *f = in + y * 8 + x * 2;
								to[y * 4 + x] = _mm_mul_ps(_mm_add_ps(_mm_add_ps(f[0], f[4]), _mm_add_ps(f[1], f[5])), splat(0.25f));
							}
					}
					uint8_t *at = dst + r * dst_pitch + b * size;
					if (!dxt1)
						alphas(at, out);
					colours(dxt1 ? at : at + 8, out, dxt1);
				}
			}
			void work()
			{
				for (unsigned r; (r = next.fetch_add(1)) < rows;)
					row(r);
			}
		};

		// (local zonecull wx49) Seven threads of our own that help with the rows, started on first use and asleep otherwise.
		// Windows' thread pool did this before; under Wine it kept a few more threads after every zone change.
		class Helpers
		{
		public:
			// False: another thread has them, or none could be started; the caller then does all rows itself.
			bool begin(Job &job, unsigned wanted)
			{
				if (!TryAcquireSRWLockExclusive(&owner_))
					return false;
				if (!started_)
					start();
				if (!count_)
				{
					ReleaseSRWLockExclusive(&owner_);
					return false;
				}
				AcquireSRWLockExclusive(&lock_);
				job_ = &job, wanted_ = wanted < count_ ? wanted : count_;
				ReleaseSRWLockExclusive(&lock_);
				WakeAllConditionVariable(&wake_);
				return true;
			}
			// After the caller's own work(): a helper that has not begun is no longer wanted, one in a row is waited for.
			void end()
			{
				AcquireSRWLockExclusive(&lock_);
				job_ = nullptr, wanted_ = 0;
				while (inside_)
					SleepConditionVariableSRW(&done_, &lock_, INFINITE, 0);
				ReleaseSRWLockExclusive(&lock_);
				ReleaseSRWLockExclusive(&owner_);
			}
		private:
			void start()
			{
				started_ = true;
				// (they never end, so this module must stay)
				HMODULE self;
				if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
						reinterpret_cast<LPCWSTR>(&main), &self))
					return;
				for (unsigned i = 0; i < 7; i++)
					if (const HANDLE t = CreateThread(nullptr, 256 * 1024, main, this, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr))
						CloseHandle(t), count_++;
			}
			static DWORD WINAPI main(void *self)
			{
				static_cast<Helpers *>(self)->serve();
				return 0;
			}
			void serve()
			{
				AcquireSRWLockExclusive(&lock_);
				for (;;)
				{
					while (!wanted_)
						SleepConditionVariableSRW(&wake_, &lock_, INFINITE, 0);
					wanted_--, inside_++;
					Job &job = *job_;
					ReleaseSRWLockExclusive(&lock_);
					job.work();
					AcquireSRWLockExclusive(&lock_);
					if (!--inside_)
						WakeAllConditionVariable(&done_);
				}
			}
			SRWLOCK owner_ = SRWLOCK_INIT, lock_ = SRWLOCK_INIT;   // (who may give out a job; the fields below)
			CONDITION_VARIABLE wake_ = CONDITION_VARIABLE_INIT, done_ = CONDITION_VARIABLE_INIT;
			Job *job_ = nullptr;
			unsigned wanted_ = 0, inside_ = 0, count_ = 0;
			bool started_ = false;
		};
		Helpers g_helpers;

		void load(__m128 (&v)[16], const float (&colour)[16][4])
		{
			for (int i = 0; i < 16; i++)
				v[i] = _mm_loadu_ps(colour[i]);
		}
	}

	void encode_dxt1(uint8_t *block, const float (&colour)[16][4], bool cut_out)
	{
		__m128 v[16];
		load(v, colour);
		colours(block, v, cut_out);
	}
	void encode_dxt3(uint8_t *block, const float (&colour)[16][4])
	{
		__m128 v[16];
		load(v, colour);
		alphas(block, v);
		colours(block + 8, v, false);
	}

	void halve(uint8_t *dst, size_t dst_pitch, const uint8_t *src, size_t src_pitch, unsigned w, unsigned h, bool dxt1)
	{
		Job job{ dst, src, dst_pitch, src_pitch, w / 8, h / 8, dxt1 };
		// (a few hundred blocks take less than waking a thread is worth)
		const unsigned helpers = job.across * job.rows < 256 ? 0 : job.rows < 8 ? job.rows - 1 : 7;
		const bool helped = helpers && g_helpers.begin(job, helpers);
		job.work();
		if (helped)
			g_helpers.end();
	}
}
