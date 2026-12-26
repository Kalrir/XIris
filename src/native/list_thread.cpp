// (local zonecull p8) list_thread.hpp.
#include "native.hpp"
#include "list_thread.hpp"
#include "xi.hpp"
#include <atomic>
#include <cstring>
#include <type_traits>
#include <vector>

namespace xi12::native::list_thread
{
	namespace
	{
		using List = ID3D12GraphicsCommandList;
		constexpr uint32_t kSize = 4u << 20, kMask = kSize - 1, kAlign = 16;   // the ring; positions run on and wrap at 2^32
		constexpr uint32_t kBatch = 2048;       // bytes shown to the thread at a time (each showing moves a cache line between cores)
		constexpr int kSpin = 1500;             // looks at an empty ring before the thread sleeps (some 50 us)

		struct alignas(kAlign) Head
		{
			void (*run)(List *, const void *, const void *);   // null: nothing here, on to the ring's start
			List *list;
			uint32_t size, data;                               // the whole piece; where its array starts, from the piece's start
		};
		static_assert(sizeof(Head) == kAlign);

		uint8_t *g_ring = nullptr;
		HANDLE g_thread = nullptr;
		DWORD g_owner = 0;                      // the thread that records (the game's)
		bool g_on = true;
		uint32_t g_write = 0, g_shown_here = 0, g_done_here = 0;   // the game thread's own
		Stats g_stats{};
		alignas(64) std::atomic<uint32_t> g_shown{0};
		alignas(64) std::atomic<uint32_t> g_done{0};
		alignas(64) std::atomic<uint32_t> g_asleep{0};

		void run_to(uint32_t &at, uint32_t to)
		{
			while (at != to)
			{
				const uint8_t *p = g_ring + (at & kMask);
				const Head &h = *reinterpret_cast<const Head *>(p);
				if (h.run)
					h.run(h.list, p + sizeof(Head), p + h.data);
				at += h.size;
			}
		}

		DWORD WINAPI thread_main(void *)
		{
			uint32_t at = 0;
			for (int looks = 0;;)
			{
				uint32_t to = g_shown.load(std::memory_order_acquire);
				if (to != at)
				{
					run_to(at, to);
					g_done.store(at, std::memory_order_release);
					looks = 0;
					continue;
				}
				if (++looks < kSpin)
				{
					YieldProcessor();
					continue;
				}
				looks = 0;
				g_asleep.store(1);
				if (g_shown.load() == at)
					WaitOnAddress(&g_shown, &at, sizeof at, INFINITE);
				g_asleep.store(0);
			}
		}

		void show()
		{
			if (g_shown_here == g_write)
				return;
			g_shown_here = g_write;
			g_shown.store(g_write);
			++g_stats.batches;
			if (g_asleep.load())
			{
				++g_stats.wakes;
				WakeByAddressSingle(&g_shown);
			}
		}

		// Waits until the thread has done everything up to `to` (as positions run). At the process's end Windows has already
		// stopped the thread: then its rest is done here.
		void wait_for(uint32_t to)
		{
			for (uint32_t looks = 1; int32_t((g_done_here = g_done.load(std::memory_order_acquire)) - to) < 0; ++looks)
			{
				YieldProcessor();
				if (!(looks & 0xFFFF) && WaitForSingleObject(g_thread, 0) == WAIT_OBJECT_0)
				{
					uint32_t at = g_done_here;
					run_to(at, g_shown_here);
					g_done.store(at);
				}
			}
		}

		uint8_t *room(uint32_t size)
		{
			uint32_t at = g_write & kMask;
			const uint32_t skip = at + size > kSize ? kSize - at : 0;
			if (g_write + skip + size - g_done_here > kSize)
			{
				show();
				g_done_here = g_done.load(std::memory_order_acquire);
				if (g_write + skip + size - g_done_here > kSize)
					++g_stats.full, wait_for(g_write + skip + size - kSize);
			}
			if (skip)
			{
				*reinterpret_cast<Head *>(g_ring + at) = {nullptr, nullptr, skip, 0};
				g_write += skip;
			}
			return g_ring + (g_write & kMask);
		}

		// One call: `f` (its values held by copy) and, with it, an array's bytes, which f gets back as its second argument.
		template <class F> void push(List *list, const F &f, const void *data = nullptr, size_t bytes = 0)
		{
			static_assert(std::is_trivially_copyable_v<F> && std::is_trivially_destructible_v<F> && alignof(F) <= kAlign);
			const uint32_t start = uint32_t((sizeof(Head) + sizeof(F) + 7) & ~size_t(7));
			const uint32_t size = uint32_t((start + bytes + kAlign - 1) & ~size_t(kAlign - 1));
			uint8_t *p = room(size);
			*reinterpret_cast<Head *>(p) = {[](List *l, const void *call, const void *array) { (*static_cast<const F *>(call))(l, array); }, list, size, start};
			memcpy(p + sizeof(Head), &f, sizeof f);
			if (bytes)
				memcpy(p + start, data, bytes);
			g_write += size;
			++g_stats.calls;
			g_stats.bytes += size;
			if (g_write - g_shown_here >= kBatch)
				show();
		}

		class Recorder;
		std::vector<Recorder *> g_all;

#define ZC_NOW(call) { finish(); return l_->call; }
#define ZC_PUT(call) { if (!g_on) { l_->call; return; } push(l_, [=](List *l, const void *) { l->call; }); }
		uint32_t g_view_writes = 0;             // (views(): a target's descriptor may be another picture's now)
		// What a list has bound: a call that would bind the same again is left out (vkd3d ends the render pass at every
		// OMSetRenderTargets, the same targets or not, and a body's every draw set them).
		struct Bound
		{
			ID3D12PipelineState *pso;
			ID3D12RootSignature *root[2];           // graphics, compute
			UINT64 param[2][32];                    // each root parameter's table, or its view's address; 0: not known
			D3D12_PRIMITIVE_TOPOLOGY topology;
			bool index_known, rt_known, depth;
			D3D12_INDEX_BUFFER_VIEW index;
			uint32_t vertex_known;
			D3D12_VERTEX_BUFFER_VIEW vertex[16];
			UINT targets, viewports, scissors;
			BOOL range;
			uint32_t view_writes;
			D3D12_CPU_DESCRIPTOR_HANDLE target[8], z;
			D3D12_VIEWPORT viewport[4];
			D3D12_RECT scissor[4];
		};
		class Recorder final : public ID3D12GraphicsCommandList
		{
		public:
			explicit Recorder(List *l) : l_(l) { g_all.push_back(this); }
			List *list() const { return l_; }

			HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override
			{
				if (!out) return E_POINTER;
				if (id == __uuidof(IUnknown) || id == __uuidof(ID3D12Object) || id == __uuidof(ID3D12DeviceChild) ||
					id == __uuidof(ID3D12CommandList) || id == __uuidof(ID3D12GraphicsCommandList))
				{
					AddRef();
					*out = this;
					return S_OK;
				}
				*out = nullptr;   // (a later interface would record past the ring)
				return E_NOINTERFACE;
			}
			ULONG STDMETHODCALLTYPE AddRef() override { return ULONG(InterlockedIncrement(&refs_)); }
			ULONG STDMETHODCALLTYPE Release() override
			{
				const LONG n = InterlockedDecrement(&refs_);
				if (!n)
				{
					finish();
					for (auto &r : g_all)
						if (r == this) { r = g_all.back(); g_all.pop_back(); break; }
					l_->Release();
					delete this;
				}
				return ULONG(n);
			}
			HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID g, UINT *n, void *d) override ZC_NOW(GetPrivateData(g, n, d))
			HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID g, UINT n, const void *d) override ZC_NOW(SetPrivateData(g, n, d))
			HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID g, const IUnknown *d) override ZC_NOW(SetPrivateDataInterface(g, d))
			HRESULT STDMETHODCALLTYPE SetName(LPCWSTR n) override ZC_NOW(SetName(n))
			HRESULT STDMETHODCALLTYPE GetDevice(REFIID id, void **d) override ZC_NOW(GetDevice(id, d))
			D3D12_COMMAND_LIST_TYPE STDMETHODCALLTYPE GetType() override { return l_->GetType(); }

			HRESULT STDMETHODCALLTYPE Close() override
			{
				if (!g_on) return l_->Close();
				push(l_, [](List *l, const void *) { said("Close", l->Close()); });
				return S_OK;
			}
			HRESULT STDMETHODCALLTYPE Reset(ID3D12CommandAllocator *a, ID3D12PipelineState *p) override
			{
				forget();
				if (!g_on) return l_->Reset(a, p);
				push(l_, [=](List *l, const void *) { said("Reset", l->Reset(a, p)); });
				return S_OK;
			}
			void STDMETHODCALLTYPE ClearState(ID3D12PipelineState *p) override
			{
				forget();
				ZC_PUT(ClearState(p))
			}
			void STDMETHODCALLTYPE DrawInstanced(UINT n, UINT i, UINT v, UINT s) override ZC_PUT(DrawInstanced(n, i, v, s))
			void STDMETHODCALLTYPE DrawIndexedInstanced(UINT n, UINT i, UINT f, INT b, UINT s) override ZC_PUT(DrawIndexedInstanced(n, i, f, b, s))
			void STDMETHODCALLTYPE Dispatch(UINT x, UINT y, UINT z) override ZC_PUT(Dispatch(x, y, z))
			void STDMETHODCALLTYPE CopyBufferRegion(ID3D12Resource *d, UINT64 da, ID3D12Resource *s, UINT64 sa, UINT64 n) override ZC_PUT(CopyBufferRegion(d, da, s, sa, n))
			void STDMETHODCALLTYPE CopyTextureRegion(const D3D12_TEXTURE_COPY_LOCATION *d, UINT x, UINT y, UINT z, const D3D12_TEXTURE_COPY_LOCATION *s, const D3D12_BOX *b) override
			{
				if (!g_on) { l_->CopyTextureRegion(d, x, y, z, s, b); return; }
				const D3D12_TEXTURE_COPY_LOCATION to = *d, from = *s;
				const bool boxed = b != nullptr;
				const D3D12_BOX box = b ? *b : D3D12_BOX{};
				push(l_, [=](List *l, const void *) { l->CopyTextureRegion(&to, x, y, z, &from, boxed ? &box : nullptr); });
			}
			void STDMETHODCALLTYPE CopyResource(ID3D12Resource *d, ID3D12Resource *s) override ZC_PUT(CopyResource(d, s))
			void STDMETHODCALLTYPE CopyTiles(ID3D12Resource *t, const D3D12_TILED_RESOURCE_COORDINATE *c, const D3D12_TILE_REGION_SIZE *n, ID3D12Resource *b, UINT64 o, D3D12_TILE_COPY_FLAGS f) override ZC_NOW(CopyTiles(t, c, n, b, o, f))
			void STDMETHODCALLTYPE ResolveSubresource(ID3D12Resource *d, UINT ds, ID3D12Resource *s, UINT ss, DXGI_FORMAT f) override ZC_PUT(ResolveSubresource(d, ds, s, ss, f))
			void STDMETHODCALLTYPE IASetPrimitiveTopology(D3D12_PRIMITIVE_TOPOLOGY t) override
			{
				if (keep(bound_.topology, t)) return;
				ZC_PUT(IASetPrimitiveTopology(t))
			}
			void STDMETHODCALLTYPE RSSetViewports(UINT n, const D3D12_VIEWPORT *v) override
			{
				if (n && n <= 4)
				{
					if (bound_.viewports == n && !memcmp(bound_.viewport, v, n * sizeof *v) && !(zc_p2_off & 131072)) return;
					memcpy(bound_.viewport, v, n * sizeof *v);
				}
				bound_.viewports = n <= 4 ? n : 0;
				if (!g_on) { l_->RSSetViewports(n, v); return; }
				push(l_, [=](List *l, const void *a) { l->RSSetViewports(n, static_cast<const D3D12_VIEWPORT *>(a)); }, v, n * sizeof *v);
			}
			void STDMETHODCALLTYPE RSSetScissorRects(UINT n, const D3D12_RECT *r) override
			{
				if (n && n <= 4)
				{
					if (bound_.scissors == n && !memcmp(bound_.scissor, r, n * sizeof *r) && !(zc_p2_off & 131072)) return;
					memcpy(bound_.scissor, r, n * sizeof *r);
				}
				bound_.scissors = n <= 4 ? n : 0;
				if (!g_on) { l_->RSSetScissorRects(n, r); return; }
				push(l_, [=](List *l, const void *a) { l->RSSetScissorRects(n, static_cast<const D3D12_RECT *>(a)); }, r, n * sizeof *r);
			}
			void STDMETHODCALLTYPE OMSetBlendFactor(const FLOAT f[4]) override ZC_NOW(OMSetBlendFactor(f))
			void STDMETHODCALLTYPE OMSetStencilRef(UINT s) override ZC_PUT(OMSetStencilRef(s))
			void STDMETHODCALLTYPE SetPipelineState(ID3D12PipelineState *p) override
			{
				if (keep(bound_.pso, p)) return;
				ZC_PUT(SetPipelineState(p))
			}
			void STDMETHODCALLTYPE ResourceBarrier(UINT n, const D3D12_RESOURCE_BARRIER *b) override
			{
				if (!g_on) { l_->ResourceBarrier(n, b); return; }
				push(l_, [=](List *l, const void *a) { l->ResourceBarrier(n, static_cast<const D3D12_RESOURCE_BARRIER *>(a)); }, b, n * sizeof *b);
			}
			void STDMETHODCALLTYPE ExecuteBundle(ID3D12GraphicsCommandList *b) override { forget(); ZC_NOW(ExecuteBundle(b)) }
			void STDMETHODCALLTYPE SetDescriptorHeaps(UINT n, ID3D12DescriptorHeap *const *h) override
			{
				drop_params(0); drop_params(1);
				if (!g_on) { l_->SetDescriptorHeaps(n, h); return; }
				push(l_, [=](List *l, const void *a) { l->SetDescriptorHeaps(n, static_cast<ID3D12DescriptorHeap *const *>(a)); }, h, n * sizeof *h);
			}
			void STDMETHODCALLTYPE SetComputeRootSignature(ID3D12RootSignature *r) override
			{
				if (keep(bound_.root[1], r)) return;
				drop_params(1);
				ZC_PUT(SetComputeRootSignature(r))
			}
			void STDMETHODCALLTYPE SetGraphicsRootSignature(ID3D12RootSignature *r) override
			{
				if (keep(bound_.root[0], r)) return;
				drop_params(0);
				ZC_PUT(SetGraphicsRootSignature(r))
			}
			void STDMETHODCALLTYPE SetComputeRootDescriptorTable(UINT i, D3D12_GPU_DESCRIPTOR_HANDLE h) override
			{
				if (keep_param(1, i, h.ptr)) return;
				ZC_PUT(SetComputeRootDescriptorTable(i, h))
			}
			void STDMETHODCALLTYPE SetGraphicsRootDescriptorTable(UINT i, D3D12_GPU_DESCRIPTOR_HANDLE h) override
			{
				if (keep_param(0, i, h.ptr)) return;
				ZC_PUT(SetGraphicsRootDescriptorTable(i, h))
			}
			void STDMETHODCALLTYPE SetComputeRoot32BitConstant(UINT i, UINT v, UINT o) override ZC_PUT(SetComputeRoot32BitConstant(i, v, o))
			void STDMETHODCALLTYPE SetGraphicsRoot32BitConstant(UINT i, UINT v, UINT o) override ZC_PUT(SetGraphicsRoot32BitConstant(i, v, o))
			void STDMETHODCALLTYPE SetComputeRoot32BitConstants(UINT i, UINT n, const void *v, UINT o) override
			{
				if (!g_on) { l_->SetComputeRoot32BitConstants(i, n, v, o); return; }
				push(l_, [=](List *l, const void *a) { l->SetComputeRoot32BitConstants(i, n, a, o); }, v, n * size_t(4));
			}
			void STDMETHODCALLTYPE SetGraphicsRoot32BitConstants(UINT i, UINT n, const void *v, UINT o) override
			{
				if (!g_on) { l_->SetGraphicsRoot32BitConstants(i, n, v, o); return; }
				push(l_, [=](List *l, const void *a) { l->SetGraphicsRoot32BitConstants(i, n, a, o); }, v, n * size_t(4));
			}
			void STDMETHODCALLTYPE SetComputeRootConstantBufferView(UINT i, D3D12_GPU_VIRTUAL_ADDRESS v) override
			{
				if (keep_param(1, i, v)) return;
				ZC_PUT(SetComputeRootConstantBufferView(i, v))
			}
			void STDMETHODCALLTYPE SetGraphicsRootConstantBufferView(UINT i, D3D12_GPU_VIRTUAL_ADDRESS v) override
			{
				if (keep_param(0, i, v)) return;
				ZC_PUT(SetGraphicsRootConstantBufferView(i, v))
			}
			void STDMETHODCALLTYPE SetComputeRootShaderResourceView(UINT i, D3D12_GPU_VIRTUAL_ADDRESS v) override
			{
				if (keep_param(1, i, v)) return;
				ZC_PUT(SetComputeRootShaderResourceView(i, v))
			}
			void STDMETHODCALLTYPE SetGraphicsRootShaderResourceView(UINT i, D3D12_GPU_VIRTUAL_ADDRESS v) override
			{
				if (keep_param(0, i, v)) return;
				ZC_PUT(SetGraphicsRootShaderResourceView(i, v))
			}
			void STDMETHODCALLTYPE SetComputeRootUnorderedAccessView(UINT i, D3D12_GPU_VIRTUAL_ADDRESS v) override
			{
				if (keep_param(1, i, v)) return;
				ZC_PUT(SetComputeRootUnorderedAccessView(i, v))
			}
			void STDMETHODCALLTYPE SetGraphicsRootUnorderedAccessView(UINT i, D3D12_GPU_VIRTUAL_ADDRESS v) override
			{
				if (keep_param(0, i, v)) return;
				ZC_PUT(SetGraphicsRootUnorderedAccessView(i, v))
			}
			void STDMETHODCALLTYPE IASetIndexBuffer(const D3D12_INDEX_BUFFER_VIEW *v) override
			{
				if (v && bound_.index_known && !memcmp(&bound_.index, v, sizeof *v) && !(zc_p2_off & 131072)) return;
				if ((bound_.index_known = v != nullptr)) bound_.index = *v;
				if (!g_on) { l_->IASetIndexBuffer(v); return; }
				const bool some = v != nullptr;
				const D3D12_INDEX_BUFFER_VIEW view = v ? *v : D3D12_INDEX_BUFFER_VIEW{};
				push(l_, [=](List *l, const void *) { l->IASetIndexBuffer(some ? &view : nullptr); });
			}
			void STDMETHODCALLTYPE IASetVertexBuffers(UINT s, UINT n, const D3D12_VERTEX_BUFFER_VIEW *v) override
			{
				if (v && n && s + n <= 16)
				{
					const uint32_t bits = ((1u << n) - 1) << s;
					if ((bound_.vertex_known & bits) == bits && !memcmp(bound_.vertex + s, v, n * sizeof *v) && !(zc_p2_off & 131072)) return;
					bound_.vertex_known |= bits;
					memcpy(bound_.vertex + s, v, n * sizeof *v);
				}
				else bound_.vertex_known = 0;
				if (!g_on) { l_->IASetVertexBuffers(s, n, v); return; }
				const bool some = v != nullptr;
				push(l_, [=](List *l, const void *a) { l->IASetVertexBuffers(s, n, some ? static_cast<const D3D12_VERTEX_BUFFER_VIEW *>(a) : nullptr); }, v, v ? n * sizeof *v : 0);
			}
			void STDMETHODCALLTYPE SOSetTargets(UINT s, UINT n, const D3D12_STREAM_OUTPUT_BUFFER_VIEW *v) override ZC_NOW(SOSetTargets(s, n, v))
			void STDMETHODCALLTYPE OMSetRenderTargets(UINT n, const D3D12_CPU_DESCRIPTOR_HANDLE *t, BOOL range, const D3D12_CPU_DESCRIPTOR_HANDLE *z) override
			{
				if (n <= 8 && (t || !n))
				{
					const UINT count = range && n ? 1 : n;
					if (bound_.rt_known && bound_.view_writes == g_view_writes && bound_.targets == n && !bound_.range == !range && bound_.depth == (z != nullptr) &&
						(!z || bound_.z.ptr == z->ptr) && (!count || !memcmp(bound_.target, t, count * sizeof *t)) && !(zc_p2_off & 131072)) return;
					bound_.rt_known = true; bound_.view_writes = g_view_writes; bound_.targets = n; bound_.range = range; bound_.depth = z != nullptr;
					if (z) bound_.z = *z;
					if (count) memcpy(bound_.target, t, count * sizeof *t);
				}
				else bound_.rt_known = false;
				if (!g_on) { l_->OMSetRenderTargets(n, t, range, z); return; }
				const bool depth = z != nullptr;
				const D3D12_CPU_DESCRIPTOR_HANDLE at = z ? *z : D3D12_CPU_DESCRIPTOR_HANDLE{};
				const UINT given = !t ? 0 : range && n ? 1 : n;
				push(l_, [=](List *l, const void *a) { l->OMSetRenderTargets(n, given ? static_cast<const D3D12_CPU_DESCRIPTOR_HANDLE *>(a) : nullptr, range, depth ? &at : nullptr); },
					t, given * sizeof *t);
			}
			void STDMETHODCALLTYPE ClearDepthStencilView(D3D12_CPU_DESCRIPTOR_HANDLE v, D3D12_CLEAR_FLAGS f, FLOAT d, UINT8 s, UINT n, const D3D12_RECT *r) override
			{
				if (!g_on) { l_->ClearDepthStencilView(v, f, d, s, n, r); return; }
				push(l_, [=](List *l, const void *a) { l->ClearDepthStencilView(v, f, d, s, n, n ? static_cast<const D3D12_RECT *>(a) : nullptr); }, r, n * sizeof *r);
			}
			void STDMETHODCALLTYPE ClearRenderTargetView(D3D12_CPU_DESCRIPTOR_HANDLE v, const FLOAT c[4], UINT n, const D3D12_RECT *r) override
			{
				if (!g_on) { l_->ClearRenderTargetView(v, c, n, r); return; }
				struct Colour { FLOAT c[4]; } colour;
				memcpy(colour.c, c, sizeof colour.c);
				push(l_, [=](List *l, const void *a) { l->ClearRenderTargetView(v, colour.c, n, n ? static_cast<const D3D12_RECT *>(a) : nullptr); }, r, n * sizeof *r);
			}
			void STDMETHODCALLTYPE ClearUnorderedAccessViewUint(D3D12_GPU_DESCRIPTOR_HANDLE g, D3D12_CPU_DESCRIPTOR_HANDLE c, ID3D12Resource *r, const UINT v[4], UINT n, const D3D12_RECT *b) override ZC_NOW(ClearUnorderedAccessViewUint(g, c, r, v, n, b))
			void STDMETHODCALLTYPE ClearUnorderedAccessViewFloat(D3D12_GPU_DESCRIPTOR_HANDLE g, D3D12_CPU_DESCRIPTOR_HANDLE c, ID3D12Resource *r, const FLOAT v[4], UINT n, const D3D12_RECT *b) override ZC_NOW(ClearUnorderedAccessViewFloat(g, c, r, v, n, b))
			void STDMETHODCALLTYPE DiscardResource(ID3D12Resource *r, const D3D12_DISCARD_REGION *g) override ZC_NOW(DiscardResource(r, g))
			void STDMETHODCALLTYPE BeginQuery(ID3D12QueryHeap *h, D3D12_QUERY_TYPE t, UINT i) override ZC_PUT(BeginQuery(h, t, i))
			void STDMETHODCALLTYPE EndQuery(ID3D12QueryHeap *h, D3D12_QUERY_TYPE t, UINT i) override ZC_PUT(EndQuery(h, t, i))
			void STDMETHODCALLTYPE ResolveQueryData(ID3D12QueryHeap *h, D3D12_QUERY_TYPE t, UINT i, UINT n, ID3D12Resource *d, UINT64 o) override ZC_PUT(ResolveQueryData(h, t, i, n, d, o))
			void STDMETHODCALLTYPE SetPredication(ID3D12Resource *b, UINT64 o, D3D12_PREDICATION_OP p) override ZC_PUT(SetPredication(b, o, p))
			void STDMETHODCALLTYPE SetMarker(UINT m, const void *d, UINT n) override ZC_NOW(SetMarker(m, d, n))
			void STDMETHODCALLTYPE BeginEvent(UINT m, const void *d, UINT n) override ZC_NOW(BeginEvent(m, d, n))
			void STDMETHODCALLTYPE EndEvent() override ZC_NOW(EndEvent())
			void STDMETHODCALLTYPE ExecuteIndirect(ID3D12CommandSignature *s, UINT n, ID3D12Resource *a, UINT64 ao, ID3D12Resource *c, UINT64 co) override
			{
				bound_.vertex_known = 0; bound_.index_known = false; drop_params(0); drop_params(1);   // (its arguments may set any of them)
				ZC_PUT(ExecuteIndirect(s, n, a, ao, c, co))
			}

		private:
			static void said(const char *what, HRESULT hr)   // (the recording thread: the first failures only)
			{
				static int times = 0;
				if (FAILED(hr) && times < 5)
					++times, log("list thread: %s -> 0x%08X", what, unsigned(hr));
			}
			template <class T> static bool keep(T &had, const T &now)   // true: bound already
			{
				if (had == now && !(zc_p2_off & 131072)) return true;
				had = now;
				return false;
			}
			bool keep_param(int point, UINT i, UINT64 v) { return i < 32 && v && keep(bound_.param[point][i], v); }
			void drop_params(int point) { memset(bound_.param[point], 0, sizeof bound_.param[point]); }
			void forget() { bound_ = {}; }
			Bound bound_{};
			List *const l_;   // (its reference is ours)
			volatile LONG refs_ = 1;
		};
#undef ZC_NOW
#undef ZC_PUT

		// The queue's stand-in (queue()): what a submission puts on the queue goes through the ring behind the lists it needs, so
		// the game thread need not wait until they are recorded. One queue, the renderer's; never freed.
		bool threaded() { return g_thread && g_on && !(zc_p2_off & 524288); }
		bool g_signal_failed = false;           // (the recording thread's: a hand-off that never reached the helper is not waited for)
		class Queue final : public ID3D12CommandQueue
		{
		public:
			ID3D12CommandQueue *q = nullptr;
			HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override { return now()->QueryInterface(id, out); }
			ULONG STDMETHODCALLTYPE AddRef() override { return q->AddRef(); }
			ULONG STDMETHODCALLTYPE Release() override { return now()->Release(); }
			HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID g, UINT *n, void *d) override { return now()->GetPrivateData(g, n, d); }
			HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID g, UINT n, const void *d) override { return now()->SetPrivateData(g, n, d); }
			HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID g, const IUnknown *d) override { return now()->SetPrivateDataInterface(g, d); }
			HRESULT STDMETHODCALLTYPE SetName(LPCWSTR n) override { return now()->SetName(n); }
			HRESULT STDMETHODCALLTYPE GetDevice(REFIID id, void **d) override { return now()->GetDevice(id, d); }
			void STDMETHODCALLTYPE UpdateTileMappings(ID3D12Resource *r, UINT n, const D3D12_TILED_RESOURCE_COORDINATE *c, const D3D12_TILE_REGION_SIZE *s, ID3D12Heap *h,
				UINT m, const D3D12_TILE_RANGE_FLAGS *f, const UINT *o, const UINT *t, D3D12_TILE_MAPPING_FLAGS g) override { now()->UpdateTileMappings(r, n, c, s, h, m, f, o, t, g); }
			void STDMETHODCALLTYPE CopyTileMappings(ID3D12Resource *d, const D3D12_TILED_RESOURCE_COORDINATE *dc, ID3D12Resource *s, const D3D12_TILED_RESOURCE_COORDINATE *sc,
				const D3D12_TILE_REGION_SIZE *n, D3D12_TILE_MAPPING_FLAGS f) override { now()->CopyTileMappings(d, dc, s, sc, n, f); }
			void STDMETHODCALLTYPE SetMarker(UINT m, const void *d, UINT n) override { now()->SetMarker(m, d, n); }
			void STDMETHODCALLTYPE BeginEvent(UINT m, const void *d, UINT n) override { now()->BeginEvent(m, d, n); }
			void STDMETHODCALLTYPE EndEvent() override { now()->EndEvent(); }
			HRESULT STDMETHODCALLTYPE GetTimestampFrequency(UINT64 *f) override { return now()->GetTimestampFrequency(f); }
			HRESULT STDMETHODCALLTYPE GetClockCalibration(UINT64 *g, UINT64 *c) override { return now()->GetClockCalibration(g, c); }
			D3D12_COMMAND_QUEUE_DESC STDMETHODCALLTYPE GetDesc() override { return q->GetDesc(); }

			void STDMETHODCALLTYPE ExecuteCommandLists(UINT n, ID3D12CommandList *const *l) override
			{
				if (!threaded()) { now()->ExecuteCommandLists(n, l); return; }
				ID3D12CommandQueue *to = q;
				push(nullptr, [=](List *, const void *a) { to->ExecuteCommandLists(n, static_cast<ID3D12CommandList *const *>(a)); }, l, n * sizeof *l);
				show();
			}
			HRESULT STDMETHODCALLTYPE Signal(ID3D12Fence *f, UINT64 v) override
			{
				if (!threaded()) return now()->Signal(f, v);
				ID3D12CommandQueue *to = q;
				f->AddRef();   // (its caller may let it go before the thread is here)
				push(nullptr, [=](List *, const void *) { g_signal_failed = FAILED(to->Signal(f, v)); f->Release(); });
				show();
				return S_OK;
			}
			HRESULT STDMETHODCALLTYPE Wait(ID3D12Fence *f, UINT64 v) override
			{
				if (!threaded()) return now()->Wait(f, v);
				ID3D12CommandQueue *to = q;
				f->AddRef();
				push(nullptr, [=](List *, const void *) { if (!g_signal_failed) to->Wait(f, v); f->Release(); });
				show();
				return S_OK;
			}

		private:
			ID3D12CommandQueue *now() { finish(); return q; }
		};
		Queue g_queue;

		bool start()
		{
			static bool tried = false;
			if (tried)
				return g_thread != nullptr;
			tried = true;
			g_owner = GetCurrentThreadId();
			if (!cfg_int("native.record_thread", 1))
			{
				log("list thread: off in xiris.ini (native.record_thread = 0)");
				return false;
			}
			g_ring = static_cast<uint8_t *>(VirtualAlloc(nullptr, kSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
			if (g_ring)
				g_thread = CreateThread(nullptr, 0, thread_main, nullptr, 0, nullptr);
			log("list thread: %s", g_thread ? "started: the game thread's command lists are recorded there" : "could not be made: recorded on the game thread");
			return g_thread != nullptr;
		}
	}

	void wrap(List *&list)
	{
		if (list && real(list) == list && start())
			list = new Recorder(list);
	}

	ID3D12CommandList *real(ID3D12CommandList *list)
	{
		for (Recorder *r : g_all)
			if (static_cast<ID3D12CommandList *>(r) == list)
				return r->list();
		return list;
	}

	void finish()
	{
		if (g_done_here == g_write)
			return;
		show();
		LARGE_INTEGER a, b, f;
		QueryPerformanceCounter(&a);
		wait_for(g_write);
		QueryPerformanceCounter(&b);
		QueryPerformanceFrequency(&f);
		++g_stats.finishes;
		g_stats.finish_ms += double(b.QuadPart - a.QuadPart) * 1000.0 / double(f.QuadPart);
	}

	ID3D12CommandQueue *queue(ID3D12CommandQueue *q)
	{
		if (!g_thread)
			return q;
		g_queue.q = q;
		return &g_queue;
	}

	uint32_t mark()
	{
		show();
		return g_write;
	}

	void passed(uint32_t to)
	{
		for (uint32_t looks = 1; int32_t(g_done.load(std::memory_order_acquire) - to) < 0; ++looks)
			if (looks & 0xFFF)
				YieldProcessor();
			else
				Sleep(0);
	}

	void before_sleep()
	{
		if (g_thread && g_done.load(std::memory_order_acquire) != g_write && WaitForSingleObject(g_thread, 0) == WAIT_OBJECT_0)
			finish();
	}

	ID3D12Device *views(ID3D12Device *dev)
	{
		++g_view_writes;
		if (g_thread && GetCurrentThreadId() == g_owner)
			finish();
		return dev;
	}

	void enable(bool on)
	{
		if (!g_thread || on == g_on)
			return;
		finish();
		g_on = on;
	}

	Stats take()
	{
		const Stats s = g_stats;
		g_stats = {};
		return s;
	}
}
