// XIris native back end: IDirect3DDevice8 implemented directly on D3D12 (docs/HOW-IT-WORKS.md).
// Everything here runs on the caller's thread (FFXI's render thread); allocators shared with resource creation on
// other threads take g_alloc_mutex.
#pragma once
#include "list_thread.hpp"   // (local zonecull p8)

#include <d3d12.h>
#include "thread_end.hpp"
#include <dxgi1_5.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <future>
#include <string>
#include <unordered_map>
#include <vector>
#include <cstddef>
#include <cstring>
#include "d3d8.hpp"
#include "frame_cost.hpp"
#include "frame_times.hpp"
#include "look_link.hpp"
#include <memory>

class Direct3D8;

namespace xi12::native
{
	class Device;

	// A table's hash of a whole key: FNV-1a four bytes a step, then mixed so every bit reaches the low ones (the buckets).
	// For keys the table still compares whole; not a key itself.
	inline size_t hash_words(const void *data, size_t n)
	{
		const auto *b = static_cast<const uint8_t *>(data);
		uint32_t h = 2166136261u, w;
		size_t i = 0;
		for (; i + 4 <= n; i += 4) { memcpy(&w, b + i, 4); h = (h ^ w) * 16777619u; }
		for (; i < n; ++i) h = (h ^ b[i]) * 16777619u;
		h ^= h >> 16; h *= 0x85ebca6bu; h ^= h >> 13; h *= 0xc2b2ae35u; h ^= h >> 16;
		return h;
	}
	struct WordHash { size_t operator()(const std::string &s) const noexcept { return hash_words(s.data(), s.size()); } };

	// ---- long-frame breakdown (always on; finer with native.frame_times) ----------------------------------------
	// Where one frame's time went inside our renderer, logged at Present for a frame well over the typical one (a hitch,
	// not every frame of a slow run): a quarter second or more, at most one line a second; with native.frame_times from
	// 8 ms, every one, and into the recorder's row (FrameTimes::Ours) too. The rest of the frame is the game and whatever
	// of ours has no scope here. Scopes nest: uploads inside scenery count in both. wait: Renderer::wait other than the
	// present throttle (throttle). The cost: two clock reads per scope.
	struct HitchTimes
	{
		bool on = false;
		double snapshot = 0, registry = 0, scenery = 0, present = 0, texture_upload = 0, texture_create = 0, buffer_create = 0;
		double wait = 0, throttle = 0;
		double lamps = 0;   // the lamp registry reading a light new to it (lamps.cpp), inside the game's own light calls
		unsigned uploads = 0, textures = 0, buffers = 0, queries = 0;   // queries: the lamp registry's questions to Windows
		long long last = 0;
		double typical = 0;   // the frames' running mean (ms, 1/64 weight)
		long long logged = 0; unsigned unlogged = 0;   // the last line's time; long frames since then without a line
	};
	extern HitchTimes g_hitch;
	void hitch_frame_end(unsigned long long frame, FrameTimes *times);   // `frame`: the one just presented
	struct HitchScope
	{
		double &slot; long long started = 0;
		explicit HitchScope(double &s);
		~HitchScope();
	};

	// ---- formats (formats.cpp) --------------------------------------------------------------------------------
	struct FormatInfo
	{
		DXGI_FORMAT dxgi = DXGI_FORMAT_UNKNOWN;     // resource format
		DXGI_FORMAT srv = DXGI_FORMAT_UNKNOWN;      // view format (same unless typeless/depth)
		UINT mapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		UINT bytes = 0;          // bytes per pixel, or per 4x4 block when block
		bool block = false;      // BC (DXT) formats
		bool depth = false;
	};
	const FormatInfo &format_info(D3DFORMAT f);
	UINT row_pitch(D3DFORMAT f, UINT width);        // tight D3D8 pitch
	UINT row_count(D3DFORMAT f, UINT height);       // rows of blocks or pixels

	// ---- renderer (renderer.cpp) --------------------------------------------------------------------------------
	struct UploadAlloc { uint8_t *cpu = nullptr; D3D12_GPU_VIRTUAL_ADDRESS gpu = 0; ID3D12Resource *res = nullptr; UINT64 offset = 0; };
	// A range of device-local buffer memory (Renderer::buffer_alloc).
	struct GpuRange { ID3D12Resource *res = nullptr; UINT64 offset = 0, size = 0; D3D12_GPU_VIRTUAL_ADDRESS gpu = 0; UINT block = UINT(-1); };

	struct DescriptorHeapCpu   // persistent, non shader-visible (SRV/RTV/DSV/sampler staging)
	{
		ID3D12DescriptorHeap *heap = nullptr;
		UINT inc = 0, capacity = 0, next = 0;
		std::vector<UINT> free_list;
		// Bumped whenever a place gets a new view (alloc, release, touch): Renderer::gpu_srv_table_kept keys on it.
		std::vector<uint32_t> version;
		void touch(UINT i) { if (i < version.size()) ++version[i]; }
		// (An index past the table, alloc's UINT(-1) from a full one used unchecked, is the spare place after it.)
		D3D12_CPU_DESCRIPTOR_HANDLE at(UINT i) const { D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart(); h.ptr += SIZE_T((std::min)(i, capacity)) * inc; return h; }
		UINT alloc();   // UINT(-1) when full (said once in the log)
		bool full_said = false;
		void release(UINT i);
	};

	extern int zc_ab_off;   // (local zonecull A/B: scenery_assets.cpp)
	extern int zc_occ_request;
	extern int zc_cull_off;   // (local zonecull: occlusion census, scenery_renderer.cpp)
	extern int zc_cullmove_off, zc_orbit, zc_audit_request;   // (local zonecull: moving-camera culling, test orbit, audit)
	// (local zonecull p2, scenery_assets.cpp) bits of the p2 changes switched off by files beside d3d8.dll (Renderer's
	// hitch_frame_end looks every 30 frames): 1 zc-p2sun.off (sun casters' flat list), 4 zc-p2cb.off (per-draw constants
	// copied with streaming stores), 32 zc-p2hiz.off (occlusion test once per piece and model); zc-p2.off: all.
	// zc_sun_verify: zc-sunverify.flag, the sun's flat list checked against the map walk. (Bits 2, 8, 16, 64, 128 were
	// tried in p2a/p2b and taken out: no gain beyond noise.) wx12: 512 zc-p3sort.off (the scenery's draws grouped by
	// piece, not one by one), 1024 zc-p3box.off (occlusion boxes: four corners and tiles at a time). wx17: 2048
	// zc-p4call.off (the game's routine left out for a piece we draw). wx18: 4096 zc-p5area.off (also where its area is
	// not the last one set, which is made up for at the pool's end). wx19: 8192 zc-p6split.off (the scenery's draws
	// recorded by two workers). wx20: 16384 zc-p7ui.off (the game's flat pictures drawn without going through Ashita).
	extern int zc_p2_off, zc_sun_verify;
	// (local zonecull w1, renderer.cpp) 1: zc-worker.off beside d3d8.dll, swap->Present inline on the game thread as before;
	// 0: on the present thread (Renderer::present_gate).
	extern int zc_worker_off;
	// (local zonecull w2, renderer.cpp) zc-w2.off beside d3d8.dll: the scenery pass's draw recording stays on the game
	// thread (no scenery worker); zc-w2a.off: also the texture pre-pass off (the draw loop uploads and moves its textures
	// itself, as before w2). Read every 30 frames by hitch_frame_end.
	extern int zc_w2_off, zc_w2a_off;
	// (local zonecull w2d, renderer.cpp) zc-w2d.off beside d3d8.dll: frames with the sun pass (bounce light, material
	// maps, water) keep their draw recording on the game thread, as in w2; the draws' material maps and grid tiles are
	// looked up in the draw loop again.
	extern int zc_w2d_off;
	// (local zonecull g1, renderer.cpp) zc-proxy.off beside d3d8.dll: the game's own-size pictures' copy of the world depth
	// (look_proxy_depth) is made whole each time it is stale, as before g1, instead of only the parts its quads cover.
	extern int zc_proxy_off;
	// (local zonecull n1, renderer.cpp) zc-namesnap.off beside d3d8.dll: names in the names layer are drawn where the game
	// puts them (part pixels), as before n1. Test aids: zc-namesnap.frac ("fx fy": the layer-pixel fraction a name's first
	// quad's left edge and middle row are put at; absent: 0 0.5) and zc-namelog.flag (one frame's name draws in the log; deleted).
	// zc-namesnap.nohyst: no hysteresis (each frame rounds afresh); zc-namelog.many: 240 frames, a line a name.
	extern int zc_namesnap_off, zc_namelog_request, zc_namesnap_nohyst;
	extern float zc_namesnap_frac[2];
	// (local zonecull n2, renderer.cpp) Glyphs in the names layer are read with pipeline.cpp's footprint filter, by default
	// mode 7 (area + sharpen 1.5). zc-namefilter.off beside d3d8.dll: they are read with the
	// sampler as before n2 (bilinear, 16x anisotropic with smooth_text). Test aids: zc-namefilter.mode (one digit, the filter:
	// pipeline.cpp emit_name_filter) and zc-fontdump.flag (the next name glyph's font picture into zc-font-*.bin; deleted).
	extern int zc_namefilter_mode, zc_fontdump_request;
	// (local zonecull glowdepth, renderer.cpp) zc-glowdepth.off beside d3d8.dll: the game's glow cards (effect draws added onto
	// the world, DESTBLEND ONE) write depth as the game asks, as before (device.cpp prepare). Test aid zc-glowlog.flag: one
	// frame's such draws in the log (deleted).
	// (local zonecull weather, renderer.cpp; look_weather.inl) zc-weather-wet.off beside d3d8.dll: no wet surfaces (the
	// helper gets wet 0, no rain map); zc-weather-log.flag (kept while it exists): weather id changes and the game's own
	// weather effect elements ('weat' chains, once each for 60 s after a change) in the log; zc-weather-force.txt (test
	// aid: a weather id 0 to 19, else -1): the look takes that weather in place of the game's. Read every 30 frames.
	extern int zc_weather_wet_off, zc_weather_log, zc_weather_force;
	// (step 2) More files beside d3d8.dll, each one part of the weather: zc-weather-<name>.off for rain, snow, flash (the
	// lightning's light), bolt, curtain (the veil of far rain or snow), ripples (rings and spray where drops land), fog (the
	// air by the weather) and hidegame (the game's own rain and snow then stay on under ours); zc-weather-dust.flag: snow
	// lies on open ground after a while (a trial, off without it); zc-weather-wind.off: no blown leaves or dust, trees sway as the game has them; zc-weather-body.off: characters stay clean and dry. Read into bits, one file every 30 frames.
	enum : unsigned { ZcRainOff = 1, ZcSnowOff = 2, ZcFlashOff = 4, ZcBoltOff = 8, ZcCurtainOff = 16, ZcRipplesOff = 32, ZcFogOff = 64,
		ZcHideGameOff = 128, ZcDustOn = 256, ZcWindOff = 512, ZcBodyOff = 1024 };
	extern unsigned zc_weather_parts;
	extern int zc_glowdepth_off, zc_glowlog_request;   // (local zonecull glowdepth: zc-glowdepth.off, zc-glowlog.flag; device.cpp)
	extern unsigned long long zc_glowdepth_draws;   // added effect draws written without depth, since start
	// (local zonecull n1) The periodic zonecull diagnostics: true at most once in 5 minutes for each site (0-7).
	bool zc_summary_due(unsigned site);
	class VrProducer;
	class Pipeline;

	// (local zonecull w2) The scenery worker's own recording: its command list and allocators, its upload ring and its
	// range of the shader-visible view heap (Renderer::zc_rec_*). fence: the submission that carries the job's list.
	struct ZcRec
	{
		ID3D12CommandAllocator *alloc[4] = {};
		uint64_t alloc_fence[4] = {};
		int ai = 0;
		ID3D12GraphicsCommandList *list = nullptr;
		ID3D12Resource *ring = nullptr;
		uint8_t *ring_cpu = nullptr;
		UINT64 ring_gpu = 0, ring_size = 0, head = 0, tail = 0;
		std::deque<std::pair<uint64_t, UINT64>> ring_marks, srv_marks;
		UINT64 srv_head = 0, srv_tail = 0;
		UINT srv_base = 0, srv_cap = 0;
		HANDLE event = nullptr;
		uint64_t fence = 0;
		bool ok = false, tried = false;
		uint64_t waits = 0, fails = 0;
	};

	class Renderer
	{
	public:
		bool init(HWND hwnd, UINT width, UINT height, bool vsync);
		Pipeline *shaders = nullptr;   // the shader cache (Pipeline::compile), set by Pipeline::init before anything draws
		ID3D12Device *dev = nullptr;
		ID3D12CommandQueue *queue = nullptr;
		ID3D12GraphicsCommandList *list = nullptr;
		ID3D12RootSignature *root = nullptr;
        UINT glow_root = UINT_MAX; // Optional current-eye effect count/tint, t10 root SRV.
		// Bounce light: for the fixed-function vertex shader that reads the light meters (pipeline.cpp), its constants
		// (b4) here and the meters' two pictures (t11, t12) at the next parameter.
		UINT bounce_root = 0;
		IDXGISwapChain3 *swap = nullptr;
		HWND hwnd = nullptr;
		UINT width = 0, height = 0;
		bool tearing = false;
		int sync_interval = 0;
		std::unique_ptr<FrameTimes> frame_times;
		FrameCost frame_cost;

		// command submission
		uint64_t submit();                 // close + execute + signal; returns the fence value of this submission
		// `f` set to 1 after the next submission (what is recorded so far done): a shape's copies for the helper
		// (RtAssets::send) ride the frame's own submission instead of one each.
		void signal_after_submit(ID3D12Fence *f) { f->AddRef(); signal_after_.push_back(f); }
		// Every CPU wait for our GPU: a loop that re-reads the fence and, while a hand-off to the look helper is
		// outstanding, rescues a helper that ended or stopped answering (look_link.hpp), so no wait can hang.
		// spin: poll the fence up to spin_us before sleeping on the event; `into`: the recorder's column for the time waited.
		void wait(uint64_t value, bool spin = false, double &into = g_hitch.wait);
		// the look helper's link, and one hand-off: what is recorded so far is submitted, then the queue
		// signals the helper and waits for its answer. False: the link died since the gate (nothing queued; the frame
		// takes the plain path).
		LookLink look_link;
		bool hand_off(look::Slot &slot);
		// Frame generation: what follows waits for the helper's evaluate of hand-off n (LookLink::wait_between); with
		// `submit`, what is recorded so far goes first and does not (an extra submission, counted as a hand-off's).
		void wait_between(uint64_t n, bool submit_first)
		{
			present_gate();   // (local zonecull w1: queue order)
			if (submit_first && open_) { submit(); ++handoffs_; }
			look_link.wait_between(list_thread::queue(queue), n, fence_value + 1);
		}
		ID3D12Fence *own_fence() const { return fence_; }
		int spin_us = 0;
		double stats_readback_us = 0;
		// Readback waits by frame (counted at Present): the frames that had one, and since the last 3 600-frame line
		// the frame that waited longest (its time and its waits). A wait is a hitch of its length.
		uint64_t stats_wait_frames = 0, stats_wait_worst_count = 0, frame_waits_before = 0;
		double stats_wait_worst_us = 0, frame_wait_us_before = 0;
		uint64_t stats_readback_bytes = 0;
		void wait_idle();
		// (local zonecull p9) A body's skinning, kept until the submission: all of them run together on the pre list, before
		// everything the frame draws, with one barrier batch before and one after. Between the draws each body's own pair of
		// barriers emptied the card's pipeline twice.
		struct ZcSkin { ID3D12Resource *out; D3D12_RESOURCE_STATES from; ID3D12RootSignature *root; ID3D12PipelineState *pso;
			D3D12_GPU_VIRTUAL_ADDRESS bind, palette, work, to; UINT count, copies; };
		struct ZcSkinCopy { ID3D12Resource *out; UINT64 at; ID3D12Resource *from; UINT64 offset; UINT64 bytes; };
		std::vector<ZcSkin> zc_skins;
		std::vector<ZcSkinCopy> zc_skin_copies;
		void zc_skin_flush();
		void zc_fill_new(ID3D12Resource *res, const UploadAlloc &from, UINT64 bytes, D3D12_RESOURCE_STATES to);   // a new buffer's contents, on the pre list
		// The device's end, in this order. closing(): from here on what the card is past is released on the caller's thread, never
		// on one of its own. let_go_wait(): every release thread done; `abandon`: not waited for (none can run now, see
		// Device::teardown). shutdown(), last, the queue idle and everything else let go: every object the renderer holds; with
		// `keep_device` all but the Direct3D device and its queue. After it a texture or buffer the game still has lets go of
		// its own at once, and nothing new is made.
		void closing() { closing_ = true; }
		void let_go_wait(bool abandon = false);
		void shutdown(bool keep_device);
		bool closed() const { return closed_; }
		uint64_t completed();
		bool lost() const { return lost_; }   // the graphics card stopped this game's drawing (check_removed)
		uint64_t pending_value() const { return fence_value + 1; }   // value the current (open) list will signal
		void ensure_open();
		// The recorder on: a GPU mark after everything recorded so far, so the eye list's pending draws are submitted
		// first (they would run after a mark on `list` in the same submission). Only where the next transition would
		// submit them anyway (VR's cut), so the recorder adds no submission.
		void gpu_mark(FrameTimes::GpuPoint point)
		{
			if (!frame_times->gpu()) return;
			if (eye_commands) submit();
			ensure_open(); frame_times->gpu_mark(list, point);
		}
		// The recorder on: the list that runs last in the next submission (the eye list when it has draws), for a mark
		// after everything recorded so far without a submission of its own.
		ID3D12GraphicsCommandList *last_list() { ensure_open(); return eye_commands ? eye() : list; }
		// ... and a mark that runs first in the next submission (the pre list, before the buffer copies recorded later).
		void gpu_mark_first(FrameTimes::GpuPoint point) { if (frame_times->gpu()) frame_times->gpu_mark(pre(), point); }

		// Second command list for everything that writes the VR eye images. `list` keeps the game's own target bound
		// and the eye list keeps the eye images bound, so neither alternates target per draw (on a 27-megapixel eye
		// target each switch back costs graphics-card time). Every submit runs `list` first, then the eye list.
		// Barriers always go into `list`. transition() submits first when a pending eye command would otherwise see
		// a later write: to a resource it references, or any state change of the eye images themselves.
		bool eye_enabled = false;
        bool recording_eye() const {return list==eye_list_;}
		ID3D12GraphicsCommandList *eye();                 // the open eye list
		void eye_reference(ID3D12Resource *r);            // a pending eye draw reads this resource
		void eye_own(ID3D12Resource *color, ID3D12Resource *depth) { eye_owned_[0] = color; eye_owned_[1] = depth; }
		uint64_t eye_commands = 0;                        // eye draws/clears recorded since the last submit
		uint64_t stats_eye_flushes = 0;

		// upload ring (transient: valid until the submission that used it completes). Full, it waits for lists in
		// flight (stats_upload_waits); when the open list alone has filled it, a piece up to 64 KB comes from the
		// slices and the list stays (stats_upload_slices), a larger one submits the list and opens the next, with
		// nothing bound (stats_upload_ends): a pass takes its room before it binds, or looks at `epoch` after.
		UploadAlloc upload(UINT64 size, UINT64 align);
		UINT64 upload_most() const { return ring_size_; }   // no larger piece ever fits
		uint64_t stats_upload_waits = 0, stats_upload_slices = 0, stats_upload_ends = 0;
		// Room for `bytes` more uploads without a submission: submits and waits for older work only when the ring is
		// fuller than that. For a caller that has just pushed a large burst, at a point where a submission is safe.
		void reserve_upload(UINT64 bytes);

		// persistent CPU descriptor heaps
		DescriptorHeapCpu srv_cpu, rtv_cpu, dsv_cpu;
		// shader-visible rings
		D3D12_GPU_DESCRIPTOR_HANDLE gpu_srv_table(const D3D12_CPU_DESCRIPTOR_HANDLE *src, UINT count);
		// (local zonecull change) A table of up to four srv_cpu views kept in a fixed region of the shader-visible heap for
		// as long as its views are unchanged (DescriptorHeapCpu::version): the same table again costs no copies.
		D3D12_GPU_DESCRIPTOR_HANDLE gpu_srv_table_kept(const D3D12_CPU_DESCRIPTOR_HANDLE *src, UINT count, ZcRec *rec = nullptr);
		UINT64 zc_ab_frames_ = 0;
		UINT64 stats_kept_hits = 0, stats_kept_misses = 0;
		// (a full sampler heap starts over on a new list: a pass asks for its samplers before it binds, or looks at `epoch`)
		D3D12_GPU_DESCRIPTOR_HANDLE gpu_sampler_table(const D3D12_SAMPLER_DESC *descs, UINT count);
		ID3D12DescriptorHeap *srv_gpu = nullptr, *sampler_gpu = nullptr;
		D3D12_CPU_DESCRIPTOR_HANDLE null_srv_2d, null_srv_cube;

		// deferred release after the GPU is done with the current submission
		void release_later(IUnknown *obj);

		// present helpers
		void present(ID3D12Resource *backbuffer, D3D12_RESOURCE_STATES &bb_state, VrProducer *producer = nullptr, bool display = true);
		// Frame generation's Present (frame_presenter.hpp): the frame's work submitted, counted and held as present() does it,
		// but the screen is the presenter's: `show` gets the fence value the frame's pictures are drawn by.
		template <class Show> void present_shown(Show show)
		{
			ensure_open();
			if (frame_times) {
				ID3D12GraphicsCommandList *last = last_list();
				frame_times->gpu_mark(last, FrameTimes::FrameEnd);
				frame_times->gpu_resolve(last, fence_->GetCompletedValue(), fence_value + 1);
			}
			if (frame_cost.timing()) frame_cost.finish(last_list(), fence_value + 1);
			show(submit());
			if (frame_times) frame_times->submitted(frame, stats_readback_waits, stats_readback_us, stats_submits);
			frame_end();
		}
		bool resize(UINT w, UINT h);
		// HDR output (screen_hdr.hpp): the swap chain in HDR10 (true) or 8-bit SDR as before. set_hdr switches it once our
		// queue is idle (frame generation's presenter stopped first by the caller); false: not switched (SDR kept, logged).
		// The headset's own pacing (native.vr_ahead, set by the device before each Present while the headset is on): the
		// whole allocator ring, and the CPU at most one frame ahead of the card, counted in frames. False: 4 allocators and
		// the throttle by submissions, as flat play (in the headset that kept the CPU less than a frame ahead).
		bool headset_ahead = false;
		bool hdr = false;
		float hdr_white = 203.f;   // paper white in nits: where the game's white goes on the screen
		float hdr_peak = 1000.f;   // the brightest the world's light goes, in nits (the screen's)
		// This frame's HDR world (the window pass's floats, the window's size, ready to read; {}: none) and the tint the game's
		// copy put the window image on the frame with: present() shows the world's light wherever the frame is that copy.
		D3D12_CPU_DESCRIPTOR_HANDLE hdr_world{};
		float hdr_tint[3]{1.f, 1.f, 1.f};
		bool set_hdr(bool on);
		// The finished picture (`picture`: a view on `l`'s shader-visible heap, in PIXEL_SHADER_RESOURCE) drawn as HDR10 into
		// the swap chain's buffer `target` (in PRESENT, left so), on `l` through the caller's own RTV descriptor `rtv`.
		// `world` (or {}): the HDR world under it (hdr_world's view, with `tint`), its light above white where the picture is
		// the world as the game copied it, rolled off toward `peak`; the game's white at `white` (nits). The caller's values:
		// the game's own Present passes hdr_tint, hdr_white and hdr_peak; frame generation's thread its set's, never these.
		void to_screen(ID3D12GraphicsCommandList *l, ID3D12Resource *target, D3D12_CPU_DESCRIPTOR_HANDLE rtv,
		               D3D12_GPU_DESCRIPTOR_HANDLE picture, D3D12_GPU_DESCRIPTOR_HANDLE world, const float *tint, float white, float peak);
		// The swap chain made again on `onto` (a swap chain presents on the queue it was made on; frame generation's own),
		// the same size, buffers and flags, once the game's queue is idle; nothing of the old one may be held. False: it
		// could not be made there (then it is made again on our own queue; failing that there is none, and present() tries
		// again once a second).
		bool swap_onto(ID3D12CommandQueue *onto);

		// state transitions (immediate barrier on the open list)
		void transition(ID3D12Resource *r, D3D12_RESOURCE_STATES &state, D3D12_RESOURCE_STATES to);

		uint64_t frame = 0;
		uint64_t epoch = 0;   // +1 every time a new command list is opened (the device re-binds its state)
		uint64_t stats_submits = 0, stats_readback_waits = 0;
#ifdef XI12_SCENE_DEBUG
		// Observation only (probe-answers.flag): the game's occlusion test answers, one row per test.
		struct ProbeAnswer { uint64_t frame; uint32_t consumer, object, answer, use_depth; float rect[4], depth; char name[29]; };
		std::vector<ProbeAnswer> probe_answers;
		uint64_t probe_answers_until = 0;
		unsigned test_fail_swaps = 0;   // the device test: this many swap chains cannot be made
#endif
		int64_t live_images = 0, live_buffers = 0;   // D3D12 resources behind D3D8 textures/surfaces and VB/IB
		IDXGIAdapter3 *adapter = nullptr;
		std::string card;              // its name and driver, for a report (state_card)
		uint64_t gpu_bytes();          // this process's local video memory use (DXGI budget query)
		void drain_debug_messages();   // debug layer on: copies its messages into xiris.log
		void check_removed(HRESULT hr, const char *where);
		void dred_report();

		// persistent upload-heap slices for DYNAMIC buffers (renamed on DISCARD, recycled after the GPU is done)
		UploadAlloc dyn_alloc(UINT size, UINT &size_class);
		void dyn_free(const UploadAlloc &a, UINT size_class);

		// Device-local memory for static buffer data (the game's static vertex and index buffers, our scenery copies):
		// ranges of a few large blocks, so creating or freeing a buffer is bookkeeping instead of an OS allocation.
		// buffer_write copies through the upload ring on a list that runs before this submission's draws, so the
		// range must not have been drawn from in the open submission (write a fresh range instead).
		GpuRange buffer_alloc(UINT64 size);
		void buffer_free(const GpuRange &range);   // reused once the GPU has finished the open submission
		bool buffer_write(const GpuRange &range, UINT64 offset, const void *data, UINT64 size);
		// The same, written in place: memory for `size` bytes that is copied to `offset` of the range; fill it before
		// the next upload or submission. nullptr when the upload ring has no room.
		uint8_t *buffer_fill(const GpuRange &range, UINT64 offset, UINT64 size);
		void buffer_stats(UINT &blocks, UINT64 &reserved, UINT64 &used);
		uint64_t stats_buffer_renames = 0;   // static buffers changed after a draw from them in the same submission

		// (local zonecull w1) swap->Present on a thread of its own, on our own queue. present_gate: waits until the Present
		// posted last (if any) has returned and takes its result (failure log, lost device, its QPC into the recorder);
		// called before anything else goes on the queue (submit, wait_idle, wait_between) and before present() reads the
		// back buffer index, so the queue order is exactly the inline one. present_thread_stop: before the swap chain goes.
		void present_gate();
		void present_thread_stop();
		uint64_t stats_gate_waits = 0; double stats_gate_ms = 0;

		// (local zonecull w2) The scenery worker (scenery_renderer.cpp: SceneryRenderer::post_job / join). zc_split: the
		// open list is closed and parked (it runs first in the next submission) and the next one opened; the job's own
		// list (zc_attach) runs between them. Every submission and wait_idle joins a job that is out first (zc_join_fn_).
		bool zc_rec_init(ZcRec &rec, UINT part = 0);   // (part 1: wx19's second worker)
		void zc_rec_release(ZcRec &rec);   // teardown, after its worker's thread has ended
		bool zc_rec_begin(ZcRec &rec);   // (worker) its list opened for the job
		void zc_rec_end(ZcRec &rec);     // (worker) closed; its ring and views held until rec.fence
		UploadAlloc zc_rec_upload(ZcRec &rec, UINT64 size, UINT64 align);
		D3D12_GPU_DESCRIPTOR_HANDLE zc_rec_srv_table(ZcRec &rec, const D3D12_CPU_DESCRIPTOR_HANDLE *src, UINT count);
		bool zc_rec_wait(ZcRec &rec, uint64_t value);   // (worker) its own wait for our fence, 500 ms at most
		void zc_split();
		void zc_attach(ID3D12GraphicsCommandList *l, ID3D12GraphicsCommandList *second = nullptr) { zc_l2_ = l; zc_l3_ = second; zc_job_out_ = false; }
		bool zc_idle() const { return !zc_job_out_ && !zc_parked_ && !zc_l2_ && !zc_l3_; }
		bool zc_job_out_ = false;
		void (*zc_join_fn_)(void *) = nullptr;
		void *zc_join_ctx_ = nullptr;
		uint64_t zc_split_fence_ = 0;   // pending_value() at the split: the submission that must carry the job
		uint64_t stats_zc_fence_mismatch = 0;

	private:
		struct PresentJob { IDXGISwapChain3 *swap = nullptr; UINT sync = 0, flags = 0; uint64_t frame = 0; uint32_t after = 0; HRESULT hr = S_OK; int64_t q_begin = 0, q_end = 0; };
		PresentJob pjob_;
		HANDLE pt_thread_ = nullptr;
		volatile LONG pt_seq_ = 0, pt_done_ = 0, pt_quit_ = 0, pt_left_ = 0;
		bool pt_posted_ = false;
		static DWORD WINAPI present_thread_main(void *self);
		void present_finish(HRESULT hr);   // the failure log and lost-device check after a Present (either thread's)
		HRESULT hdr_space();   // the swap chain's colour space for `hdr`
		DXGI_SWAP_CHAIN_DESC1 swap_desc_{};   // the last swap chain let go (swap_onto): what the next is made as
		HRESULT make_swap(ID3D12CommandQueue *onto);   // ... into `swap`, where there is none
		void swap_again();     // present(): none could be made, tried again once a second
		uint64_t swap_retry_ = 0;   // the time of the next try (GetTickCount64)
		unsigned swap_tries_ = 0;   // tries since the last swap chain
		ID3D12RootSignature *screen_root_ = nullptr;
		ID3D12PipelineState *screen_pso_ = nullptr;
		UINT screen_srv_ = UINT_MAX, screen_rtv_ = UINT_MAX;   // present()'s own view of the frame, and of the swap chain's buffer
		void frame_end(bool submitted = true, bool displayed = true);   // after a frame's Present: its waits counted, the frame counted on, the throttle
		ID3D12Fence *fence_ = nullptr;
		ID3D12InfoQueue *info_ = nullptr;
		bool lost_ = false;   // the device is lost: logged once, and no more work is sent to it
		HANDLE event_ = nullptr;
		uint64_t fence_value = 0;
		unsigned handoffs_ = 0, handoffs_last_ = 0;   // hand-off submissions this frame and the last (the throttle)
		uint64_t frame_fence_ = 0;   // the fence value the last frame ended at (headset_ahead's throttle)
		// The allocator ring: each list waits for the one that used its slot. Flat play uses 4 slots (2 lists a frame);
		// the headset with headset_ahead all 16 (6 to 7 lists a frame: with 4, each frame's 4th list waited for the last
		// frame's end). Each slot keeps its own fence, so the size may change between lists.
		static constexpr int kAllocators = 16, kFlatAllocators = 4;
		ID3D12CommandAllocator *alloc_[kAllocators] = {};
		ID3D12CommandAllocator *eye_alloc_[kAllocators] = {};
		ID3D12GraphicsCommandList *eye_list_ = nullptr;
		bool eye_open_ = false;
		std::vector<ID3D12Resource *> eye_refs_;
		std::vector<ID3D12Fence *> signal_after_;   // signal_after_submit's, each with its own reference
		ID3D12Resource *eye_owned_[2] = {};
		uint64_t alloc_fence_[kAllocators] = {};
		int alloc_index_ = 0;
		bool open_ = false;
		// (local zonecull w2) the list closed at zc_split (and its allocator slot), the worker's list, the spare list object
		ID3D12GraphicsCommandList *zc_parked_ = nullptr, *zc_l2_ = nullptr, *zc_l3_ = nullptr, *zc_spare_ = nullptr;
		int zc_parked_slot_ = -1;
		int zc_flat_allocators_ = 4;   // (6 once the scenery worker is made: three lists a frame)

		// upload ring
		ID3D12Resource *ring_ = nullptr;
		uint8_t *ring_cpu_ = nullptr;
		UINT64 ring_size_ = 0, ring_head_ = 0, ring_tail_ = 0;   // monotonic positions
		std::deque<std::pair<uint64_t, UINT64>> ring_marks_;    // (fence, head at submit)
		void retire();
		bool closing_ = false;
		std::atomic<bool> closed_{ false };   // (set under both lists' mutexes: textures and buffers can go on other threads)
		void report_left();   // the debug layer on: what still lives of this device (shutdown)

		// descriptor rings (shader visible)
		UINT srv_inc_ = 0, smp_inc_ = 0, srv_cap_ = 0;
		UINT64 srv_head_ = 0, srv_tail_ = 0;
		std::deque<std::pair<uint64_t, UINT64>> srv_marks_;
		// Kept tables (gpu_srv_table_kept): heap places [kept_base_, kept_base_ + kept_cap_), four per table.
		struct KeptKey
		{
			UINT slot[4], version[4];
			bool operator==(const KeptKey &o) const { return !memcmp(this, &o, sizeof *this); }
		};
		struct KeptHash
		{
			size_t operator()(const KeptKey &k) const
			{
				size_t h = 2166136261u;
				for (UINT i = 0; i < 4; ++i)
					h = ((h ^ k.slot[i]) * 16777619u ^ k.version[i]) * 16777619u;
				return h;
			}
		};
		std::unordered_map<KeptKey, UINT, KeptHash> kept_tables_;
		std::shared_mutex kept_lock_;   // (local zonecull wx19: the two scenery workers)
		UINT kept_base_ = 0, kept_cap_ = 0, kept_next_ = 0;
		bool kept_full_ = false;
		uint64_t kept_reset_fence_ = 0;
		SIZE_T srv_cpu_start_ = 0, srv_gpu_cpu_start_ = 0;
		UINT64 srv_gpu_gpu_start_ = 0;
		// Keyed by the descriptions' bytes, through one reused string and four bytes a hash step: a new string and
		// std::hash's byte-at-a-time walk over its 208 bytes were most of a bind's cost.
		std::unordered_map<std::string, UINT, WordHash> sampler_cache_;
		std::string sampler_key_;
		UINT sampler_next_ = 0;

		std::mutex lists_mutex_;   // dynamic slices and deferred releases can come from resource threads
		struct DynPage { ID3D12Resource *res; uint8_t *cpu; UINT64 used; };
		std::vector<DynPage> dyn_pages_;
		std::unordered_map<UINT, std::deque<std::pair<uint64_t, UploadAlloc>>> dyn_free_;

		std::deque<std::pair<uint64_t, IUnknown *>> releases_;
		std::vector<std::future<void>> letting_go_;   // large batches of them, each released on a thread of its own (retire)

		// buffer memory (buffer_alloc): free ranges of each block by offset (to merge neighbours) and by size (best fit)
		struct ArenaBlock
		{
			ID3D12Resource *res = nullptr;
			UINT64 size = 0, used = 0;
			std::map<UINT64, UINT64> free_at;             // offset -> size
			std::multimap<UINT64, UINT64> free_by_size;   // size -> offset
			uint64_t copy_epoch = 0;                      // list epoch of the last copy into this block
			bool dedicated = false;                       // one large buffer of its own
		};
		std::vector<ArenaBlock> arena_;
		std::deque<std::pair<uint64_t, GpuRange>> arena_frees_;   // (fence, range)
		std::mutex arena_mutex_;
		void arena_release(const GpuRange &range);
		// Copies that run before the submission's draws (buffer_write). Same allocator slot as `list`.
		ID3D12CommandAllocator *pre_alloc_[kAllocators] = {};
		ID3D12GraphicsCommandList *pre_list_ = nullptr;
		bool pre_open_ = false;
		std::vector<ID3D12Resource *> pre_blocks_;   // blocks the open copy list moved to COPY_DEST
		ID3D12GraphicsCommandList *pre();
	};

	// ---- resources (resources.cpp) --------------------------------------------------------------------------------
	// GPU side of a texture-like object (2D texture, cube texture, standalone surface, backbuffer, depth surface).
	// D3D8 private data with Windows' D3D8 behaviour (measured): no buffer = D3D_OK and the size; a
	// buffer too small = D3DERR_MOREDATA and the size; a large enough one gets the data and the true size.
	// D3DSPD_IUNKNOWN stores the interface pointer itself and holds a reference until replaced, freed or destroyed.
	struct PrivateData
	{
		struct Entry { GUID id; std::vector<uint8_t> bytes; IUnknown *obj = nullptr; };
		std::vector<Entry> items;
		PrivateData() = default;
		PrivateData(const PrivateData &) = delete;
		PrivateData &operator=(const PrivateData &) = delete;
		~PrivateData() { for (Entry &e : items) if (e.obj) e.obj->Release(); }
		Entry *find(REFGUID g) { for (Entry &e : items) if (IsEqualGUID(e.id, g)) return &e; return nullptr; }
		HRESULT set(REFGUID g, const void *data, DWORD size, DWORD flags)
		{
			if (!data && size)
				return D3DERR_INVALIDCALL;
			if ((flags & D3DSPD_IUNKNOWN) && size != sizeof(IUnknown *))
				return D3DERR_INVALIDCALL;
			free(g);
			Entry e;
			e.id = g;
			e.bytes.assign(static_cast<const uint8_t *>(data), static_cast<const uint8_t *>(data) + size);
			if (flags & D3DSPD_IUNKNOWN)
			{
				e.obj = static_cast<IUnknown *>(const_cast<void *>(data));
				e.obj->AddRef();
			}
			items.push_back(std::move(e));
			return D3D_OK;
		}
		HRESULT get(REFGUID g, void *data, DWORD *size)
		{
			Entry *e = find(g);
			if (!e)
				return D3DERR_NOTFOUND;
			if (!size)
				return D3DERR_INVALIDCALL;
			const DWORD need = static_cast<DWORD>(e->bytes.size());
			if (!data)
			{
				*size = need;
				return D3D_OK;
			}
			if (*size < need)
			{
				*size = need;
				return D3DERR_MOREDATA;
			}
			if (e->obj)
			{
				*static_cast<IUnknown **>(data) = e->obj;
				e->obj->AddRef();
			}
			else if (need)
				memcpy(data, e->bytes.data(), need);
			*size = need;
			return D3D_OK;
		}
		HRESULT free(REFGUID g)
		{
			for (size_t i = 0; i < items.size(); ++i)
				if (IsEqualGUID(items[i].id, g))
				{
					if (items[i].obj)
						items[i].obj->Release();
					items.erase(items.begin() + static_cast<std::ptrdiff_t>(i));
					return D3D_OK;
				}
			return D3DERR_NOTFOUND;
		}
	};

	struct Image
	{
#ifdef XI12_SCENE_DEBUG
        uint64_t m4_texture_revision = 0;
        bool m4_track_texture = false;
#endif
		uint64_t ui_id = 0;   // image lifetime ID for UI surface recognition
		uint64_t eye_ref = 0;   // submit serial in which a pending eye draw last referenced this image
		ID3D12Resource *res = nullptr;
		D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
		D3DFORMAT format = D3DFMT_UNKNOWN;
		D3DPOOL pool = D3DPOOL_DEFAULT;
		DWORD usage = 0;
		UINT width = 0, height = 0, levels = 1, faces = 1;   // the size the game asked for (and keeps being told)
		// the real D3D12 size when our renderer draws this picture at another size than the game
		// believes (the world picture and the targets that share its depth); 0 = the believed size.
		UINT res_w = 0, res_h = 0;
		bool look_tracked = false;   // the device holds this image for Stage 1; destroy() tells it
		bool rt = false, ds = false, lockable = false;
		std::vector<std::vector<uint8_t>> shadow;   // CPU copy per subresource (face * levels + level)
		std::vector<uint8_t> dirty;                  // per subresource: CPU copy newer than the GPU
		bool any_dirty = false;
		bool card_newer = false;                     // a copy made on the card alone wrote it: its CPU copy is older
		UINT srv = UINT(-1);                         // index in Renderer::srv_cpu
		std::vector<UINT> rtv;                       // per subresource, lazily
		UINT dsv = UINT(-1);
		ID3D12Resource *rb = nullptr;                // readback buffer for lockable render targets (lazily)
		UINT64 rb_size = 0;
		// Material maps (material_maps.hpp): 0 not looked up yet, 1 none, 2 `material_map` names them in the pack.
		uint64_t material_map = 0;
		uint8_t material_state = 0;
		uint8_t material_keyed = 0;   // its top level's key (material_key): 0 not worked out yet, 1 in `material_content`, 2 it has none
		uint64_t material_content = 0;
		int material_grid = -1;   // one-based tile; -1 until this top mip has been identified
		int material_picture = -1;   // a character's picture: material_character's answer; -1 until identified
		// Its average colour, plain and by alpha (texture_colour, rt_pack.hpp), kept from first use; bit 1 plain, bit 2 by
		// alpha. Cleared wherever its CPU copy is written. A texture made later at a freed one's address is a new Image.
		uint32_t colour[2]{};
		uint8_t colour_known = 0;

		bool create(Device *d, UINT w, UINT h, UINT levels, UINT faces, DWORD usage, D3DFORMAT fmt, D3DPOOL pool,
			bool lockable_rt, const D3D12_CLEAR_VALUE *clear_value = nullptr);
		void destroy(Device *d);
		UINT sub(UINT face, UINT level) const { return face * levels + level; }
		UINT level_width(UINT l) const { return (std::max)(1u, width >> l); }
		UINT level_height(UINT l) const { return (std::max)(1u, height >> l); }
		UINT real_width() const { return res_w ? res_w : width; }
		UINT real_height() const { return res_h ? res_h : height; }
		// Recreate only the D3D12 resource at w x h (the believed size when w,h equal width,height), keeping the image's
		// identity and every answer the game sees. Single-level, non-lockable render targets and depths only. `as_float`:
		// in 16-bit floats (an HDR world's world picture: what the game's effects add past white is kept), else its own.
		bool reback(Device *d, UINT w, UINT h, bool as_float = false);
		bool wide() const { return res && res->GetDesc().Format == DXGI_FORMAT_R16G16B16A16_FLOAT; }
		void upload_dirty(Device *d);                // CPU copy -> GPU for dirty subresources (on the open list)
		// GPU -> CPU copy (waits for the GPU). False: not read (no memory for it), the CPU copy is as it was.
		bool readback(Device *d, UINT subresource);
		D3D12_CPU_DESCRIPTOR_HANDLE rtv_handle(Device *d, UINT subresource);
		D3D12_CPU_DESCRIPTOR_HANDLE dsv_handle(Device *d);
	};

	class Texture8;
	class CubeTexture8;

	class Surface8 final : public IDirect3DSurface8
	{
	public:
		Surface8(Device *d, Image *img, UINT face, UINT level, IUnknown *container);   // view of a texture level
		Surface8(Device *d, Image *own);                                               // standalone (owns img)
		~Surface8();
		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override;
		ULONG STDMETHODCALLTYPE AddRef() override;
		ULONG STDMETHODCALLTYPE Release() override;
		HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice8 **ppDevice) override;
		HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID g, const void *d, DWORD n, DWORD f) override { return pd_.set(g, d, n, f); }
		HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID g, void *d, DWORD *n) override { return pd_.get(g, d, n); }
		HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID g) override { return pd_.free(g); }
		PrivateData pd_;
		HRESULT STDMETHODCALLTYPE GetContainer(REFIID riid, void **ppContainer) override;
		HRESULT STDMETHODCALLTYPE GetDesc(D3DSURFACE_DESC8 *pDesc) override;
		HRESULT STDMETHODCALLTYPE LockRect(D3DLOCKED_RECT *pLockedRect, const RECT *pRect, DWORD Flags) override;
		HRESULT STDMETHODCALLTYPE UnlockRect() override;

		Device *device;
		Image *img;
		UINT face, level;
		IUnknown *container;   // texture holding this level (not referenced: the texture owns its surfaces)
		bool owns;
		LONG refs = 1;
		UINT subresource() const { return img->sub(face, level); }
		UINT width() const { return img->level_width(level); }
		UINT height() const { return img->level_height(level); }
		std::vector<uint8_t> lock_pixels_;   // a render target locked to be read: its pixels for the length of the lock
	};

	class Texture8 final : public IDirect3DTexture8
	{
	public:
		Texture8(Device *d);
		~Texture8();
		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override;
		ULONG STDMETHODCALLTYPE AddRef() override;
		ULONG STDMETHODCALLTYPE Release() override;
		HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice8 **ppDevice) override;
		HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID g, const void *d, DWORD n, DWORD f) override { return pd_.set(g, d, n, f); }
		HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID g, void *d, DWORD *n) override { return pd_.get(g, d, n); }
		HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID g) override { return pd_.free(g); }
		PrivateData pd_;
		DWORD STDMETHODCALLTYPE SetPriority(DWORD) override { return 0; }
		DWORD STDMETHODCALLTYPE GetPriority() override { return 0; }
		void STDMETHODCALLTYPE PreLoad() override {}
		D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override { return D3DRTYPE_TEXTURE; }
		DWORD STDMETHODCALLTYPE SetLOD(DWORD) override { return 0; }
		DWORD STDMETHODCALLTYPE GetLOD() override { return 0; }
		DWORD STDMETHODCALLTYPE GetLevelCount() override { return img.levels; }
		HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT Level, D3DSURFACE_DESC8 *pDesc) override;
		HRESULT STDMETHODCALLTYPE GetSurfaceLevel(UINT Level, IDirect3DSurface8 **ppSurfaceLevel) override;
		HRESULT STDMETHODCALLTYPE LockRect(UINT Level, D3DLOCKED_RECT *pLockedRect, const RECT *pRect, DWORD Flags) override;
		HRESULT STDMETHODCALLTYPE UnlockRect(UINT Level) override;
		HRESULT STDMETHODCALLTYPE AddDirtyRect(const RECT *) override { return D3D_OK; }

		Device *device;
		Image img;
		std::vector<Surface8 *> surfaces;
		LONG refs = 1;
	};

	class CubeTexture8 final : public IDirect3DCubeTexture8
	{
	public:
		CubeTexture8(Device *d);
		~CubeTexture8();
		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override;
		ULONG STDMETHODCALLTYPE AddRef() override;
		ULONG STDMETHODCALLTYPE Release() override;
		HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice8 **ppDevice) override;
		HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID g, const void *d, DWORD n, DWORD f) override { return pd_.set(g, d, n, f); }
		HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID g, void *d, DWORD *n) override { return pd_.get(g, d, n); }
		HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID g) override { return pd_.free(g); }
		PrivateData pd_;
		DWORD STDMETHODCALLTYPE SetPriority(DWORD) override { return 0; }
		DWORD STDMETHODCALLTYPE GetPriority() override { return 0; }
		void STDMETHODCALLTYPE PreLoad() override {}
		D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override { return D3DRTYPE_CUBETEXTURE; }
		DWORD STDMETHODCALLTYPE SetLOD(DWORD) override { return 0; }
		DWORD STDMETHODCALLTYPE GetLOD() override { return 0; }
		DWORD STDMETHODCALLTYPE GetLevelCount() override { return img.levels; }
		HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT Level, D3DSURFACE_DESC8 *pDesc) override;
		HRESULT STDMETHODCALLTYPE GetCubeMapSurface(D3DCUBEMAP_FACES FaceType, UINT Level, IDirect3DSurface8 **ppCubeMapSurface) override;
		HRESULT STDMETHODCALLTYPE LockRect(D3DCUBEMAP_FACES FaceType, UINT Level, D3DLOCKED_RECT *pLockedRect, const RECT *pRect, DWORD Flags) override;
		HRESULT STDMETHODCALLTYPE UnlockRect(D3DCUBEMAP_FACES FaceType, UINT Level) override;
		HRESULT STDMETHODCALLTYPE AddDirtyRect(D3DCUBEMAP_FACES, const RECT *) override { return D3D_OK; }

		Device *device;
		Image img;
		std::vector<Surface8 *> surfaces;
		LONG refs = 1;
	};

	// Vertex and index buffers share the implementation.
	struct BufferStore
	{
		UINT size = 0;
		DWORD usage = 0;
		D3DPOOL pool = D3DPOOL_DEFAULT;
		bool dynamic = false;
		// static (managed / default / systemmem): CPU copy + a range of the renderer's device-local buffer memory
		std::vector<uint8_t> shadow;
		GpuRange range;
		uint64_t used_epoch = 0;   // list epoch of the last draw setup that read the range
		UINT dirty_lo = UINT(-1), dirty_hi = 0;
		uint64_t content_version = 0; // static CPU copies retained by the owned scenery consumer
		// dynamic: the current upload-heap slice (renamed on DISCARD)
		UploadAlloc slice;
		UINT slice_class = 0;
		bool create(Device *d, UINT size, DWORD usage, D3DPOOL pool, bool index);
		void destroy(Device *d);
		HRESULT lock(Device *d, UINT offset, UINT size, BYTE **data, DWORD flags);
		D3D12_GPU_VIRTUAL_ADDRESS gpu_address(Device *d);   // uploads dirty static data first
		bool index = false;
	};

	class VertexBuffer8 final : public IDirect3DVertexBuffer8
	{
	public:
		VertexBuffer8(Device *d, DWORD fvf);
		~VertexBuffer8();
		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override;
		ULONG STDMETHODCALLTYPE AddRef() override;
		ULONG STDMETHODCALLTYPE Release() override;
		HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice8 **ppDevice) override;
		HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID g, const void *d, DWORD n, DWORD f) override { return pd_.set(g, d, n, f); }
		HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID g, void *d, DWORD *n) override { return pd_.get(g, d, n); }
		HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID g) override { return pd_.free(g); }
		PrivateData pd_;
		DWORD STDMETHODCALLTYPE SetPriority(DWORD) override { return 0; }
		DWORD STDMETHODCALLTYPE GetPriority() override { return 0; }
		void STDMETHODCALLTYPE PreLoad() override {}
		D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override { return D3DRTYPE_VERTEXBUFFER; }
		HRESULT STDMETHODCALLTYPE Lock(UINT OffsetToLock, UINT SizeToLock, BYTE **ppbData, DWORD Flags) override;
		HRESULT STDMETHODCALLTYPE Unlock() override { return D3D_OK; }
		HRESULT STDMETHODCALLTYPE GetDesc(D3DVERTEXBUFFER_DESC *pDesc) override;
		Device *device;
		BufferStore buf;
		DWORD fvf;
		LONG refs = 1;
	};

	class IndexBuffer8 final : public IDirect3DIndexBuffer8
	{
	public:
		IndexBuffer8(Device *d, D3DFORMAT fmt);
		~IndexBuffer8();
		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override;
		ULONG STDMETHODCALLTYPE AddRef() override;
		ULONG STDMETHODCALLTYPE Release() override;
		HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice8 **ppDevice) override;
		HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID g, const void *d, DWORD n, DWORD f) override { return pd_.set(g, d, n, f); }
		HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID g, void *d, DWORD *n) override { return pd_.get(g, d, n); }
		HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID g) override { return pd_.free(g); }
		PrivateData pd_;
		DWORD STDMETHODCALLTYPE SetPriority(DWORD) override { return 0; }
		DWORD STDMETHODCALLTYPE GetPriority() override { return 0; }
		void STDMETHODCALLTYPE PreLoad() override {}
		D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override { return D3DRTYPE_INDEXBUFFER; }
		HRESULT STDMETHODCALLTYPE Lock(UINT OffsetToLock, UINT SizeToLock, BYTE **ppbData, DWORD Flags) override;
		HRESULT STDMETHODCALLTYPE Unlock() override { return D3D_OK; }
		HRESULT STDMETHODCALLTYPE GetDesc(D3DINDEXBUFFER_DESC *pDesc) override;
		Device *device;
		BufferStore buf;
		D3DFORMAT format;
		LONG refs = 1;
	};

	// ---- pipeline (pipeline.cpp): shader generation, input layouts, PSO cache -------------------------------------
	struct VertexDecl   // D3D8 vertex shader declaration or FVF, resolved to elements
	{
		struct Elem { UINT stream, offset, reg; DXGI_FORMAT format; };
		std::vector<Elem> elems;
		std::vector<std::pair<UINT, std::vector<float>>> consts;   // D3DVSD_CONST: (first register, values)
		UINT stream_mask = 0;
		uint64_t hash = 0;
		bool rhw = false;   // FVF XYZRHW
	};
	bool decl_from_fvf(DWORD fvf, VertexDecl &out);
	bool decl_from_d3d8(const DWORD *tokens, VertexDecl &out);

	struct ShaderObj   // a D3D8 vertex or pixel shader handle's target
	{
		bool pixel = false;
		std::vector<DWORD> code;    // empty for declaration-only vertex shaders
		VertexDecl decl;            // vertex shaders
		uint64_t hash = 0;
		std::string hlsl;           // translated body (vs_body / ps_body), empty if not translated (yet)
		uint32_t hlsl_mask = 0;     // pixel shaders: the cube-texture mask `hlsl` was translated for
		std::unordered_map<uint32_t, std::string> ps_by_mask;   // pixel shaders: translation per cube-texture mask
		bool translate_failed = false;
	};

	// ---- device (device.cpp) ---------------------------------------------------------------------------------
	void flush_ui_image(Device *d, Image *image);
	// A 32-bit picture that lives on the graphics card only, as the game knows its size: four bytes a pixel, rows top down.
	bool read_surface_pixels(Device *d, Surface8 *surface, std::vector<uint8_t> &pixels);
	void look_forget_image(Device *d, Image *image);   // a Stage 1 image is being destroyed
	// Stage 2 motion (look_motion.hpp): the main view's records while it draws into the world picture (else null); whether
	// bodies keep the positions the main view last showed; a body re-posed after the main view drew it this frame.
	struct MotionSink;
	MotionSink *motion_sink(Device *d);
	bool motion_keeps_previous(Device *d);
bool zc_flat_view(Device *d);   // (local zonecull p9: no headset, so a body has the main view only)
	void motion_forget(Device *d, const void *owner);
#ifdef XI12_SCENE_DEBUG
	void dump_lock(Device *d, const Image *image, UINT sub, const RECT *rc, DWORD flags);   // frame map: a lock of a render target
#endif
	// Our own compute work (GPU skinning, eye visibility) bound another pipeline: the next draw binds its own again.
	void invalidate_actor_pipeline(Device *d);
	Renderer &renderer_of(Device *d);
	bool draw_frame_of(const Device *d);
	IDirect3DDevice8 *iface_of(Device *d);   // not AddRef'd
	bool supports_4444(Device *d);
	HRESULT create_device(Direct3D8 *d3d, UINT adapter, D3DDEVTYPE type, HWND focus, DWORD behavior,
		D3DPRESENT_PARAMETERS8 *pp, IDirect3DDevice8 **out);

	extern std::mutex g_alloc_mutex;
}
