/**
 * @file fsblockpool.cpp
 * @brief FSPerfPooledAllocator: blocks kept for reuse by size class, off the process heap's lock.
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2026, The Phoenix Firestorm Project, Inc.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License only.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 *
 * The Phoenix Firestorm Project, Inc., 1831 Oakwood Drive, Fairmont, Minnesota 56031-3225 USA
 * http://www.firestormviewer.org
 * $/LicenseInfo$
 */

#include "linden_common.h"

#include "fsblockpool.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <vector>
#include "llmemory.h"
#include "llapp.h"      // isExiting
#include "llthread.h"   // on_main_thread
#include "workqueue.h"  // main thread frees on a worker

namespace
{
    constexpr U64 MAGIC = 0x4C4F4F504B4C4246ull;   // "FBLKPOOL"
    constexpr size_t HEADER = 64;                   // before every block; the data stays 64 byte aligned
    constexpr size_t SMALL = 4096;                  // up to this the C runtime's low-fragmentation heap is fast already
    constexpr U32 CLASSES = 60;                     // four a doubling from 4 KB: up to 4096 << 14 (64 MB) and a bit
    constexpr U32 NO_CLASS = 0xFFFFFFFFu;           // straight from the C runtime, back to it
    constexpr U32 THREAD_BLOCKS = 4;                // a thread keeps up to this many of a class
    constexpr size_t THREAD_BYTES = 8u << 20;       // and up to this much in all
    constexpr S64 IDLE_MS = 10000;                  // a class unused this long gives its shared cache back

    struct Header
    {
        U64 mMagic;
        U32 mClass;
        U32 mPad;
        size_t mCapacity;   // usable bytes after the header
        Header* mNext;      // in a cache
    };
    static_assert(sizeof(Header) <= HEADER, "the header must fit before the data");

    size_t sCapacity[CLASSES];

    struct Shared
    {
        std::atomic_flag mLock = ATOMIC_FLAG_INIT;
        Header* mHead = nullptr;
        U64 mBytes = 0;
        std::atomic<S64> mLastUse{ 0 };
    };
    Shared sShared[CLASSES];

    std::atomic<bool> sEnabled{ false };
    std::atomic<U64> sLimit{ 256ull << 20 };
    std::atomic<U64> sSharedBytes{ 0 };
    std::atomic<U64> sAllocations{ 0 };
    std::atomic<U64> sFromCache{ 0 };
    std::atomic<U64> sDirect{ 0 };

    struct InitClasses
    {
        InitClasses()
        {
            for (U32 k = 0; k < CLASSES; ++k)
            {
                sCapacity[k] = ((size_t)SMALL << (k / 4)) * (4 + (k % 4)) / 4;
            }
        }
    };
    InitClasses sInitClasses;

    S64 now_ms()
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    struct SpinLock
    {
        std::atomic_flag& mFlag;
        explicit SpinLock(std::atomic_flag& flag) : mFlag(flag)
        {
            while (mFlag.test_and_set(std::memory_order_acquire))
            {
                std::this_thread::yield();  // held for a few instructions: give the holder the core if it was preempted
            }
        }
        ~SpinLock() { mFlag.clear(std::memory_order_release); }
    };

    U32 class_for(size_t size)
    {
        for (U32 k = 0; k < CLASSES; ++k)
        {
            if (sCapacity[k] >= size)
            {
                return k;
            }
        }
        return NO_CLASS;
    }

    void* data_of(Header* h)
    {
        return reinterpret_cast<U8*>(h) + HEADER;
    }

    Header* raw_allocate(size_t capacity, U32 cls)
    {
        void* base = ll_aligned_malloc<HEADER>(HEADER + capacity);
        if (!base)
        {
            return nullptr;
        }
        Header* h = reinterpret_cast<Header*>(base);
        h->mMagic = MAGIC;
        h->mClass = cls;
        h->mPad = 0;
        h->mCapacity = capacity;
        h->mNext = nullptr;
        return h;
    }

    void raw_free(Header* h)
    {
        h->mMagic = 0;
        ll_aligned_free<HEADER>(h);
    }

    // Blocks the main thread gives back to the C runtime are freed on a "General" worker, a batch at a time. A
    // region going (thousands of vertex buffers' CPU copies) overflowed the shared caches, and each free past
    // that took the process heap's lock from the main thread while the decode and mesh threads held it: up to
    // 2.4 s in one frame. Only the main thread touches the batch.
    constexpr size_t LATER_BLOCKS = 128;
    constexpr size_t LATER_BYTES = 32u << 20;
    // never destroyed: blocks are released during static destruction too (and then freed in place)
    std::vector<Header*>& sLater = *new std::vector<Header*>();
    size_t sLaterBytes = 0;

    void free_batch(std::vector<Header*>&& batch)
    {
        if (batch.empty())
        {
            return;
        }
        if (auto queue = LL::WorkQueue::getInstance("General"))
        {
            auto owned = std::make_shared<std::vector<Header*>>(std::move(batch));
            if (queue->post([owned]() { for (Header* h : *owned) { raw_free(h); } }))
            {
                return;
            }
            batch = std::move(*owned);
        }
        for (Header* h : batch)
        {
            raw_free(h); // no worker (shutting down)
        }
    }

    void flush_later()
    {
        std::vector<Header*> batch;
        batch.swap(sLater);
        sLaterBytes = 0;
        free_batch(std::move(batch));
    }

    // raw_free, from the main thread through the batch for blocks the low-fragmentation heap doesn't serve
    void release_to_runtime(Header* h)
    {
        if (h->mCapacity <= SMALL || !on_main_thread() || LLApp::isExiting())
        {
            raw_free(h);
            return;
        }
        sLater.push_back(h);
        sLaterBytes += h->mCapacity;
        if (sLater.size() >= LATER_BLOCKS || sLaterBytes >= LATER_BYTES)
        {
            flush_later();
        }
    }

    // Into the shared cache of its class, or back to the C runtime over the limit
    void to_shared(Header* h)
    {
        const U32 k = h->mClass;
        const size_t cap = h->mCapacity;
        if (!sEnabled.load(std::memory_order_relaxed) ||
            sSharedBytes.load(std::memory_order_relaxed) + cap > sLimit.load(std::memory_order_relaxed))
        {
            release_to_runtime(h);
            return;
        }
        Shared& s = sShared[k];
        {
            SpinLock lock(s.mLock);
            h->mNext = s.mHead;
            s.mHead = h;
            s.mBytes += cap;
        }
        sSharedBytes.fetch_add(cap, std::memory_order_relaxed);
    }

    // The freeing thread's own cache: no lock at all
    // Only on threads that allocate here: a thread that only frees (the workers FSFreeLater hands frees to) would
    // keep its blocks for good, as nothing on it takes them back.
    thread_local bool tCacheGone = false;   // trivially destructible: still readable after tCache's destructor ran

    struct ThreadCache
    {
        Header* mHead[CLASSES] = {};
        U32 mCount[CLASSES] = {};
        size_t mBytes = 0;
        bool mAllocates = false;

        // every block to the shared caches (or the C runtime)
        void drain()
        {
            for (U32 k = 0; k < CLASSES; ++k)
            {
                while (Header* h = mHead[k])
                {
                    mHead[k] = h->mNext;
                    to_shared(h);
                }
                mCount[k] = 0;
            }
            mBytes = 0;
        }

        ~ThreadCache()
        {
            drain();
            tCacheGone = true;  // a release later in this thread's teardown goes to the shared caches
        }
    };
    thread_local ThreadCache tCache;
}

namespace FSBlockPool
{
    void* allocate(size_t size)
    {
        if (size == 0)
        {
            size = 1;
        }
        const bool on = sEnabled.load(std::memory_order_relaxed);
        if (!on && !tCacheGone && tCache.mBytes)
        {
            tCache.drain(); // pooling was turned off: what this thread kept goes back
        }
        const U32 k = (on && size > SMALL) ? class_for(size) : NO_CLASS;
        if (k == NO_CLASS)
        {
            sDirect.fetch_add(1, std::memory_order_relaxed);
            Header* h = raw_allocate(size, NO_CLASS);
            return h ? data_of(h) : nullptr;
        }
        sAllocations.fetch_add(1, std::memory_order_relaxed);
        if (tCacheGone)
        {
            Header* h = raw_allocate(sCapacity[k], k);
            return h ? data_of(h) : nullptr;
        }
        ThreadCache& tc = tCache;
        tc.mAllocates = true;
        if (Header* h = tc.mHead[k])
        {
            tc.mHead[k] = h->mNext;
            --tc.mCount[k];
            tc.mBytes -= h->mCapacity;
            sFromCache.fetch_add(1, std::memory_order_relaxed);
            return data_of(h);
        }
        Shared& s = sShared[k];
        s.mLastUse.store(now_ms(), std::memory_order_relaxed);
        Header* h = nullptr;
        {
            SpinLock lock(s.mLock);
            h = s.mHead;
            if (h)
            {
                s.mHead = h->mNext;
                s.mBytes -= h->mCapacity;
            }
        }
        if (h)
        {
            sSharedBytes.fetch_sub(h->mCapacity, std::memory_order_relaxed);
            sFromCache.fetch_add(1, std::memory_order_relaxed);
            return data_of(h);
        }
        h = raw_allocate(sCapacity[k], k);
        return h ? data_of(h) : nullptr;
    }

    void release(void* block)
    {
        if (!block)
        {
            return;
        }
        Header* h = reinterpret_cast<Header*>(reinterpret_cast<U8*>(block) - HEADER);
        llassert_always(h->mMagic == MAGIC);    // only blocks from allocate(): anything else is a mismatched free
        if (h->mClass == NO_CLASS || !sEnabled.load(std::memory_order_relaxed))
        {
            release_to_runtime(h);
            return;
        }
        const U32 k = h->mClass;
        if (tCacheGone)
        {
            to_shared(h);
            return;
        }
        ThreadCache& tc = tCache;
        if (tc.mAllocates && tc.mCount[k] < THREAD_BLOCKS && tc.mBytes + h->mCapacity <= THREAD_BYTES)
        {
            h->mNext = tc.mHead[k];
            tc.mHead[k] = h;
            ++tc.mCount[k];
            tc.mBytes += h->mCapacity;
            return;
        }
        to_shared(h);
    }

    void setEnabled(bool on)
    {
        sEnabled.store(on, std::memory_order_relaxed);
    }

    bool enabled()
    {
        return sEnabled.load(std::memory_order_relaxed);
    }

    void setLimitMB(U32 mb)
    {
        sLimit.store((U64)mb << 20, std::memory_order_relaxed);
    }

    void trim()
    {
        const bool on = sEnabled.load(std::memory_order_relaxed);
        const S64 now = now_ms();
        for (U32 k = 0; k < CLASSES; ++k)
        {
            Shared& s = sShared[k];
            if (on && now - s.mLastUse.load(std::memory_order_relaxed) < IDLE_MS)
            {
                continue;
            }
            Header* list = nullptr;
            U64 bytes = 0;
            {
                SpinLock lock(s.mLock);
                list = s.mHead;
                bytes = s.mBytes;
                s.mHead = nullptr;
                s.mBytes = 0;
            }
            if (bytes)
            {
                sSharedBytes.fetch_sub(bytes, std::memory_order_relaxed);
            }
            while (list)
            {
                Header* next = list->mNext;
                release_to_runtime(list);
                list = next;
            }
        }
        if (on_main_thread())
        {
            flush_later(); // what's left of the batch goes now, not with the next region
        }
    }

    Stats takeStats()
    {
        Stats st;
        st.mAllocations = sAllocations.exchange(0, std::memory_order_relaxed);
        st.mFromCache = sFromCache.exchange(0, std::memory_order_relaxed);
        st.mDirect = sDirect.exchange(0, std::memory_order_relaxed);
        st.mCachedBytes = sSharedBytes.load(std::memory_order_relaxed);
        return st;
    }
}
