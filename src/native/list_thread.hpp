// (local zonecull p8) The game thread's command lists recorded by a thread of their own. Each D3D12 call made while a frame
// is recorded costs the game thread the whole way through vkd3d, Wine's 32-bit calls and the driver; in a crowd that was
// a third of its time. The renderer's lists are stand-ins instead (Recorder, list_thread.cpp): a call is copied into a ring
// and the thread makes it on the real list, in the same order, one thread for all of them. A call nobody needs quickly has
// no copy of its own: it waits for the ring to run dry and goes straight on.
// (wx36) The submission itself goes the same way: queue() is the queue's stand-in, whose ExecuteCommandLists, Signal and Wait
// follow the lists through the ring. In a crowd the game thread stood 0.35 ms a frame until the thread had caught up.
// Rules: finish() before the queue is used past its stand-in, passed() before another thread does (Present); views() for a device about to write a render-target or depth view (those
// are read when the call is made on the real list, not when it is recorded here). Everything else a call names (resources,
// pipelines, tables, upload memory) already lives until the submission's fence.
// Off: native.record_thread = 0 in xiris.ini, or zc-p8rec.off beside d3d8.dll (read while playing); zc-p12queue.off: the submission only.
#pragma once
#include <cstdint>

struct ID3D12GraphicsCommandList;
struct ID3D12CommandList;
struct ID3D12Device;
struct ID3D12CommandQueue;

namespace xi12::native::list_thread
{
	void wrap(ID3D12GraphicsCommandList *&list);      // a new, closed list replaced by its stand-in (once each; the list as it is when the thread cannot be made)
	ID3D12CommandList *real(ID3D12CommandList *list);  // the list behind a stand-in, or the list itself
	void finish();                                     // every call made so far is on its real list
	ID3D12CommandQueue *queue(ID3D12CommandQueue *q);  // the queue's stand-in (the recording thread's callers only), or the queue itself without the thread
	uint32_t mark();                                   // where the calls made so far end ...
	void passed(uint32_t mark);                        // ... and, on any other thread: waits until they are made
	void before_sleep();                               // before a wait for the card: at the process's end the thread is gone, and its rest is done here
	ID3D12Device *views(ID3D12Device *dev);            // the same device, after finish() (the recording thread's callers only)
	void enable(bool on);                              // off: calls go straight on
	struct Stats { uint64_t calls, bytes, batches, wakes, finishes; double finish_ms; uint64_t full; };
	Stats take();                                      // since the last take()
}
