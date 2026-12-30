// XIris native back end: the D3D12 side (device, queue, command lists, upload ring, descriptor rings, swapchain).

#include "native.hpp"
#include "crash_record.hpp"
#include "driver_keys.hpp"
#include "list_thread.hpp"   // (local zonecull p8)
#include "graphics_card.hpp"
#include "left_models.hpp"
#include "panel/report.hpp"
#include "weather_state.hpp"   // (local zonecull weather: weather_name)
#include "vr_producer.hpp"
#include "xi.hpp"
#include <algorithm>
#include <unordered_map>
#include <vector>
#include <cstdlib>   // (local zonecull n1: strtof)
#include <dxcapi.h>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "synchronization.lib")   // (local zonecull w1: WaitOnAddress)

namespace xi12::native
{
	std::mutex g_alloc_mutex;
	HitchTimes g_hitch;
	// (local zonecull n2) the names layer's glyph filter: 0 the sampler's, else pipeline.cpp emit_name_filter's mode
	static constexpr int kZcNameFilterDefault = 7;   // (area + sharpen 1.5: CPU-notes "Name sharpness: resampling filter")
	static const char *const kZcNameFilterNames[9] = {"off: the sampler's", "area", "area + sharpen 0.5", "Catmull-Rom", "Lanczos-2", "Lanczos-3", "area + sharpen 1", "area + sharpen 1.5", "Catmull-Rom unstretched"};
	static long long hitch_now() { LARGE_INTEGER n; QueryPerformanceCounter(&n); return n.QuadPart; }
	static double hitch_ms(long long ticks)
	{
		static const double per_tick = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1e3 / double(f.QuadPart); }();
		return double(ticks) * per_tick;
	}
	HitchScope::HitchScope(double &s) : slot(s) { if (g_hitch.on) started = hitch_now(); }
	HitchScope::~HitchScope() { if (g_hitch.on && started) slot += hitch_ms(hitch_now() - started); }
	// Called once per Present, after the present itself (`frame`: the one presented). The line is for real hitches only:
	// in VR every frame takes 8 ms or more, and a line (flushed) a frame would disturb the run it measures. Without the
	// recorder only a frame of a quarter second or more, and at most one line a second, so a slow stretch cannot flood
	// the log (the next line counts the ones left out).
	void hitch_frame_end(unsigned long long frame, FrameTimes *times)
	{
		if (frame % 30 == 0)   // (local zonecull A/B: zc-ab.off beside d3d8.dll; called once per Present in every path)
		{
			static const std::wstring ab_path = dll_dir() + L"\\zc-ab.off";
			const int off = GetFileAttributesW(ab_path.c_str()) != INVALID_FILE_ATTRIBUTES;
			if (off != zc_ab_off)
				log("zonecull: local changes %s (frame %llu)", off ? "off" : "on", frame);
			zc_ab_off = off;
			static const std::wstring occ_path = dll_dir() + L"\\zc-occ.flag";
			if (GetFileAttributesW(occ_path.c_str()) != INVALID_FILE_ATTRIBUTES) { DeleteFileW(occ_path.c_str()); zc_occ_request = 1; }
			static const std::wstring cull_path = dll_dir() + L"\\zc-cull.off";
			const int cull_off = GetFileAttributesW(cull_path.c_str()) != INVALID_FILE_ATTRIBUTES;
			if (cull_off != zc_cull_off)
				log("zonecull: occlusion culling %s (frame %llu)", cull_off ? "off" : "on", frame);
			zc_cull_off = cull_off;
			static const std::wstring move_path = dll_dir() + L"\\zc-cullmove.off";
			const int move_off = GetFileAttributesW(move_path.c_str()) != INVALID_FILE_ATTRIBUTES;
			if (move_off != zc_cullmove_off)
				log("zonecull: moving-camera culling %s (frame %llu)", move_off ? "off" : "on", frame);
			zc_cullmove_off = move_off;
			static const std::wstring orbit_path = dll_dir() + L"\\zc-orbit.flag";
			static const std::wstring fast_path = dll_dir() + L"\\zc-orbitfast.flag";
			const int orbit = GetFileAttributesW(orbit_path.c_str()) == INVALID_FILE_ATTRIBUTES ? 0 : GetFileAttributesW(fast_path.c_str()) != INVALID_FILE_ATTRIBUTES ? 3 : 1;
			if (orbit != zc_orbit)
				log("zonecull: test orbit %s (frame %llu)", orbit ? "on" : "off", frame);
			zc_orbit = orbit;
			static const std::wstring audit_path = dll_dir() + L"\\zc-audit.flag";
			if (GetFileAttributesW(audit_path.c_str()) != INVALID_FILE_ATTRIBUTES) zc_audit_request = 1;
			// (local zonecull p2: native.hpp zc_p2_off)
			static const struct { const wchar_t *file; const char *name; int bit; } p2[] = {
				{ L"\\zc-p2sun.off", "sun casters list", 1 }, { L"\\zc-p2cb.off", "constants copy", 4 },
				{ L"\\zc-p2hiz.off", "occlusion test once per piece", 32 },
				{ L"\\zc-p3sort.off", "draws grouped by piece", 512 }, { L"\\zc-p3box.off", "occlusion boxes eight corners at once", 1024 },
				{ L"\\zc-p4call.off", "covered pieces' own routine left out", 2048 },
				{ L"\\zc-p5area.off", "areas' light once a pool", 4096 },
				{ L"\\zc-p6split.off", "scenery recorded by two workers", 8192 },
				{ L"\\zc-p7ui.off", "flat pictures past Ashita", 16384 },
				{ L"\\zc-p8rec.off", "command lists on their own thread", 32768 },
				{ L"\\zc-p9skin.off", "bodies skinned together before the frame", 65536 },
				{ L"\\zc-p10same.off", "same state bound again left out", 131072 },
				{ L"\\zc-p11vis.off", "characters tested for sight every 4th frame", 262144 },
				{ L"\\zc-p12queue.off", "submissions on the lists' thread", 524288 },
				{ L"\\zc-p13sky.off", "sky round the eye one face a frame", 1048576 },
				{ L"\\zc-p14see.off", "pieces in view tested six planes at once", 2097152 },
				{ L"\\zc-p15crew.off", "casters and occlusion tests with two helping threads", 4194304 } };
			static const std::wstring p2_dir = dll_dir();
			const bool p2_all = GetFileAttributesW((p2_dir + L"\\zc-p2.off").c_str()) != INVALID_FILE_ATTRIBUTES;
			int p2_bits = 0;
			for (const auto &f : p2)
				if (p2_all || GetFileAttributesW((p2_dir + f.file).c_str()) != INVALID_FILE_ATTRIBUTES) p2_bits |= f.bit;
			for (const auto &f : p2)
				if ((p2_bits ^ zc_p2_off) & f.bit) log("zonecull: p2 %s %s (frame %llu)", f.name, (p2_bits & f.bit) ? "off" : "on", frame);
			zc_p2_off = p2_bits;
			list_thread::enable(!(p2_bits & 32768));   // (local zonecull p8)
			const int verify = GetFileAttributesW((p2_dir + L"\\zc-sunverify.flag").c_str()) != INVALID_FILE_ATTRIBUTES;
			if (verify != zc_sun_verify) log("zonecull: p2 sun verify %s (frame %llu)", verify ? "on" : "off", frame);
			zc_sun_verify = verify;
			static const std::wstring worker_path = dll_dir() + L"\\zc-worker.off";   // (local zonecull w1)
			const int worker_off = GetFileAttributesW(worker_path.c_str()) != INVALID_FILE_ATTRIBUTES;
			if (worker_off != zc_worker_off) log("zonecull: worker %s (frame %llu)", worker_off ? "off" : "on", frame);
			zc_worker_off = worker_off;
			static const std::wstring w2_path = dll_dir() + L"\\zc-w2.off", w2a_path = dll_dir() + L"\\zc-w2a.off";   // (local zonecull w2)
			const int w2a = GetFileAttributesW(w2a_path.c_str()) != INVALID_FILE_ATTRIBUTES;
			const int w2 = w2a || GetFileAttributesW(w2_path.c_str()) != INVALID_FILE_ATTRIBUTES;
			if (w2 != zc_w2_off || w2a != zc_w2a_off)
				log("zonecull: w2 scenery worker %s, texture pre-pass %s (frame %llu)", w2 ? "off" : "on", w2a ? "off" : "on", frame);
			zc_w2_off = w2;
			zc_w2a_off = w2a;
			static const std::wstring w2d_path = dll_dir() + L"\\zc-w2d.off";   // (local zonecull w2d)
			const int w2d = GetFileAttributesW(w2d_path.c_str()) != INVALID_FILE_ATTRIBUTES;
			if (w2d != zc_w2d_off) log("zonecull: w2d sun frames on the worker %s (frame %llu)", w2d ? "off" : "on", frame);
			zc_w2d_off = w2d;
			static const std::wstring proxy_path = dll_dir() + L"\\zc-proxy.off";   // (local zonecull g1)
			const int proxy = GetFileAttributesW(proxy_path.c_str()) != INVALID_FILE_ATTRIBUTES;
			if (proxy != zc_proxy_off) log("zonecull: g1 proxy depth %s (frame %llu)", proxy ? "whole" : "by parts", frame);
			zc_proxy_off = proxy;
			static const std::wstring snap_path = dll_dir() + L"\\zc-namesnap.off";   // (local zonecull n1)
			const int snap = GetFileAttributesW(snap_path.c_str()) != INVALID_FILE_ATTRIBUTES;
			if (snap != zc_namesnap_off) log("zonecull: n1 names on whole pixels %s (frame %llu)", snap ? "off" : "on", frame);
			zc_namesnap_off = snap;
			static const std::wstring frac_path = dll_dir() + L"\\zc-namesnap.frac";   // (test aid: "fx fy")
			float frac[2] = {0.f, 0.5f};
			const HANDLE ff = CreateFileW(frac_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
			if (ff != INVALID_HANDLE_VALUE) {
				char text[64] = {}; DWORD got = 0;
				if (ReadFile(ff, text, sizeof(text) - 1, &got, nullptr) && got) {
					text[got] = 0;
					char *end = nullptr;
					frac[0] = std::strtof(text, &end);
					frac[1] = end ? std::strtof(end, nullptr) : 0.f;
					for (float &f : frac) if (!(f >= 0.f && f < 1.f)) f = 0.f;   // (a bad number: 0)
				}
				CloseHandle(ff);
			}
			if (frac[0] != zc_namesnap_frac[0] || frac[1] != zc_namesnap_frac[1])
				log("zonecull: n1 names' first vertex at pixel fraction %.3f, %.3f (frame %llu)", frac[0], frac[1], frame);
			zc_namesnap_frac[0] = frac[0]; zc_namesnap_frac[1] = frac[1];
			static const std::wstring namelog_path = dll_dir() + L"\\zc-namelog.flag";
			if (GetFileAttributesW(namelog_path.c_str()) != INVALID_FILE_ATTRIBUTES) { DeleteFileW(namelog_path.c_str()); zc_namelog_request = 1; }
			static const std::wstring many_path = dll_dir() + L"\\zc-namelog.many";
			if (GetFileAttributesW(many_path.c_str()) != INVALID_FILE_ATTRIBUTES) { DeleteFileW(many_path.c_str()); zc_namelog_request = 2; }
			static const std::wstring nohyst_path = dll_dir() + L"\\zc-namesnap.nohyst";
			const int nohyst = GetFileAttributesW(nohyst_path.c_str()) != INVALID_FILE_ATTRIBUTES;
			if (nohyst != zc_namesnap_nohyst) log("zonecull: n1 names keep last frame's pixel %s (frame %llu)", nohyst ? "off" : "on", frame);
			zc_namesnap_nohyst = nohyst;
			static const std::wstring nf_path = dll_dir() + L"\\zc-namefilter.off";   // (local zonecull n2)
			static const std::wstring nfm_path = dll_dir() + L"\\zc-namefilter.mode";   // (test aid: one digit)
			int nf = kZcNameFilterDefault;
			const HANDLE mf = CreateFileW(nfm_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
			if (mf != INVALID_HANDLE_VALUE) {
				char text[8] = {}; DWORD got = 0;
				if (ReadFile(mf, text, sizeof(text) - 1, &got, nullptr) && got && text[0] >= '1' && text[0] <= '8') nf = text[0] - '0';
				CloseHandle(mf);
			}
			if (GetFileAttributesW(nf_path.c_str()) != INVALID_FILE_ATTRIBUTES) nf = 0;
			if (nf != zc_namefilter_mode) log("zonecull: n2 names filter %d (%s) (frame %llu)", nf, kZcNameFilterNames[nf], frame);
			zc_namefilter_mode = nf;
			static const std::wstring fd_path = dll_dir() + L"\\zc-fontdump.flag";
			if (GetFileAttributesW(fd_path.c_str()) != INVALID_FILE_ATTRIBUTES) { DeleteFileW(fd_path.c_str()); zc_fontdump_request = 1; }
			static const std::wstring gd_path = dll_dir() + L"\\zc-glowdepth.off";   // (local zonecull glowdepth)
			const int gd = GetFileAttributesW(gd_path.c_str()) != INVALID_FILE_ATTRIBUTES;
			if (gd != zc_glowdepth_off) log("zonecull: glowdepth glow cards' depth %s (frame %llu)", gd ? "kept (off)" : "dropped (on)", frame);
			zc_glowdepth_off = gd;
			if (zc_summary_due(6)) log("zonecull: glowdepth: %llu added effect draws written without depth (%s)", zc_glowdepth_draws, zc_glowdepth_off > 0 ? "off" : "on");
			static const std::wstring gl_path = dll_dir() + L"\\zc-glowlog.flag";
			if (GetFileAttributesW(gl_path.c_str()) != INVALID_FILE_ATTRIBUTES) {
				zc_glowlog_request = 1;
				const HANDLE gf = CreateFileW(gl_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
				if (gf != INVALID_HANDLE_VALUE) { char c = 0; DWORD got = 0; if (ReadFile(gf, &c, 1, &got, nullptr) && got && (c == '2' || c == '3')) zc_glowlog_request = c - '0'; CloseHandle(gf); }
				DeleteFileW(gl_path.c_str());
			}
			// (local zonecull weather) wet surfaces' switch, the weather log, a forced weather id (test aid)
			static const std::wstring ww_path = dll_dir() + L"\\zc-weather-wet.off", wl_path = dll_dir() + L"\\zc-weather-log.flag",
				wf_path = dll_dir() + L"\\zc-weather-force.txt";
			const int ww = GetFileAttributesW(ww_path.c_str()) != INVALID_FILE_ATTRIBUTES, wl = GetFileAttributesW(wl_path.c_str()) != INVALID_FILE_ATTRIBUTES;
			if (ww != zc_weather_wet_off) log("zonecull: weather wet surfaces %s (frame %llu)", ww ? "off" : "on", frame);
			if (wl != zc_weather_log) log("zonecull: weather log %s (frame %llu)", wl ? "on" : "off", frame);
			zc_weather_wet_off = ww; zc_weather_log = wl;
			{	// (step 2) the falling weather's parts
				static const std::wstring files[11] = {dll_dir() + L"\\zc-weather-rain.off", dll_dir() + L"\\zc-weather-snow.off", dll_dir() + L"\\zc-weather-flash.off",
					dll_dir() + L"\\zc-weather-bolt.off", dll_dir() + L"\\zc-weather-curtain.off", dll_dir() + L"\\zc-weather-ripples.off",
					dll_dir() + L"\\zc-weather-fog.off", dll_dir() + L"\\zc-weather-hidegame.off", dll_dir() + L"\\zc-weather-dust.flag",
					dll_dir() + L"\\zc-weather-wind.off", dll_dir() + L"\\zc-weather-body.off"};
				// (all at first, then one each time round: a change is seen within 300 frames, and a look costs one file's asking)
				static unsigned next = 11;
				static bool said = false;
				unsigned parts = zc_weather_parts;
				for (unsigned i = next == 11 ? 0 : next; i < (next == 11 ? 11 : next + 1); ++i)
					parts = GetFileAttributesW(files[i].c_str()) != INVALID_FILE_ATTRIBUTES ? parts | 1u << i : parts & ~(1u << i);
				next = next >= 10 ? 0 : next + 1;
				if (parts != zc_weather_parts || !said) said = true, log("zonecull: weather parts: rain %s, snow %s, flash %s, bolt %s, curtain %s, ripples %s, fog %s, the game's own %s, lying snow %s, wind %s, characters %s (frame %llu)",
					parts & ZcRainOff ? "off" : "on", parts & ZcSnowOff ? "off" : "on", parts & ZcFlashOff ? "off" : "on", parts & ZcBoltOff ? "off" : "on",
					parts & ZcCurtainOff ? "off" : "on", parts & ZcRipplesOff ? "off" : "on", parts & ZcFogOff ? "off" : "on",
					parts & ZcHideGameOff ? "left on" : "hidden under ours", parts & ZcDustOn ? "on" : "off", parts & ZcWindOff ? "off" : "on", parts & ZcBodyOff ? "clean" : "weathered", frame);
				zc_weather_parts = parts;
			}
			int wf = -1;
			const HANDLE wfh = CreateFileW(wf_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
			if (wfh != INVALID_HANDLE_VALUE) {
				char text[16] = {}; DWORD got = 0;
				if (ReadFile(wfh, text, sizeof(text) - 1, &got, nullptr) && got) {
					text[got] = 0;
					char *end = nullptr;
					const long id = std::strtol(text, &end, 10);
					if (end != text && id >= 0 && id <= 19) wf = int(id);
				}
				CloseHandle(wfh);
			}
			if (wf != zc_weather_force) {
				if (wf >= 0) log("zonecull: weather forced to %d (%s) (frame %llu)", wf, weather_name(wf), frame);
				else log("zonecull: weather not forced: the game's (frame %llu)", frame);
			}
			zc_weather_force = wf;
		}
		if (!g_hitch.on) return;
		const auto now = hitch_now();
		const double total = g_hitch.last ? hitch_ms(now - g_hitch.last) : 0;
		long long logged = g_hitch.logged; unsigned unlogged = g_hitch.unlogged;
		if (total >= (times ? 8 : 250) && total >= 1.75 * g_hitch.typical) {
			if (!times && logged && hitch_ms(now - logged) < 1000)
				++unlogged;
			else {
				log("native: long frame %llu: %.1f ms (typical %.1f); ours: snapshot %.1f (registry %.1f), scenery %.1f, present %.1f, texture uploads %.1f (%u), texture creates %.1f (%u), buffer creates %.1f (%u), lamps %.1f (%u memory queries), waits for the GPU %.1f, the frame cap %.1f; %u more long frames since the last line",
					frame, total, g_hitch.typical, g_hitch.snapshot, g_hitch.registry, g_hitch.scenery, g_hitch.present, g_hitch.texture_upload, g_hitch.uploads,
					g_hitch.texture_create, g_hitch.textures, g_hitch.buffer_create, g_hitch.buffers, g_hitch.lamps, g_hitch.queries, g_hitch.wait, g_hitch.throttle, unlogged);
				logged = now; unlogged = 0;
			}
		}
		const auto &h = g_hitch;
		if (times)
			times->ours(frame, {float(h.snapshot), float(h.registry), float(h.scenery), float(h.present),
				float(h.texture_upload + h.texture_create + h.buffer_create), float(h.wait), float(h.throttle), true});
		HitchTimes next;
		next.on = true; next.last = now; next.logged = logged; next.unlogged = unlogged;
		// (fed at most twice itself: one long frame, a zone change say, would hide the hitches after it)
		next.typical = h.typical ? h.typical + ((total < 2 * h.typical ? total : 2 * h.typical) - h.typical) / 64 : total;
		g_hitch = next;
	}

	template <class T> static void safe_release(T *&p) { if (p) { p->Release(); p = nullptr; } }

	// ---- (local zonecull w1) the present thread -------------------------------------------------------------------
	int zc_worker_off = 0;
	int zc_w2_off = 0, zc_w2a_off = 0;   // (local zonecull w2)
	int zc_w2d_off = 0;   // (local zonecull w2d)
	int zc_proxy_off = -1;   // (local zonecull g1; -1 until first read, so the first read logs)
	int zc_namesnap_off = -1, zc_namelog_request = 0;   // (local zonecull n1; -1 until first read)
	float zc_namesnap_frac[2] = {0.f, 0.5f};   // (the first quad's left edge on a pixel edge, its middle row on a pixel centre)
	int zc_namesnap_nohyst = 0;
	int zc_namefilter_mode = -1, zc_fontdump_request = 0;
	int zc_glowdepth_off = -1, zc_glowlog_request = 0;
	int zc_weather_wet_off = -1, zc_weather_log = -1, zc_weather_force = -2;   // (local zonecull weather; -1/-2 until first read, so the first read logs)
	unsigned zc_weather_parts = 0;
	unsigned long long zc_glowdepth_draws = 0;   // (local zonecull glowdepth; -1 until first read, so the first read logs)
	bool zc_summary_due(unsigned site)   // (local zonecull n1: the periodic diagnostics at most once in 5 minutes a site)
	{
		static ULONGLONG last[8] = {};
		if (site >= 8) return false;
		const ULONGLONG now = GetTickCount64();
		if (!last[site]) { last[site] = now; return false; }   // (the first summary 5 minutes in)
		if (now - last[site] < 300000) return false;
		last[site] = now;
		return true;
	}

	DWORD WINAPI Renderer::present_thread_main(void *self)
	{
		Renderer &r = *static_cast<Renderer *>(self);
		LONG seen = r.pt_done_;
		for (;;)
		{
			LONG now;
			while ((now = r.pt_seq_) == seen)
				WaitOnAddress(&r.pt_seq_, &seen, sizeof(LONG), INFINITE);
			if (r.pt_quit_)
				break;   // (counted out below)
			PresentJob &j = r.pjob_;
			list_thread::passed(j.after);   // (the frame's lists on the queue first)
			j.q_begin = FrameTimes::qpc_now();
			j.hr = j.swap->Present(j.sync, j.flags);
			j.q_end = FrameTimes::qpc_now();
			seen = now;
			InterlockedExchange(&r.pt_done_, now);
			WakeByAddressSingle(const_cast<LONG *>(&r.pt_done_));
		}
		thread_left(r.pt_left_);
		return 0;
	}

	void Renderer::present_gate()
	{
		if (!pt_posted_)
			return;
		const LONG target = pt_seq_;
		LONG d = pt_done_;
		if (d != target)
		{
			const long long t0 = hitch_now();
			while ((d = pt_done_) != target)
				if (!WaitOnAddress(&pt_done_, &d, sizeof(LONG), 200) && pt_done_ != target && WaitForSingleObject(pt_thread_, 0) == WAIT_OBJECT_0)
				{   // (the process is ending and took the thread with it)
					pjob_.hr = S_OK;
					pt_done_ = target;
				}
			const double ms = hitch_ms(hitch_now() - t0);
			++stats_gate_waits;
			stats_gate_ms += ms;
			if (frame_times) frame_times->gate(ms);
		}
		pt_posted_ = false;
		if (frame_times) frame_times->present_qpc(pjob_.frame, pjob_.q_begin, pjob_.q_end);
		present_finish(pjob_.hr);
	}

	void Renderer::present_finish(HRESULT hr)
	{
		static int failures = 0;
		if (FAILED(hr) && !lost_ && failures++ < 10)   // (a lost device is said once, in check_removed)
			log("native: Present failed 0x%08X", hr);
		check_removed(hr, "Present");
	}

	void Renderer::present_thread_stop()
	{
		present_gate();
		if (!pt_thread_)
			return;
		pt_quit_ = 1;
		InterlockedIncrement(&pt_seq_);
		WakeByAddressSingle(const_cast<LONG *>(&pt_seq_));
		thread_end(pt_thread_, pt_left_, 5000);
		pt_left_ = 0;
		pt_done_ = pt_seq_;   // (a new thread starts from here)
		pt_quit_ = 0;
		log("zonecull: present thread stopped (%llu gate waits, %.1f ms in all)", static_cast<unsigned long long>(stats_gate_waits), stats_gate_ms);
	}

	static constexpr UINT64 kDynPage = 4u << 20;   // dynamic buffers' pages (dyn_alloc)

	UINT DescriptorHeapCpu::alloc()
	{
		std::lock_guard<std::mutex> lock(g_alloc_mutex);
		if (!free_list.empty())
		{
			const UINT i = free_list.back();
			free_list.pop_back();
			if (i < version.size())
				++version[i];
			return i;
		}
		if (next < capacity)
		{
			if (next < version.size())
				++version[next];
			return next++;
		}
		if (!full_said)
		{
			full_said = true;
			log("native: a table of %u views is full: new ones are left out", capacity);
		}
		return UINT(-1);
	}

	void DescriptorHeapCpu::release(UINT i)
	{
		if (i == UINT(-1))
			return;
		std::lock_guard<std::mutex> lock(g_alloc_mutex);
		if (i < version.size())
			++version[i];
		if (heap)   // (none: the device is released, its tables with it)
			free_list.push_back(i);
	}

	static bool make_cpu_heap(ID3D12Device *dev, DescriptorHeapCpu &h, D3D12_DESCRIPTOR_HEAP_TYPE type, UINT n)
	{
		D3D12_DESCRIPTOR_HEAP_DESC d = {};
		d.Type = type;
		d.NumDescriptors = n + 1;   // one spare, for DescriptorHeapCpu::at
		if (FAILED(dev->CreateDescriptorHeap(&d, IID_PPV_ARGS(&h.heap))))
			return false;
		h.inc = dev->GetDescriptorHandleIncrementSize(type);
		h.capacity = n;
		h.version.assign(n + 1, 0);
		return true;
	}

	// An upload buffer of `bytes`, mapped for as long as it lives. One that cannot be mapped (the 32-bit game out of
	// address space) is let go: kept with a null address, its pieces would be handed out as addresses near zero.
	static ID3D12Resource *mapped_upload(ID3D12Device *dev, UINT64 bytes, uint8_t *&cpu)
	{
		D3D12_HEAP_PROPERTIES hp = {};
		hp.Type = D3D12_HEAP_TYPE_UPLOAD;
		D3D12_RESOURCE_DESC rd = {};
		rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		rd.Width = bytes;
		rd.Height = 1;
		rd.DepthOrArraySize = 1;
		rd.MipLevels = 1;
		rd.SampleDesc.Count = 1;
		rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		ID3D12Resource *r = nullptr;
		cpu = nullptr;
		if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&r))))
			return nullptr;
		if (FAILED(r->Map(0, nullptr, reinterpret_cast<void **>(&cpu))) || !cpu)
		{
			r->Release();
			cpu = nullptr;
			return nullptr;
		}
		return r;
	}

	bool Renderer::init(HWND w, UINT wd, UINT ht, bool vsync)
	{
		hwnd = w;
		width = wd;
		height = ht;
		sync_interval = vsync ? 1 : 0;
		g_hitch.on = true;   // the long-frame line, always (native.hpp)
		if (cfg_int("native.frame_times", 0)) {
			frame_times = std::make_unique<FrameTimes>(dll_dir());
			look_link.times(true);   // the helper's per-pass timestamps too (look-times.csv)
			frame_times->relay(&look_link.relay());   // (zonecull timeline)
		}
		// AMD's frame generation version, e.g. "3.1" (default "auto": AMD's loader picks; on a Radeon RX 9000 its newest).
		if (const std::string fg = cfg("native.fsr_framegen", "auto"); fg != "auto" && !fg.empty() && fg.size() < 16)
		{
			look_link.fsr_framegen(std::wstring(fg.begin(), fg.end()));
			log("native: AMD's frame generation asked for version %s (native.fsr_framegen)", fg.c_str());
		}
		// Readback waits poll the fence this long before sleeping on the event: FFXI's probe readbacks are short GPU
		// round trips, and the event's wake-up latency cost ~12% FPS in a crowd.
		spin_us = cfg_int("native.readback_spin_us", 2000);
		if (cfg_int("d3d12_debug"))
		{
			ID3D12Debug *dbg = nullptr;
			if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dbg))))
			{
				dbg->EnableDebugLayer();
				dbg->Release();
				log("native: D3D12 debug layer on");
			}
		}
		// The black box for a hung graphics card (D3D12's DRED): each list's progress and the memory a fault hit, written to
		// the log when the device is lost (dred_report). Costs a little each command, so only when asked.
		if (cfg_int("dred"))
		{
			ID3D12DeviceRemovedExtendedDataSettings *dred = nullptr;
			if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dred))))
			{
				dred->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
				dred->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
				dred->Release();
				log("native: DRED on (each list's progress and a fault's memory, for a lost device)");
			}
		}
		IDXGIFactory5 *factory = nullptr;
		if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
			return false;
		// Restrict this switch to isolated diagnostic builds; normal selection is unchanged.
#ifdef XI12_SCENE_DEBUG
		const UINT probe_vendor = UINT(cfg_int("native.m4_probe_adapter_vendor", 0));
#else
		const UINT probe_vendor = 0;
#endif
		std::vector<IDXGIAdapter1 *> adapters;
		std::vector<Card> cards;
		IDXGIAdapter1 *listed = nullptr;
		for (UINT i = 0; SUCCEEDED(factory->EnumAdapters1(i, &listed)); ++i)
		{
			Card c = {};
			listed->GetDesc1(&c.desc);
			c.display_only = display_only(c.desc.AdapterLuid);
			if (c.display_only)
				log("native: graphics card %u, %ls, is a virtual display's copy: left out", i, c.desc.Description);
			adapters.push_back(listed);
			cards.push_back(c);
		}
		rank_cards(factory, cards);
		for (size_t i = 0; cards.size() > 1 && i < cards.size(); ++i)
			log("native: graphics card %u: %ls, %llu MB as a 32-bit program is told, Windows' order %d", unsigned(i), cards[i].desc.Description,
				static_cast<unsigned long long>(cards[i].desc.DedicatedVideoMemory >> 20), int(cards[i].rank));   // (-1: not said)
		// A card Direct3D 12 does not start on (an old second card with more memory, say) is left out and the next one tried,
		// until none is left. None to choose at all: whatever Windows takes by itself.
		int pick = choose_card(cards, probe_vendor);
#ifdef XI12_SCENE_DEBUG
		if (cfg_int("native.test_warp", 0))   // the device test on Windows' software card, which no player's build picks
			for (size_t i = 0; i < cards.size(); ++i)
				if (cards[i].desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) pick = int(i);
#endif
		HRESULT hr = E_FAIL;
		while (pick >= 0 || !probe_vendor)
		{
			hr = D3D12CreateDevice(pick < 0 ? nullptr : adapters[pick], D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev));
			if (SUCCEEDED(hr) || pick < 0)
				break;
			cards[pick].failed = true;
			const int next = choose_card(cards, probe_vendor);
			if (next < 0)
				break;
			log("native: Direct3D 12 did not start on %ls (0x%08X): trying the next graphics card", cards[pick].desc.Description, hr);
			pick = next;
		}
		IDXGIAdapter1 *chosen = pick < 0 ? nullptr : adapters[pick];
		for (IDXGIAdapter1 *a : adapters)
			if (a != chosen)
				a->Release();
		if (probe_vendor && !chosen) { log("native: m4 probe adapter vendor %04x unavailable", probe_vendor); factory->Release(); return false; }
		if (chosen)
		{
			DXGI_ADAPTER_DESC1 d = {};
			chosen->GetDesc1(&d);
			log("native: D3D12 device on %ls -> 0x%08X", d.Description, hr);
			char name[256] = {};
			WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, name, sizeof name - 1, nullptr, nullptr);
			card = name;
			LARGE_INTEGER driver = {};
			if (SUCCEEDED(chosen->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver)))
			{
				const unsigned c = HIWORD(driver.LowPart), e = LOWORD(driver.LowPart), nv = c % 10 * 10000 + e;   // (NVIDIA's own number is the last five digits)
				char text[80];
				snprintf(text, sizeof text, ", driver %u.%u.%u.%u", HIWORD(driver.HighPart), LOWORD(driver.HighPart), c, e);
				card += text;
				if (d.VendorId == 0x10DE) { snprintf(text, sizeof text, " (%u.%02u)", nv / 100, nv % 100); card += text; }
			}
			log("native: %s; %s", card.c_str(), panel::system_name().c_str());
			chosen->QueryInterface(IID_PPV_ARGS(&adapter));
		}
		safe_release(chosen);
		if (dev && cfg_int("d3d12_debug") && SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&info_))))
		{
			info_->SetMessageCountLimit(4096);
			// FFXI clears to changing fog colors; no creation-time optimized color can match them all.
			// Exclude only that expected performance warning, retaining all correctness and other messages.
			D3D12_MESSAGE_ID dynamic_clear = D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE;
			D3D12_INFO_QUEUE_FILTER filter{};
			filter.DenyList.NumIDs = 1; filter.DenyList.pIDList = &dynamic_clear;
			info_->AddStorageFilterEntries(&filter);
			log("native: D3D12 debug excludes color-clear performance warning 820 (changing native fog clear); other messages retained");

			info_->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, FALSE);
			info_->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, FALSE);
			info_->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_WARNING, FALSE);
		}
		if (FAILED(hr))
		{
			if (pick < 0)
				log("native: XIris cannot start: Windows lists no graphics card it can draw with, and Direct3D 12 did not start without one (0x%08X)", hr);
			else
				log("native: XIris cannot start: Direct3D 12 did not start (0x%08X). The graphics card or its driver most likely does not offer it; "
					"a newer driver may help", hr);
			factory->Release();
			return false;
		}
		D3D12_COMMAND_QUEUE_DESC qd = {};
		qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
		bool made = SUCCEEDED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue))) && SUCCEEDED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)));
		if (made && frame_times) frame_times->gpu_init(dev, queue);
		event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		const auto closed_list = [&](ID3D12CommandAllocator *(&allocators)[kAllocators], ID3D12GraphicsCommandList *&l) {
			for (auto &a : allocators)
				made = made && SUCCEEDED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)));
			made = made && SUCCEEDED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators[0], nullptr, IID_PPV_ARGS(&l))) && SUCCEEDED(l->Close());
			if (made) list_thread::wrap(l);   // (local zonecull p8)
		};
		closed_list(alloc_, list);
		closed_list(eye_alloc_, eye_list_);
		closed_list(pre_alloc_, pre_list_);
		if (!made)
		{
			log("native: the device's queue and command lists could not be made");
			factory->Release();
			return false;
		}

		// swapchain
		BOOL allow_tearing = FALSE;
		factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow_tearing, sizeof(allow_tearing));
		tearing = allow_tearing != FALSE;
		DXGI_SWAP_CHAIN_DESC1 sd = {};
		sd.Width = width;
		sd.Height = height;
		sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		sd.SampleDesc.Count = 1;
		sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
		sd.BufferCount = 3;
		sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
		sd.Flags = tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
		IDXGISwapChain1 *s1 = nullptr;
		hr = factory->CreateSwapChainForHwnd(queue, hwnd, &sd, nullptr, nullptr, &s1);
		if (SUCCEEDED(hr))
		{
			factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
			s1->QueryInterface(IID_PPV_ARGS(&swap));
			s1->Release();
		}
		factory->Release();
		log("native: swapchain %ux%u on hwnd %p -> 0x%08X (tearing %d, vsync %d)", width, height, hwnd, hr, tearing, vsync);
		driver_keys::direct();   // the drivers are loaded by now
		if (!swap)
			return false;

		// upload ring
		ring_size_ = UINT64(cfg_int("native.upload_mb", 96)) << 20;
		ring_ = mapped_upload(dev, ring_size_, ring_cpu_);
		if (!ring_)
		{
			log("native: no memory for the %llu MB upload ring", static_cast<unsigned long long>(ring_size_ >> 20));
			return false;
		}

		// descriptor heaps
		D3D12_DESCRIPTOR_HEAP_DESC gd = {};
		gd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
		gd.NumDescriptors = 262144;
		srv_cap_ = 262144 - 32768 - 2 * 16384;   // the ring; then 16384 for each scenery worker (local zonecull w2, zc_rec_srv_table);
		kept_base_ = 262144 - 32768;          // the last 32768 places hold kept tables (gpu_srv_table_kept)
		kept_cap_ = 32768;
		gd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
		D3D12_DESCRIPTOR_HEAP_DESC sampler_heap = gd;
		sampler_heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
		sampler_heap.NumDescriptors = 2048;
		if (!make_cpu_heap(dev, srv_cpu, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 65536) || !make_cpu_heap(dev, rtv_cpu, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 4096) ||
			!make_cpu_heap(dev, dsv_cpu, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1024) ||
			FAILED(dev->CreateDescriptorHeap(&gd, IID_PPV_ARGS(&srv_gpu))) || FAILED(dev->CreateDescriptorHeap(&sampler_heap, IID_PPV_ARGS(&sampler_gpu))))
		{
			log("native: the device's view tables could not be made");
			return false;
		}
		srv_inc_ = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
		smp_inc_ = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
		srv_cpu_start_ = srv_cpu.heap->GetCPUDescriptorHandleForHeapStart().ptr;
		srv_gpu_cpu_start_ = srv_gpu->GetCPUDescriptorHandleForHeapStart().ptr;
		srv_gpu_gpu_start_ = srv_gpu->GetGPUDescriptorHandleForHeapStart().ptr;

		// null SRVs for unbound stages
		D3D12_SHADER_RESOURCE_VIEW_DESC nd = {};
		nd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		nd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		nd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		nd.Texture2D.MipLevels = 1;
		null_srv_2d = srv_cpu.at(srv_cpu.alloc());
		dev->CreateShaderResourceView(nullptr, &nd, null_srv_2d);
		nd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
		nd.TextureCube.MipLevels = 1;
		null_srv_cube = srv_cpu.at(srv_cpu.alloc());
		dev->CreateShaderResourceView(nullptr, &nd, null_srv_cube);

		// root signature: b0 VS constants, b1 PS constants, b2 PS common, b3 VS common, t0-t7, s0-s3
		D3D12_DESCRIPTOR_RANGE ranges[2] = {};
		ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
		ranges[0].NumDescriptors = 8;
		ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
		ranges[1].NumDescriptors = 4;
		D3D12_ROOT_PARAMETER p[12] = {};
		for (int i = 0; i < 4; ++i)
		{
			p[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
			p[i].Descriptor.ShaderRegister = i;
			// b0 (the fixed-function constants) also to the pixel shader: a character's per-pixel light (FFVS_SUN_PIXEL)
			p[i].ShaderVisibility = i == 0 ? D3D12_SHADER_VISIBILITY_ALL : (i == 1 || i == 2) ? D3D12_SHADER_VISIBILITY_PIXEL : D3D12_SHADER_VISIBILITY_VERTEX;
		}
		p[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		p[4].DescriptorTable.NumDescriptorRanges = 1;
		p[4].DescriptorTable.pDescriptorRanges = &ranges[0];
		p[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
		p[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		p[5].DescriptorTable.NumDescriptorRanges = 1;
		p[5].DescriptorTable.pDescriptorRanges = &ranges[1];
		p[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
		D3D12_ROOT_SIGNATURE_DESC rsd = {};
		rsd.NumParameters = 6;
        if (cfg_int("native.vr_stereo",0) && (cfg_int("native.vr_glow_consumer",1) || cfg_int("native.vr_flare_visibility",1))) {
            glow_root = rsd.NumParameters++;
            p[glow_root] = {};
            p[glow_root].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
            p[glow_root].Descriptor.ShaderRegister = 10;
            p[glow_root].ShaderVisibility = cfg_int("native.vr_flare_visibility",1) ? D3D12_SHADER_VISIBILITY_ALL : D3D12_SHADER_VISIBILITY_PIXEL;
        }
		// Bounce light: the light meters for the vertex shader of the game's
		// own lit draws (characters, its see-through scenery layers): constants, the two pictures, a linear clamped sampler.
		D3D12_DESCRIPTOR_RANGE bounce_pictures{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 11, 0, 0};
		bounce_root = rsd.NumParameters;
		rsd.NumParameters += 2;
		p[bounce_root] = {};
		p[bounce_root].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
		p[bounce_root].Descriptor.ShaderRegister = 4;
		p[bounce_root].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
		p[bounce_root + 1] = {};
		p[bounce_root + 1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		p[bounce_root + 1].DescriptorTable = {1, &bounce_pictures};
		p[bounce_root + 1].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
		D3D12_STATIC_SAMPLER_DESC meters{};
		meters.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
		meters.AddressU = meters.AddressV = meters.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		meters.MaxAnisotropy = 1;
		meters.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
		meters.MaxLOD = D3D12_FLOAT32_MAX;
		meters.ShaderRegister = 5;
		meters.ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
		rsd.pParameters = p;
		rsd.NumStaticSamplers = 1;
		rsd.pStaticSamplers = &meters;
		rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
		ID3DBlob *blob = nullptr, *err = nullptr;
		hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err);
		if (SUCCEEDED(hr))
			hr = dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root));
		else
			log("native: root signature: %s", err ? static_cast<const char *>(err->GetBufferPointer()) : "?");
		safe_release(blob);
		safe_release(err);
		return root != nullptr;
	}

	uint64_t Renderer::gpu_bytes()
	{
		DXGI_QUERY_VIDEO_MEMORY_INFO mi = {};
		if (adapter && SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mi)))
			return mi.CurrentUsage;
		return 0;
	}

	void Renderer::drain_debug_messages()
	{
		if (!info_)
			return;
		const UINT64 n = info_->GetNumStoredMessages();
		for (UINT64 i = 0; i < n; ++i)
		{
			SIZE_T len = 0;
			if (FAILED(info_->GetMessage(i, nullptr, &len)) || !len)
				continue;
			std::vector<uint8_t> buf(len);
			auto *m = reinterpret_cast<D3D12_MESSAGE *>(buf.data());
			if (FAILED(info_->GetMessage(i, m, &len)))
				continue;
			// Each distinct message is logged a few times, then only counted (same message every draw floods the log).
			static std::unordered_map<int, int> seen;
			const int count = ++seen[m->ID];
			if (count <= 3)
				log("native: d3d12 debug [sev %d, id %d, frame %llu]: %.*s", m->Severity, m->ID, static_cast<unsigned long long>(frame),
					static_cast<int>(m->DescriptionByteLength), m->pDescription);
			else if (count == 4)
				log("native: d3d12 debug id %d repeats; not logging it again", m->ID);
		}
		info_->ClearStoredMessages();
	}

	void Renderer::check_removed(HRESULT hr, const char *where)
	{
		if (hr != DXGI_ERROR_DEVICE_REMOVED && hr != DXGI_ERROR_DEVICE_RESET && hr != DXGI_ERROR_DEVICE_HUNG)
			return;
		if (lost_)
			return;
		lost_ = true;
		log("native: device lost at %s (0x%08X), reason 0x%08X, frame %llu", where, hr, dev ? dev->GetDeviceRemovedReason() : 0,
			static_cast<unsigned long long>(frame));
		log("native: the graphics card stopped this game's drawing, and XIris sends it nothing more. The game keeps running: "
			"close it with /shutdown and start it again");
		for (const auto &line : left_models().loss_report(left_models_clock()))   // (issue 46)
			log("%s", line.c_str());
		crash_record::log_loaded_files();
		drain_debug_messages();
		dred_report();
	}

	// With `dred = 1` (device creation): the lists the graphics card had not finished, the steps around where each stopped
	// (D3D12_AUTO_BREADCRUMB_OP numbers), and the memory a page fault hit, live or lately freed.
	void Renderer::dred_report()
	{
		ID3D12DeviceRemovedExtendedData *d = nullptr;
		if (!dev || FAILED(dev->QueryInterface(IID_PPV_ARGS(&d))))
			return;
		D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT crumbs{};
		if (SUCCEEDED(d->GetAutoBreadcrumbsOutput(&crumbs)))
		{
			unsigned lists = 0;
			for (auto *n = crumbs.pHeadAutoBreadcrumbNode; n && lists < 16; n = n->pNext)
			{
				const UINT done = n->pLastBreadcrumbValue ? *n->pLastBreadcrumbValue : 0;
				if (done >= n->BreadcrumbCount)
					continue;
				++lists;
				log("native: DRED: list %p '%ls' on queue '%ls': %u of %u steps done", static_cast<void *>(n->pCommandList),
					n->pCommandListDebugNameW ? n->pCommandListDebugNameW : L"", n->pCommandQueueDebugNameW ? n->pCommandQueueDebugNameW : L"",
					done, n->BreadcrumbCount);
				char steps[512];
				int at = 0;
				for (UINT i = done > 8 ? done - 8 : 0; i < n->BreadcrumbCount && i < done + 8 && at < 480; ++i)
					at += snprintf(steps + at, sizeof steps - at, i == done ? " [%d]" : " %d", int(n->pCommandHistory[i]));
				log("native: DRED:   steps %u on:%s", done > 8 ? done - 8 : 0, steps);
			}
			log("native: DRED: %u lists unfinished", lists);
		}
		D3D12_DRED_PAGE_FAULT_OUTPUT fault{};
		if (SUCCEEDED(d->GetPageFaultAllocationOutput(&fault)))
		{
			log("native: DRED: page fault at 0x%llx", static_cast<unsigned long long>(fault.PageFaultVA));
			unsigned shown = 0;
			for (auto *a = fault.pHeadExistingAllocationNode; a && shown < 16; a = a->pNext, ++shown)
				log("native: DRED:   live there: '%ls' (type %d)", a->ObjectNameW ? a->ObjectNameW : L"", int(a->AllocationType));
			for (auto *a = fault.pHeadRecentFreedAllocationNode; a && shown < 32; a = a->pNext, ++shown)
				log("native: DRED:   freed there lately: '%ls' (type %d)", a->ObjectNameW ? a->ObjectNameW : L"", int(a->AllocationType));
		}
		d->Release();
	}

	uint64_t Renderer::completed() { return fence_->GetCompletedValue(); }

	void Renderer::wait(uint64_t value, bool spin, double &into)
	{
		if (!value || fence_->GetCompletedValue() >= value)
			return;
		HitchScope hitch(into);   // (the recorder on: the time this wait took)
		FrameCost::Wait cost(frame_cost);
		if (spin && spin_us > 0)
		{
			// Short GPU round trips (readbacks): polling avoids the event's wake-up latency.
			static LARGE_INTEGER qf = {};
			if (!qf.QuadPart)
				QueryPerformanceFrequency(&qf);
			LARGE_INTEGER t0, now;
			QueryPerformanceCounter(&t0);
			const LONGLONG limit = qf.QuadPart * spin_us / 1000000;
			do
			{
				YieldProcessor();
				if (fence_->GetCompletedValue() >= value)
					return;
				QueryPerformanceCounter(&now);
			} while (now.QuadPart - t0.QuadPart < limit);
		}
		list_thread::before_sleep();
		LookLink::wait(&look_link, fence_, event_, value);
	}

	bool Renderer::hand_off(look::Slot &slot)
	{
		if (frame_times) frame_times->gpu_mark(last_list(), FrameTimes::InputsReady);
		if (frame_times) frame_times->cpu_handoff_submit();
		submit();   // the inputs' copies
		++handoffs_;
		return look_link.hand_off(list_thread::queue(queue), slot, fence_value + 1);
	}

	void Renderer::let_go_wait(bool abandon)
	{
		if (abandon && !letting_go_.empty())   // (never destroyed: a future of std::async waits for its thread as it goes)
			new std::vector<std::future<void>>(std::move(letting_go_));
		letting_go_.clear();   // (each waits for its thread as it goes)
	}

	void Renderer::shutdown(bool keep_device)
	{
		if (closed_)
			return;
		std::vector<ID3D12Resource *> memory;   // upload memory: mapped
		{
			std::lock_guard<std::mutex> lock(lists_mutex_);
			std::lock_guard<std::mutex> arena_lock(arena_mutex_);
			closed_ = true;
			for (auto &r : releases_)
				r.second->Release();
			releases_.clear();
			// (a slice larger than a page is a buffer of its own; one a buffer of the game still has goes with that: dyn_free)
			for (auto &[size, slices] : dyn_free_)
				if (size > kDynPage)
					for (auto &s : slices)
						memory.push_back(s.second.res);
			dyn_free_.clear();
			for (DynPage &p : dyn_pages_)
				memory.push_back(p.res);
			dyn_pages_.clear();
			arena_frees_.clear();
			for (ArenaBlock &b : arena_)
				safe_release(b.res);
			arena_.clear();
		}
		if (ring_)
			memory.push_back(ring_);
		ring_ = nullptr;
		ring_cpu_ = nullptr;
		ring_size_ = 0;   // (upload: no room for anything)
		for (ID3D12Resource *r : memory)
		{
			r->Unmap(0, nullptr);
			r->Release();
		}
		frame_times.reset();
		frame_cost = FrameCost{};
		for (ID3D12Fence *f : signal_after_)
			f->Release();
		signal_after_.clear();
		eye_refs_.clear();
		pre_blocks_.clear();
		eye_owned_[0] = eye_owned_[1] = nullptr;
		safe_release(list);
		safe_release(eye_list_);
		safe_release(pre_list_);
		// (local zonecull w2, p8, p9: the scenery workers' spare list; the parked and the job's lists went with the last submission)
		safe_release(zc_spare_);
		zc_parked_ = zc_l2_ = zc_l3_ = nullptr;
		zc_skins.clear();
		zc_skin_copies.clear();
		kept_tables_.clear();
		for (auto *allocators : { &alloc_, &eye_alloc_, &pre_alloc_ })
			for (auto &a : *allocators)
				safe_release(a);
		safe_release(screen_pso_);
		safe_release(screen_root_);
		safe_release(root);
		safe_release(srv_gpu);
		safe_release(sampler_gpu);
		sampler_cache_.clear();
		{
			std::lock_guard<std::mutex> lock(g_alloc_mutex);
			for (DescriptorHeapCpu *h : { &srv_cpu, &rtv_cpu, &dsv_cpu })
			{
				safe_release(h->heap);
				h->free_list = {};
			}
		}
		safe_release(swap);
		safe_release(fence_);
		if (event_)
			CloseHandle(event_);
		event_ = nullptr;
		safe_release(adapter);
		if (keep_device)   // (the driver ends threads of its own with its last device, and waits for them)
			queue = nullptr;
		safe_release(queue);
		drain_debug_messages();
		report_left();
		safe_release(info_);
		if (keep_device)
			dev = nullptr;
		safe_release(dev);
	}

	void Renderer::report_left()
	{
		ID3D12DebugDevice *debug = nullptr;
		if (!info_ || !dev || FAILED(dev->QueryInterface(IID_PPV_ARGS(&debug))))
			return;
		debug->ReportLiveDeviceObjects(D3D12_RLDO_DETAIL | D3D12_RLDO_IGNORE_INTERNAL);
		debug->Release();
		unsigned left = 0;
		for (UINT64 i = 0; i < info_->GetNumStoredMessages(); ++i)
		{
			SIZE_T len = 0;
			if (FAILED(info_->GetMessage(i, nullptr, &len)) || !len)
				continue;
			std::vector<uint8_t> buf(len);
			auto *m = reinterpret_cast<D3D12_MESSAGE *>(buf.data());
			if (FAILED(info_->GetMessage(i, m, &len)) || !strstr(m->pDescription, "Live ID3D12") || strstr(m->pDescription, "Live ID3D12Device"))
				continue;
			if (++left <= 32)
				log("native: left behind by the released device: %.*s", static_cast<int>(m->DescriptionByteLength), m->pDescription);
		}
		info_->ClearStoredMessages();
		log("native: the released device left %u Direct3D objects", left);
	}

	void Renderer::wait_idle()
	{
		// A start that failed before the queue and fence were made has no GPU work to wait for.
		if (!queue || !fence_)
			return;
		if (zc_job_out_ && zc_join_fn_)
			zc_join_fn_(zc_join_ctx_);   // (local zonecull w2)
		present_gate();   // (local zonecull w1: the posted Present on the queue first)
		if (open_)
			submit();
		// Present queues work after submit's fence. Include that work before releasing or resizing its buffers.
		list_thread::queue(queue)->Signal(fence_, ++fence_value);
		wait(fence_value);
		list_thread::finish();   // (a lost card's fence says done at once)
		retire();
	}

	void Renderer::ensure_open()
	{
		if (open_)
			return;
		alloc_index_ = (alloc_index_ + 1) % (headset_ahead ? kAllocators : zc_flat_allocators_);
		wait(alloc_fence_[alloc_index_]);
		alloc_[alloc_index_]->Reset();
		list->Reset(alloc_[alloc_index_], nullptr);
		ID3D12DescriptorHeap *heaps[] = { srv_gpu, sampler_gpu };
		list->SetDescriptorHeaps(2, heaps);
		list->SetGraphicsRootSignature(root);
		open_ = true;
		++epoch;
		// The frame's first list: FrameBegin on the pre list, which runs first in a submission (the game's buffer copies)
		if (frame_times && frame_times->gpu_unbegun()) frame_times->gpu_mark(pre(), FrameTimes::FrameBegin);
		if (frame_cost.timing()) frame_cost.begin(pre());
	}

	ID3D12GraphicsCommandList *Renderer::eye()
	{
		ensure_open();
		if (!eye_open_)
		{
			// Same ring slot as `list`: both are submitted together, so the slot's fence covers both allocators.
			eye_alloc_[alloc_index_]->Reset();
			eye_list_->Reset(eye_alloc_[alloc_index_], nullptr);
			ID3D12DescriptorHeap *heaps[] = { srv_gpu, sampler_gpu };
			eye_list_->SetDescriptorHeaps(2, heaps);
			eye_list_->SetGraphicsRootSignature(root);
			eye_open_ = true;
		}
		return eye_list_;
	}

	void Renderer::eye_reference(ID3D12Resource *r)
	{
		if (r && std::find(eye_refs_.begin(), eye_refs_.end(), r) == eye_refs_.end())
			eye_refs_.push_back(r);
	}

	UploadAlloc Renderer::dyn_alloc(UINT size, UINT &size_class)
	{
		std::lock_guard<std::mutex> lock(lists_mutex_);
		if (closed_)
			return {};
		UINT cls = 256;
		while (cls < size)
			cls <<= 1;
		size_class = cls;
		auto &fl = dyn_free_[cls];
		const uint64_t done = completed();
		if (!fl.empty() && fl.front().first <= done)
		{
			UploadAlloc a = fl.front().second;
			fl.pop_front();
			return a;
		}
		UploadAlloc a;
		if (cls > kDynPage)
		{
			// Dedicated slice for very large buffers (its own buffer: the open page below stays the open page).
			if ((a.res = mapped_upload(dev, cls, a.cpu)) != nullptr)
				a.gpu = a.res->GetGPUVirtualAddress();
			return a;
		}
		if (dyn_pages_.empty() || dyn_pages_.back().used + cls > kDynPage)
		{
			uint8_t *cpu = nullptr;
			ID3D12Resource *r = mapped_upload(dev, kDynPage, cpu);
			if (!r)
				return a;
			dyn_pages_.push_back({ r, cpu, 0 });
		}
		DynPage &p = dyn_pages_.back();
		a.res = p.res;
		a.offset = p.used;
		a.cpu = p.cpu + p.used;
		a.gpu = p.res->GetGPUVirtualAddress() + p.used;
		p.used += cls;
		return a;
	}

	void Renderer::dyn_free(const UploadAlloc &a, UINT size_class)
	{
		std::lock_guard<std::mutex> lock(lists_mutex_);
		if (closed_)   // (its page is gone; a buffer of its own goes now)
		{
			if (a.res && size_class > kDynPage)
				a.res->Release();
		}
		else if (a.res)
			dyn_free_[size_class].emplace_back(pending_value(), a);
	}

	void Renderer::zc_fill_new(ID3D12Resource *res, const UploadAlloc &from, UINT64 bytes, D3D12_RESOURCE_STATES to)
	{
		ID3D12GraphicsCommandList *l = pre();
		D3D12_RESOURCE_BARRIER b = {};
		b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		b.Transition = { res, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST };
		l->ResourceBarrier(1, &b);
		l->CopyBufferRegion(res, 0, from.res, from.offset, bytes);
		b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
		b.Transition.StateAfter = to;
		l->ResourceBarrier(1, &b);
	}

	void Renderer::zc_skin_flush()
	{
		if (zc_skins.empty())
			return;
		ID3D12GraphicsCommandList *l = pre();
		constexpr auto kCopy = D3D12_RESOURCE_STATE_COPY_DEST, kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
		static std::vector<D3D12_RESOURCE_BARRIER> bars;
		const auto bar = [](ID3D12Resource *res, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
			if (from == to) return;
			D3D12_RESOURCE_BARRIER b = {};
			b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
			b.Transition = { res, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to };
			bars.push_back(b);
		};
		const auto send = [l] { if (!bars.empty()) l->ResourceBarrier(UINT(bars.size()), bars.data()); bars.clear(); };
		for (const ZcSkin &s : zc_skins)
			bar(s.out, s.from, s.copies ? kCopy : kWrite);
		send();
		if (!zc_skin_copies.empty())
		{
			for (const ZcSkinCopy &c : zc_skin_copies)
				l->CopyBufferRegion(c.out, c.at, c.from, c.offset, c.bytes);
			for (const ZcSkin &s : zc_skins)
				if (s.copies && s.count) bar(s.out, kCopy, kWrite);
			send();
		}
		bool bound = false;
		for (const ZcSkin &s : zc_skins)
		{
			if (!s.count) continue;
			if (!bound)
			{
				l->SetPipelineState(s.pso);   // (one pipeline for every body)
				l->SetComputeRootSignature(s.root);
				bound = true;
			}
			l->SetComputeRoot32BitConstant(0, s.count, 0);
			l->SetComputeRootShaderResourceView(1, s.bind);
			l->SetComputeRootShaderResourceView(2, s.palette);
			l->SetComputeRootShaderResourceView(3, s.work);
			l->SetComputeRootUnorderedAccessView(4, s.to);
			l->Dispatch((s.count + 63) / 64, 1, 1);
		}
		for (const ZcSkin &s : zc_skins)
			bar(s.out, s.count || !s.copies ? kWrite : kCopy, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
		send();
		zc_skins.clear();
		zc_skin_copies.clear();
	}

	uint64_t Renderer::submit()
	{
		if (zc_job_out_ && zc_join_fn_)
			zc_join_fn_(zc_join_ctx_);   // (local zonecull w2: the scenery worker's list goes in this submission)
		if (!open_)
			return fence_value;
		present_gate();   // (local zonecull w1: the last frame's Present goes on the queue before these lists)
		zc_skin_flush();   // (local zonecull p9)
		if (frame_cost.begun()) frame_cost.end(last_list());
		list->Close();
		ID3D12CommandList *lists[6];
		UINT count = 0;
		if (pre_open_)
		{
			// Back to the common state: the draws after the copies read these blocks by implicit promotion, and
			// buffers decay to common between submissions anyway, so every submission starts from the same state.
			D3D12_RESOURCE_BARRIER back[64];
			UINT n = 0;
			for (ID3D12Resource *res : pre_blocks_)
			{
				D3D12_RESOURCE_BARRIER &b = back[n++] = {};
				b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
				b.Transition.pResource = res;
				b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
				b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
				b.Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
				if (n == std::size(back))
				{
					pre_list_->ResourceBarrier(n, back);
					n = 0;
				}
			}
			if (n)
				pre_list_->ResourceBarrier(n, back);
			pre_blocks_.clear();
			pre_list_->Close();
			lists[count++] = pre_list_;
			pre_open_ = false;
		}
		if (zc_parked_)
			lists[count++] = zc_parked_;   // (local zonecull w2: the list closed at the split, then the worker's)
		if (zc_l2_)
			lists[count++] = zc_l2_;
		if (zc_l3_)
			lists[count++] = zc_l3_;
		lists[count++] = list;
		if (eye_open_)
		{
			eye_list_->Close();
			lists[count++] = eye_list_;
		}
		// A lost device (its fence reads UINT64_MAX) gets no more work: the driver keeps every list sent to it, hundreds of
		// MB a minute until the game's address space runs out (issue 87).
		if (!lost_ && fence_->GetCompletedValue() == UINT64_MAX)
			check_removed(DXGI_ERROR_DEVICE_REMOVED, "submit");
		if (frame_times) frame_times->cpu_submit();
		ID3D12CommandQueue *const to = list_thread::queue(queue);   // (local zonecull p8, wx36: after the lists, on their thread)
		for (UINT i = 0; i < count; ++i)
			lists[i] = list_thread::real(lists[i]);
		if (!lost_)
			to->ExecuteCommandLists(count, lists);
		eye_open_ = false;
		eye_commands = 0;
		eye_refs_.clear();
		to->Signal(fence_, ++fence_value);
		if (kept_full_ && !kept_reset_fence_)
			kept_reset_fence_ = fence_value;   // the last work that can read the kept tables
		for (ID3D12Fence *f : signal_after_)
		{
			to->Signal(f, 1);
			f->Release();
		}
		signal_after_.clear();
		alloc_fence_[alloc_index_] = fence_value;
		if (zc_parked_)
		{
			if (zc_split_fence_ != fence_value)
				++stats_zc_fence_mismatch;
			alloc_fence_[zc_parked_slot_] = fence_value;
			zc_spare_ = zc_parked_;
			zc_parked_ = nullptr;
		}
		zc_l2_ = zc_l3_ = nullptr;
		ring_marks_.emplace_back(fence_value, ring_head_);
		srv_marks_.emplace_back(fence_value, srv_head_);
		open_ = false;
		++stats_submits;
		retire();
		return fence_value;
	}

	void Renderer::retire()
	{
		const uint64_t done = fence_->GetCompletedValue();
		while (!ring_marks_.empty() && ring_marks_.front().first <= done)
		{
			ring_tail_ = ring_marks_.front().second;
			ring_marks_.pop_front();
		}
		while (!srv_marks_.empty() && srv_marks_.front().first <= done)
		{
			srv_tail_ = srv_marks_.front().second;
			srv_marks_.pop_front();
		}
		if (kept_reset_fence_ && done >= kept_reset_fence_ && !zc_job_out_)   // (local zonecull w2: not under the worker)
		{
			log("zonecull: kept view tables full (%u places, %llu hits, %llu misses): starting again", kept_next_,
				(unsigned long long)stats_kept_hits, (unsigned long long)stats_kept_misses);
			kept_tables_.clear();
			kept_next_ = 0;
			kept_full_ = false;
			kept_reset_fence_ = 0;
		}
		// What the card is past is released: a large batch on a thread of its own. A zone change frees the old zone's hundreds
		// of textures and buffers at once, 50 to 90 ms of Release calls in one frame of the game's thread: a long frame right
		// after every zone change. (All of them Direct3D's own objects, which any thread may release.)
		std::vector<IUnknown *> due;
		try
		{
			std::lock_guard<std::mutex> lock(lists_mutex_);
			while (!releases_.empty() && releases_.front().first <= done)
			{
				due.push_back(releases_.front().second);
				releases_.pop_front();
			}
		}
		catch (const std::bad_alloc &) {}   // (no memory left for more: the rest stays listed for the next time)
		for (size_t i = 0; i < letting_go_.size();)
			if (letting_go_[i].wait_for(std::chrono::seconds(0)) == std::future_status::ready)
				letting_go_.erase(letting_go_.begin() + ptrdiff_t(i));
			else
				++i;
		// With no memory or thread to be had (std::async then throws, and not always bad_alloc) the batch is released here. The
		// room in the list first: a failure after the thread has started would release everything twice.
		std::shared_ptr<std::vector<IUnknown *>> batch;
		if (due.size() >= 32 && !closing_)
			try
			{
				letting_go_.reserve(letting_go_.size() + 1);
				batch = std::make_shared<std::vector<IUnknown *>>();
				batch->swap(due);
				letting_go_.push_back(std::async(std::launch::async, [batch] { for (IUnknown *o : *batch) o->Release(); }));
			}
			catch (const std::exception &)
			{
				if (batch) batch->swap(due);
			}
		for (IUnknown *o : due)   // (none where the thread has them)
			o->Release();
		std::lock_guard<std::mutex> arena_lock(arena_mutex_);
		while (!arena_frees_.empty() && arena_frees_.front().first <= done)
		{
			arena_release(arena_frees_.front().second);
			arena_frees_.pop_front();
		}
	}

	// ---- buffer memory --------------------------------------------------------------------------------------------
	// Blocks of 32 MB, carved best-fit at 256-byte alignment; a buffer over 8 MB gets a block of its own. Blocks are kept
	// for the session: a freed range is reused by the next zone or sub-area, so the game's streaming never waits for
	// the OS to create or free graphics memory, only the first time the total grows.
	static constexpr UINT64 kArenaBlock = 32ull << 20, kArenaDedicated = 8ull << 20, kArenaAlign = 256;

	GpuRange Renderer::buffer_alloc(UINT64 size)
	{
		const UINT64 need = ((std::max)(size, UINT64(4)) + kArenaAlign - 1) & ~(kArenaAlign - 1);
		std::lock_guard<std::mutex> lock(arena_mutex_);
		if (closed_)
			return {};
		UINT best = UINT(-1);
		std::multimap<UINT64, UINT64>::iterator best_it;
		if (need <= kArenaDedicated)
			for (UINT i = 0; i < arena_.size(); ++i)
			{
				ArenaBlock &b = arena_[i];
				if (!b.res || b.dedicated)
					continue;
				const auto it = b.free_by_size.lower_bound(need);
				if (it != b.free_by_size.end() && (best == UINT(-1) || it->first < best_it->first))
				{
					best = i;
					best_it = it;
					if (it->first == need)
						break;
				}
			}
		if (best == UINT(-1))
		{
			const bool dedicated = need > kArenaDedicated;
			const UINT64 bytes = dedicated ? need : kArenaBlock;
			D3D12_HEAP_PROPERTIES hp = {};
			hp.Type = D3D12_HEAP_TYPE_DEFAULT;
			D3D12_RESOURCE_DESC rd = {};
			rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
			rd.Width = bytes;
			rd.Height = 1;
			rd.DepthOrArraySize = 1;
			rd.MipLevels = 1;
			rd.SampleDesc.Count = 1;
			rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
			ID3D12Resource *res = nullptr;
			// Not zeroed: every range is written before anything reads it. Older runtimes without the flag: zeroed.
			if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_CREATE_NOT_ZEROED, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&res))) &&
				FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&res))))
			{
				static int failures = 0;
				if (failures++ < 10)
					log("native: buffer memory: no %llu MB block (out of graphics memory?)", static_cast<unsigned long long>(bytes >> 20));
				return {};
			}
			UINT slot = 0;
			while (slot < arena_.size() && arena_[slot].res)
				++slot;
			if (slot == arena_.size())
				arena_.emplace_back();
			ArenaBlock &b = arena_[slot];
			b = {};
			b.res = res;
			b.size = bytes;
			b.dedicated = dedicated;
			if (dedicated)
			{
				b.used = bytes;
				return { res, 0, bytes, res->GetGPUVirtualAddress(), slot };
			}
			b.free_at.emplace(0, bytes);
			best_it = b.free_by_size.emplace(bytes, 0);
			best = slot;
			UINT64 reserved = 0;
			for (const ArenaBlock &a : arena_)
				reserved += a.size;
			log("native: buffer memory grew to %llu MB", static_cast<unsigned long long>(reserved >> 20));
		}
		ArenaBlock &b = arena_[best];
		const UINT64 at = best_it->second, have = best_it->first;
		b.free_by_size.erase(best_it);
		b.free_at.erase(at);
		if (have > need)
		{
			b.free_at.emplace(at + need, have - need);
			b.free_by_size.emplace(have - need, at + need);
		}
		b.used += need;
		return { b.res, at, need, b.res->GetGPUVirtualAddress() + at, best };
	}

	void Renderer::buffer_free(const GpuRange &range)
	{
		if (!range.res)
			return;
		std::lock_guard<std::mutex> lock(arena_mutex_);
		if (!closed_)
			arena_frees_.emplace_back(pending_value(), range);
	}

	// arena_mutex_ held
	void Renderer::arena_release(const GpuRange &range)
	{
		if (range.block >= arena_.size() || arena_[range.block].res != range.res)
			return;
		ArenaBlock &b = arena_[range.block];
		if (b.dedicated)
		{
			b.res->Release();
			b = {};
			return;
		}
		const auto forget_size = [&b](UINT64 size, UINT64 at)
		{
			for (auto [it, end] = b.free_by_size.equal_range(size); it != end; ++it)
				if (it->second == at)
				{
					b.free_by_size.erase(it);
					return;
				}
		};
		UINT64 at = range.offset, n = range.size;
		b.used -= n;
		auto next = b.free_at.lower_bound(at);
		if (next != b.free_at.end() && next->first == at + n)
		{
			n += next->second;
			forget_size(next->second, next->first);
			next = b.free_at.erase(next);
		}
		if (next != b.free_at.begin())
		{
			const auto prev = std::prev(next);
			if (prev->first + prev->second == at)
			{
				at = prev->first;
				n += prev->second;
				forget_size(prev->second, prev->first);
				b.free_at.erase(prev);
			}
		}
		b.free_at.emplace(at, n);
		b.free_by_size.emplace(n, at);
	}

	ID3D12GraphicsCommandList *Renderer::pre()
	{
		ensure_open();
		if (!pre_open_)
		{
			// Same ring slot as `list`: submitted together, so the slot's fence covers this allocator too.
			pre_alloc_[alloc_index_]->Reset();
			pre_list_->Reset(pre_alloc_[alloc_index_], nullptr);
			pre_open_ = true;
		}
		return pre_list_;
	}

	bool Renderer::buffer_write(const GpuRange &range, UINT64 offset, const void *data, UINT64 size)
	{
		uint8_t *to = buffer_fill(range, offset, size);
		if (!to)
			return false;
		memcpy(to, data, size_t(size));
		return true;
	}

	uint8_t *Renderer::buffer_fill(const GpuRange &range, UINT64 offset, UINT64 size)
	{
		if (!range.res || !size || offset + size > range.size)
			return nullptr;
		const UploadAlloc up = upload(size, 16);   // first: when the ring is full it submits
		if (!up.cpu)
			return nullptr;
		ID3D12GraphicsCommandList *copies = pre();
		bool first = false;
		{
			std::lock_guard<std::mutex> lock(arena_mutex_);
			ArenaBlock &b = arena_[range.block];
			first = b.copy_epoch != epoch;
			b.copy_epoch = epoch;
		}
		if (first)
		{
			// Every submission starts with the blocks in the common state (see submit).
			D3D12_RESOURCE_BARRIER b = {};
			b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
			b.Transition.pResource = range.res;
			b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
			b.Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
			b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
			copies->ResourceBarrier(1, &b);
			pre_blocks_.push_back(range.res);
		}
		copies->CopyBufferRegion(range.res, range.offset + offset, up.res, up.offset, size);
		return up.cpu;
	}

	void Renderer::buffer_stats(UINT &blocks, UINT64 &reserved, UINT64 &used)
	{
		std::lock_guard<std::mutex> lock(arena_mutex_);
		blocks = 0;
		reserved = used = 0;
		for (const ArenaBlock &b : arena_)
			if (b.res)
			{
				++blocks;
				reserved += b.size;
				used += b.used;
			}
	}

	void Renderer::release_later(IUnknown *obj)
	{
		std::lock_guard<std::mutex> lock(lists_mutex_);
		if (closed_ && obj)   // (the game let it go after its device: the card was done with it then)
			obj->Release();
		else if (obj)
			releases_.emplace_back(pending_value(), obj);
	}

	UploadAlloc Renderer::upload(UINT64 size, UINT64 align)
	{
		UploadAlloc a;
		if (size > ring_size_)
			return a;
		for (;;)
		{
			UINT64 pos = (ring_head_ + align - 1) / align * align;
			if (pos % ring_size_ + size > ring_size_)
				pos = (pos / ring_size_ + 1) * ring_size_;   // don't straddle the end
			if (pos + size - ring_tail_ <= ring_size_)
			{
				ring_head_ = pos + size;
				a.res = ring_;
				a.offset = pos % ring_size_;
				a.cpu = ring_cpu_ + a.offset;
				a.gpu = ring_->GetGPUVirtualAddress() + a.offset;
				return a;
			}
			retire();
			if (pos + size - ring_tail_ <= ring_size_)
				continue;
			if (!ring_marks_.empty())
			{
				// Lists in flight hold the room: wait for the oldest. The open list, and what its caller bound, stays.
				++stats_upload_waits;
				wait(ring_marks_.front().first);
				continue;
			}
			// The open list alone has filled the ring, and only submitting it frees any. That ends it under what its
			// caller bound (targets, pipeline), so a per-draw piece comes from the slices instead (free for another
			// use once this list has run) ...
			if (size <= 65536)
			{
				UINT slice_class = 0;
				a = dyn_alloc(UINT(size + align), slice_class);
				if (a.cpu)
				{
					dyn_free(a, slice_class);
					const UINT64 pad = (align - a.offset % align) % align;   // (a slice's place in its page: any multiple of 256)
					a.offset += pad;
					a.cpu += pad;
					a.gpu += pad;
					++stats_upload_slices;
					return a;
				}
			}
			// ... and a large one (a texture level, a buffer's contents) does end it, as does a piece the slices have no
			// memory for. The next list is opened here (a caller must never record into a closed one), with nothing bound:
			// a caller that had bound anything binds it again (the device by `epoch`), or takes its room first. With no
			// list open the ring holds what no list has used yet.
			if (!open_)
				break;
			++stats_upload_ends;
			submit();
			wait(fence_value);
			retire();
			ring_head_ = ring_tail_ = 0;   // empty now: from its start, so that any size up to the ring fits
			ensure_open();
		}
		log("native: upload ring exhausted (%llu bytes)", static_cast<unsigned long long>(size));
		return a;
	}

	void Renderer::reserve_upload(UINT64 bytes)
	{
		bytes = (std::min)(bytes, ring_size_);
		while (ring_head_ + bytes - ring_tail_ > ring_size_)
		{
			retire();
			if (ring_head_ + bytes - ring_tail_ <= ring_size_)
				return;
			if (open_)
				submit();
			if (ring_marks_.empty())
				return;
			wait(ring_marks_.front().first);
		}
	}

	// ---- (local zonecull w2) the scenery worker's recording ----------------------------------------------------------
	// Its own allocators and list, a 16 MB upload ring and 16384 places of the shader-visible heap, each piece held until
	// the submission that carries the job's list (rec.fence) is done. The worker never submits: a full ring waits for an
	// older job's submission (at most 500 ms, then the piece fails and the job is incomplete).
	bool Renderer::zc_rec_init(ZcRec &rec, UINT part)
	{
		if (rec.ok || rec.tried)
			return rec.ok;
		rec.tried = true;
		bool made = true;
		for (auto &a : rec.alloc)
			made = made && SUCCEEDED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)));
		made = made && SUCCEEDED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, rec.alloc[0], nullptr, IID_PPV_ARGS(&rec.list))) && SUCCEEDED(rec.list->Close());
		if (made && !zc_spare_)
			made = SUCCEEDED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, rec.alloc[0], nullptr, IID_PPV_ARGS(&zc_spare_))) && SUCCEEDED(zc_spare_->Close());
		if (made && zc_spare_) list_thread::wrap(zc_spare_);   // (local zonecull p8: once; the second worker finds it wrapped)
		rec.ring_size = 16ull << 20;   // (wx19: 32 before it was shared by two)
		if (made)
			made = (rec.ring = mapped_upload(dev, rec.ring_size, rec.ring_cpu)) != nullptr;
		if (made)
			rec.ring_gpu = rec.ring->GetGPUVirtualAddress();
		if (made)
			made = (rec.event = CreateEventW(nullptr, FALSE, FALSE, nullptr)) != nullptr;
		rec.srv_base = srv_cap_ + part * 16384;
		rec.srv_cap = 16384;
		rec.ok = made;
		if (made)
			zc_flat_allocators_ = 6;
		log("zonecull: w2 scenery worker recording %s (upload ring %llu MB, %u view places from %u)", made ? "made" : "could not be made",
			(unsigned long long)(rec.ring_size >> 20), rec.srv_cap, rec.srv_base);
		return made;
	}

	// Its worker's thread has ended: all of it goes once the card is past the last job.
	void Renderer::zc_rec_release(ZcRec &rec)
	{
		for (auto *a : rec.alloc)
			release_later(a);
		release_later(rec.list);
		release_later(rec.ring);   // (mapped to its end: Direct3D 12 allows that)
		if (rec.event)
			CloseHandle(rec.event);
		rec = {};
	}

	bool Renderer::zc_rec_wait(ZcRec &rec, uint64_t value)
	{
		if (fence_->GetCompletedValue() >= value)
			return true;
		++rec.waits;
		if (FAILED(fence_->SetEventOnCompletion(value, rec.event)))
			return false;
		return WaitForSingleObject(rec.event, 500) == WAIT_OBJECT_0 || fence_->GetCompletedValue() >= value;
	}

	bool Renderer::zc_rec_begin(ZcRec &rec)
	{
		rec.ai = (rec.ai + 1) % 4;
		if (!zc_rec_wait(rec, rec.alloc_fence[rec.ai]))
		{
			++rec.fails;
			return false;
		}
		const uint64_t done = fence_->GetCompletedValue();
		while (!rec.ring_marks.empty() && rec.ring_marks.front().first <= done)
		{
			rec.tail = rec.ring_marks.front().second;
			rec.ring_marks.pop_front();
		}
		while (!rec.srv_marks.empty() && rec.srv_marks.front().first <= done)
		{
			rec.srv_tail = rec.srv_marks.front().second;
			rec.srv_marks.pop_front();
		}
		if (FAILED(rec.alloc[rec.ai]->Reset()) || FAILED(rec.list->Reset(rec.alloc[rec.ai], nullptr)))
		{
			++rec.fails;
			return false;
		}
		ID3D12DescriptorHeap *heaps[] = { srv_gpu, sampler_gpu };
		rec.list->SetDescriptorHeaps(2, heaps);
		return true;
	}

	void Renderer::zc_rec_end(ZcRec &rec)
	{
		rec.list->Close();
		rec.alloc_fence[rec.ai] = rec.fence;
		rec.ring_marks.emplace_back(rec.fence, rec.head);
		rec.srv_marks.emplace_back(rec.fence, rec.srv_head);
	}

	UploadAlloc Renderer::zc_rec_upload(ZcRec &rec, UINT64 size, UINT64 align)
	{
		UploadAlloc a;
		if (size > rec.ring_size)
		{
			++rec.fails;
			return a;
		}
		for (;;)
		{
			UINT64 pos = (rec.head + align - 1) / align * align;
			if (pos % rec.ring_size + size > rec.ring_size)
				pos = (pos / rec.ring_size + 1) * rec.ring_size;   // don't straddle the end
			if (pos + size - rec.tail <= rec.ring_size)
			{
				rec.head = pos + size;
				a.res = rec.ring;
				a.offset = pos % rec.ring_size;
				a.cpu = rec.ring_cpu + a.offset;
				a.gpu = rec.ring_gpu + a.offset;
				return a;
			}
			if (rec.ring_marks.empty() || !zc_rec_wait(rec, rec.ring_marks.front().first))
			{
				++rec.fails;
				return a;
			}
			rec.tail = rec.ring_marks.front().second;
			rec.ring_marks.pop_front();
		}
	}

	D3D12_GPU_DESCRIPTOR_HANDLE Renderer::zc_rec_srv_table(ZcRec &rec, const D3D12_CPU_DESCRIPTOR_HANDLE *src, UINT count)
	{
		UINT64 pos = rec.srv_head;
		if (pos % rec.srv_cap + count > rec.srv_cap)
			pos = (pos / rec.srv_cap + 1) * rec.srv_cap;
		while (pos + count - rec.srv_tail > rec.srv_cap)
		{
			if (rec.srv_marks.empty() || !zc_rec_wait(rec, rec.srv_marks.front().first))
			{
				++rec.fails;
				break;
			}
			rec.srv_tail = rec.srv_marks.front().second;
			rec.srv_marks.pop_front();
		}
		rec.srv_head = pos + count;
		const UINT slot = rec.srv_base + static_cast<UINT>(pos % rec.srv_cap);
		for (UINT i = 0; i < count; ++i)
		{
			D3D12_CPU_DESCRIPTOR_HANDLE d;
			d.ptr = srv_gpu_cpu_start_ + SIZE_T(slot + i) * srv_inc_;
			dev->CopyDescriptorsSimple(1, d, src[i], D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
		}
		D3D12_GPU_DESCRIPTOR_HANDLE g;
		g.ptr = srv_gpu_gpu_start_ + UINT64(slot) * srv_inc_;
		return g;
	}

	// The game thread at the scenery job's start: what is recorded so far runs first in the next submission.
	void Renderer::zc_split()
	{
		ensure_open();
		list->Close();
		zc_parked_ = list;
		zc_parked_slot_ = alloc_index_;
		list = zc_spare_;
		zc_spare_ = nullptr;
		open_ = false;
		zc_split_fence_ = pending_value();
		zc_job_out_ = true;
		ensure_open();
	}

	D3D12_GPU_DESCRIPTOR_HANDLE Renderer::gpu_srv_table(const D3D12_CPU_DESCRIPTOR_HANDLE *src, UINT count)
	{
		UINT64 pos = srv_head_;
		if (pos % srv_cap_ + count > srv_cap_)
			pos = (pos / srv_cap_ + 1) * srv_cap_;
		while (pos + count - srv_tail_ > srv_cap_)
		{
			if (open_)
			{
				// Can't submit in the middle of a draw's setup without the device knowing; wait for older work.
				if (!srv_marks_.empty())
					wait(srv_marks_.front().first);
				retire();
				if (srv_marks_.empty() && pos + count - srv_tail_ > srv_cap_)
					break;
			}
			else
			{
				retire();
				break;
			}
		}
		srv_head_ = pos + count;
		const UINT slot = static_cast<UINT>(pos % srv_cap_);
		D3D12_CPU_DESCRIPTOR_HANDLE dst = srv_gpu->GetCPUDescriptorHandleForHeapStart();
		dst.ptr += SIZE_T(slot) * srv_inc_;
		// (one at a time: a single CopyDescriptors for the table takes three times as long in vkd3d-proton, measured 2026-12-24)
		for (UINT i = 0; i < count; ++i)
		{
			D3D12_CPU_DESCRIPTOR_HANDLE d = dst;
			d.ptr += SIZE_T(i) * srv_inc_;
			dev->CopyDescriptorsSimple(1, d, src[i], D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
		}
		D3D12_GPU_DESCRIPTOR_HANDLE g = srv_gpu->GetGPUDescriptorHandleForHeapStart();
		g.ptr += UINT64(slot) * srv_inc_;
		return g;
	}

	D3D12_GPU_DESCRIPTOR_HANDLE Renderer::gpu_srv_table_kept(const D3D12_CPU_DESCRIPTOR_HANDLE *src, UINT count, ZcRec *rec)
	{
		if (count > 4 || kept_full_ || !kept_cap_ || zc_ab_off)
			return rec ? zc_rec_srv_table(*rec, src, count) : gpu_srv_table(src, count);
		KeptKey key;
		for (UINT i = 0; i < 4; ++i)
		{
			key.slot[i] = UINT_MAX;
			key.version[i] = 0;
		}
		for (UINT i = 0; i < count; ++i)
		{
			if (src[i].ptr < srv_cpu_start_)
				return rec ? zc_rec_srv_table(*rec, src, count) : gpu_srv_table(src, count);
			const SIZE_T at = (src[i].ptr - srv_cpu_start_) / srv_cpu.inc;
			if (at >= srv_cpu.version.size())
				return rec ? zc_rec_srv_table(*rec, src, count) : gpu_srv_table(src, count);
			key.slot[i] = UINT(at);
			key.version[i] = srv_cpu.version[at];
		}
		UINT slot;
		if (rec)   // (local zonecull wx19: the two workers ask at once; hits not counted)
		{
			std::shared_lock<std::shared_mutex> lock(kept_lock_);
			const auto known = kept_tables_.find(key);
			if (known != kept_tables_.end())
			{
				D3D12_GPU_DESCRIPTOR_HANDLE g;
				g.ptr = srv_gpu_gpu_start_ + UINT64(known->second) * srv_inc_;
				return g;
			}
		}
		std::unique_lock<std::shared_mutex> lock(kept_lock_);
		const auto found = kept_tables_.find(key);
		if (found != kept_tables_.end())
		{
			slot = found->second;
			++stats_kept_hits;
		}
		else
		{
			if (kept_next_ + 4 > kept_cap_)
			{
				kept_full_ = true;   // the kept tables stay as they are until the work that reads them is done (retire)
				return rec ? zc_rec_srv_table(*rec, src, count) : gpu_srv_table(src, count);
			}
			slot = kept_base_ + kept_next_;
			kept_next_ += 4;
			for (UINT i = 0; i < count; ++i)
			{
				D3D12_CPU_DESCRIPTOR_HANDLE d;
				d.ptr = srv_gpu_cpu_start_ + SIZE_T(slot + i) * srv_inc_;
				dev->CopyDescriptorsSimple(1, d, src[i], D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
			}
			kept_tables_.emplace(key, slot);
			++stats_kept_misses;
		}
		D3D12_GPU_DESCRIPTOR_HANDLE g;
		g.ptr = srv_gpu_gpu_start_ + UINT64(slot) * srv_inc_;
		return g;
	}

	D3D12_GPU_DESCRIPTOR_HANDLE Renderer::gpu_sampler_table(const D3D12_SAMPLER_DESC *descs, UINT count)
	{
		sampler_key_.assign(reinterpret_cast<const char *>(descs), sizeof(D3D12_SAMPLER_DESC) * count);
		auto it = sampler_cache_.find(sampler_key_);
		if (it == sampler_cache_.end())
		{
			if (sampler_next_ + count > 2048)
			{
				// Full (unlikely: FFXI uses a handful of combinations). Start over once the GPU is idle.
				wait_idle();
				sampler_cache_.clear();
				sampler_next_ = 0;
				ensure_open();
			}
			const UINT slot = sampler_next_;
			sampler_next_ += count;
			for (UINT i = 0; i < count; ++i)
			{
				D3D12_CPU_DESCRIPTOR_HANDLE d = sampler_gpu->GetCPUDescriptorHandleForHeapStart();
				d.ptr += SIZE_T(slot + i) * smp_inc_;
				dev->CreateSampler(&descs[i], d);
			}
			it = sampler_cache_.emplace(sampler_key_, slot).first;
		}
		D3D12_GPU_DESCRIPTOR_HANDLE g = sampler_gpu->GetGPUDescriptorHandleForHeapStart();
		g.ptr += UINT64(it->second) * smp_inc_;
		return g;
	}

	void Renderer::transition(ID3D12Resource *r, D3D12_RESOURCE_STATES &state, D3D12_RESOURCE_STATES to)
	{
		if (state == to || !r)
			return;
		if (eye_commands)
		{
			constexpr auto writes = D3D12_RESOURCE_STATE_RENDER_TARGET | D3D12_RESOURCE_STATE_DEPTH_WRITE |
				D3D12_RESOURCE_STATE_COPY_DEST | D3D12_RESOURCE_STATE_UNORDERED_ACCESS | D3D12_RESOURCE_STATE_RESOLVE_DEST;
			if (r == eye_owned_[0] || r == eye_owned_[1] ||
				((to & writes) && std::find(eye_refs_.begin(), eye_refs_.end(), r) != eye_refs_.end()))
			{
				++stats_eye_flushes;
				submit();   // the pending eye commands run before this change
			}
		}
		ensure_open();
		D3D12_RESOURCE_BARRIER b = {};
		b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		b.Transition.pResource = r;
		b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
		b.Transition.StateBefore = state;
		b.Transition.StateAfter = to;
		list->ResourceBarrier(1, &b);
		state = to;
	}

	void Renderer::present(ID3D12Resource *backbuffer, D3D12_RESOURCE_STATES &bb_state, VrProducer *producer, bool display)
	{
		if (frame_times) frame_times->stamp(FrameTimes::StRPresent);   // (local zonecull w0)
		present_gate();   // (local zonecull w1: the last Present done, so GetCurrentBackBufferIndex names this frame's buffer)
		if (!display && !open_) {
			if (frame_times) frame_times->submitted(frame, stats_readback_waits, stats_readback_us, stats_submits);
			retire();
			frame_end(false, false);
			return;
		}
		if (display && !swap) swap_again();
		ensure_open();
		ID3D12Resource *target = nullptr;
		if (display && swap && SUCCEEDED(swap->GetBuffer(swap->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&target))) && target) {   // (none: a lost card)
			D3D12_RESOURCE_STATES target_state = D3D12_RESOURCE_STATE_PRESENT;
			if (hdr) {   // (screen_hdr.cpp)
				transition(backbuffer, bb_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
				const D3D12_CPU_DESCRIPTOR_HANDLE view = srv_cpu.at(screen_srv_);
				dev->CreateShaderResourceView(backbuffer, nullptr, view);
				const D3D12_GPU_DESCRIPTOR_HANDLE picture = gpu_srv_table(&view, 1);
				to_screen(list, target, rtv_cpu.at(screen_rtv_), picture, hdr_world.ptr ? gpu_srv_table(&hdr_world, 1) : D3D12_GPU_DESCRIPTOR_HANDLE{},
				          hdr_tint, hdr_white, hdr_peak);
			} else {
				transition(backbuffer, bb_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
				transition(target, target_state, D3D12_RESOURCE_STATE_COPY_DEST);
				list->CopyResource(target, backbuffer);
				transition(target, target_state, D3D12_RESOURCE_STATE_PRESENT);
			}
			target->Release();
			hdr_world = {};   // (each frame's own)
		}
		if (frame_times) {   // (on the eye list when it has draws: it runs last)
			ID3D12GraphicsCommandList *last = last_list();
			frame_times->gpu_mark(last, FrameTimes::FrameEnd);
			frame_times->gpu_resolve(last, fence_->GetCompletedValue(), fence_value + 1);
		}
		if (display && frame_cost.timing()) frame_cost.finish(last_list(), fence_value + 1);
		submit();
		if (producer)
		{
			list_thread::finish();
			producer->publish_copy();
		}
		// (local zonecull w1) the Present on the present thread: not in VR (the producer's signal order), not on a lost card
		const UINT present_flags = (sync_interval == 0 && tearing) ? DXGI_PRESENT_ALLOW_TEARING : 0;
		bool threaded = swap && !lost_ && !producer && !zc_worker_off;
		if (threaded && !pt_thread_)
		{
			pt_quit_ = 0;
			pt_thread_ = CreateThread(nullptr, 0, present_thread_main, this, 0, nullptr);
			log("zonecull: present thread %s (frame %llu)", pt_thread_ ? "started" : "could not start", static_cast<unsigned long long>(frame));
			threaded = pt_thread_ != nullptr;
		}
		if (frame_times) frame_times->worker(threaded ? 1 : 0);
		if (frame_times) frame_times->submitted(frame, stats_readback_waits, stats_readback_us, stats_submits);
		// Resource uploads, queries and fence retirement still run on game-only ticks.
		if (!display) { frame_end(true, false); return; }
		if (threaded)
		{
			pjob_.swap = swap; pjob_.sync = UINT(sync_interval); pjob_.flags = present_flags; pjob_.frame = frame;
			pjob_.after = list_thread::mark();
			pjob_.hr = S_OK; pjob_.q_begin = pjob_.q_end = 0;
			pt_posted_ = true;
			InterlockedIncrement(&pt_seq_);
			WakeByAddressSingle(const_cast<LONG *>(&pt_seq_));
			frame_end();
			return;
		}
		// Not on a lost device either: an overlay hooked into Present would still send it work each frame, and the driver
		// keeps that (about 450 KB a frame, issue 294).
		list_thread::finish();
		const int64_t zc_present_begin = frame_times ? FrameTimes::qpc_now() : 0;
		// With no swap chain (swap_onto could not make one) the frame is not shown, and only the card's own word says it is lost.
		const HRESULT hr = lost_ ? DXGI_ERROR_DEVICE_REMOVED
		                 : swap ? swap->Present(sync_interval, present_flags)
		                        : dev->GetDeviceRemovedReason();
		if (frame_times) frame_times->present_qpc(frame, zc_present_begin, FrameTimes::qpc_now());
		present_finish(hr);
		frame_end();
	}

	void Renderer::frame_end(bool submitted, bool displayed)
	{
		if (const uint64_t waits = stats_readback_waits - frame_waits_before) {
			const double us = stats_readback_us - frame_wait_us_before;
			++stats_wait_frames;
			if (us > stats_wait_worst_us) { stats_wait_worst_us = us; stats_wait_worst_count = waits; }
		}
		frame_waits_before = stats_readback_waits; frame_wait_us_before = stats_readback_us;
		drain_debug_messages();
		++frame;   // (the frame limit: game_time.cpp, at the end of the device's Present)
		if (frame_times) frame_times->gpu_frame(frame);
		if (displayed) frame_cost.next_frame(dev, queue, fence_->GetCompletedValue());
		else if (frame_cost_wanted.load(std::memory_order_relaxed)) frame_cost.poll(fence_->GetCompletedValue());
		if (!submitted) return;
		// Keep the CPU at most two frames ahead of the GPU: two submissions back, plus the extra submission of each
		// hand-off to the look helper in those two frames (none with the helper off: today's wait).
		const uint64_t extra = handoffs_ + handoffs_last_;
		handoffs_last_ = handoffs_;
		handoffs_ = 0;
		// The headset (headset_ahead): the frame before this one done, so one frame ahead at most, however many lists.
		const uint64_t last_frame = frame_fence_;
		frame_fence_ = fence_value;
		wait(headset_ahead ? last_frame : LookLink::throttle(fence_value, extra), false, g_hitch.throttle);
	}

	bool Renderer::resize(UINT w, UINT h)
	{
		wait_idle();
		if (!swap && !lost_ && swap_desc_.Width)   // (none could be made yet: swap_again makes it at the new size)
		{
			swap_desc_.Width = width = w;
			swap_desc_.Height = height = h;
			swap_retry_ = 0;
			log("native: swapchain: none yet; the next try is at %ux%u", w, h);
			return true;
		}
		const HRESULT hr = swap ? swap->ResizeBuffers(3, w, h, hdr ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM,
		                                              tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0)
		                        : DXGI_ERROR_DEVICE_REMOVED;
		log("native: swapchain resized to %ux%u -> 0x%08X", w, h, hr);
		if (FAILED(hr))
			return false;   // (the old size stays the known one: the next Reset to this size tries again)
		width = w;
		height = h;
		return true;
	}

	bool Renderer::swap_onto(ID3D12CommandQueue *onto)
	{
		wait_idle();
		if (!onto || (!swap && (lost_ || !swap_desc_.Width)))
			return false;
		ULONG held = 0;
		if (swap) {
			swap->GetDesc1(&swap_desc_);
			held = swap->Release();   // (DXGI allows one swap chain a window: the old one goes first)
			swap = nullptr;
		}
		const HRESULT hr = make_swap(onto);
		const HRESULT back = FAILED(hr) && onto != queue ? make_swap(queue) : S_OK;   // back on our own queue, as it was
		log("native: swapchain made again on %s -> 0x%08X%s; other programs' holds on the old one: %lu",
			onto == queue ? "our own queue" : "frame generation's queue", hr,
			FAILED(hr) ? (SUCCEEDED(back) && swap ? " (kept on our own queue)" : " (none yet: tried again at Present)") : "", held);
		driver_keys::direct();   // (any driver file loaded since the first swapchain)
		return SUCCEEDED(hr) && swap;
	}

	HRESULT Renderer::make_swap(ID3D12CommandQueue *onto)
	{
#ifdef XI12_SCENE_DEBUG
		if (test_fail_swaps) { --test_fail_swaps; return E_ACCESSDENIED; }   // (what Windows answers while the old one is held)
#endif
		IDXGIFactory2 *factory = nullptr;
		HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
		IDXGISwapChain1 *s1 = nullptr;
		if (SUCCEEDED(hr))
			hr = factory->CreateSwapChainForHwnd(onto, hwnd, &swap_desc_, nullptr, nullptr, &s1);
		if (s1) {
			factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
			s1->QueryInterface(IID_PPV_ARGS(&swap));
			s1->Release();
			swap_tries_ = 0;
			if (swap && hdr && FAILED(hdr_space())) {   // (the new swap chain keeps the format, not the colour space)
				// (buffers that stay 10-bit are still drawn as such: an 8-bit picture copied into them would lose the card)
				hdr = FAILED(swap->ResizeBuffers(3, width, height, DXGI_FORMAT_B8G8R8A8_UNORM, tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0));
				log("native: HDR: the remade swap chain refused HDR10; %s", hdr ? "its buffers stay 10-bit" : "back to SDR");
			}
		}
		if (factory)
			factory->Release();
		return hr;
	}

	// The window's swap chain could not be made (an overlay or a recorder can hold the old one a while; a window has only one).
	// The graphics card is fine, so this is no lost device: the game runs on, and the picture is back once one can be made.
	void Renderer::swap_again()
	{
		const uint64_t now = GetTickCount64();
		if (lost_ || !swap_desc_.Width || now < swap_retry_ || FAILED(dev->GetDeviceRemovedReason()))
			return;
		swap_retry_ = now + 1000;
		const unsigned tries = ++swap_tries_;
		const HRESULT hr = make_swap(queue);
		if (swap) {
			log("native: the window has its picture again (tries: %u)", tries);
			driver_keys::direct();
		} else if (tries == 1 || tries % 60 == 0)
			log("native: the window's picture could not be made again (0x%08X, tries: %u): it stands still while the game runs on. XIris tries "
				"again every second. If it stays so, close programs that draw over the game or record it, or close the game with "
				"/shutdown and start it again", hr, tries);
	}
}
