/**
 * @file llvertexbuffer.cpp
 * @brief LLVertexBuffer implementation
 *
 * $LicenseInfo:firstyear=2003&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2010, Linden Research, Inc.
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
 * Linden Research, Inc., 945 Battery Street, San Francisco, CA  94111  USA
 * $/LicenseInfo$
 */

#include "linden_common.h"

#include "llfasttimer.h"
#include "llsys.h"
#include "llvertexbuffer.h"
#include "fsglstream.h" // <FS:Trish/> FSRenderThread
#include "workqueue.h" // <FS:Trish/> pool frees on a worker thread
#include <memory> // <FS:Trish/>
#include <atomic> // <FS:Trish/>
#include <mutex> // <FS:Trish/>
#include "llthread.h" // <FS:Trish/> on_main_thread
#include "llformat.h" // <FS:Trish/> FSPerfGeometryStoreVerify
// #include "llrender.h"
#include "llglheaders.h"
#include "llrender.h"
#include "llvector4a.h"
#include "llshadermgr.h"
#include "llglslshader.h"
#include "llmemory.h"
#include <glm/gtc/type_ptr.hpp>
#include <atomic> // </FS:Beq> Unique layout identities across render threads. <FS:Trish/> Also parallel geometry

//Next Highest Power Of Two
//helper function, returns first number > v that is a power of 2, or v if v is already a power of 2
U32 nhpo2(U32 v)
{
    U32 r = 1;
    while (r < v) {
        r *= 2;
    }
    return r;
}

//which power of 2 is i?
//assumes i is a power of 2 > 0
U32 wpo2(U32 i)
{
    llassert(i > 0);
    llassert(nhpo2(i) == i);

    U32 r = 0;

    while (i >>= 1) ++r;

    return r;
}

struct CompareMappedRegion
{
    bool operator()(const LLVertexBuffer::MappedRegion& lhs, const LLVertexBuffer::MappedRegion& rhs)
    {
        return lhs.mStart < rhs.mStart;
    }
};

#define ENABLE_GL_WORK_QUEUE 0

#if ENABLE_GL_WORK_QUEUE

#define THREAD_COUNT 1

//============================================================================

// High performance WorkQueue for usage in real-time rendering work
class GLWorkQueue
{
public:
    using Work = std::function<void()>;

    GLWorkQueue();

    void post(const Work& value);

    size_t size();

    bool done();

    // Get the next element from the queue
    Work pop();

    void runOne();

    bool runPending();

    void runUntilClose();

    void close();

    bool isClosed();

    void syncGL();

private:
    std::mutex mMutex;
    std::condition_variable mCondition;
    std::queue<Work> mQueue;
    bool mClosed = false;
};

GLWorkQueue::GLWorkQueue()
{

}

void GLWorkQueue::syncGL()
{
    /*if (mSync)
    {
        std::lock_guard<std::mutex> lock(mMutex);
        glWaitSync(mSync, 0, GL_TIMEOUT_IGNORED);
        mSync = 0;
    }*/
}

size_t GLWorkQueue::size()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_THREAD;
    std::lock_guard<std::mutex> lock(mMutex);
    return mQueue.size();
}

bool GLWorkQueue::done()
{
    return size() == 0 && isClosed();
}

void GLWorkQueue::post(const GLWorkQueue::Work& value)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_THREAD;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mQueue.push(std::move(value));
    }

    mCondition.notify_one();
}

// Get the next element from the queue
GLWorkQueue::Work GLWorkQueue::pop()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_THREAD;
    // Lock the mutex
    {
        std::unique_lock<std::mutex> lock(mMutex);

        // Wait for a new element to become available or for the queue to close
        {
            mCondition.wait(lock, [=] { return !mQueue.empty() || mClosed; });
        }
    }

    Work ret;

    {
        std::lock_guard<std::mutex> lock(mMutex);

        // Get the next element from the queue
        if (mQueue.size() > 0)
        {
            ret = mQueue.front();
            mQueue.pop();
        }
        else
        {
            ret = []() {};
        }
    }

    return ret;
}

void GLWorkQueue::runOne()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_THREAD;
    Work w = pop();
    w();
    //mSync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
}

void GLWorkQueue::runUntilClose()
{
    while (!isClosed())
    {
        runOne();
    }
}

void GLWorkQueue::close()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_THREAD;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mClosed = true;
    }

    mCondition.notify_all();
}

bool GLWorkQueue::isClosed()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_THREAD;
    std::lock_guard<std::mutex> lock(mMutex);
    return mClosed;
}

#include "llwindow.h"


class LLGLWorkerThread : public LLThread
{
public:
    LLGLWorkerThread(const std::string& name, GLWorkQueue* queue, LLWindow* window)
        : LLThread(name)
    {
        mWindow = window;
        mContext = mWindow->createSharedContext();
        mQueue = queue;
    }

    void run() override
    {
        mWindow->makeContextCurrent(mContext);
        gGL.init(false);
        LL_PROFILER_GPU_CONTEXT_NS("LLGLWorker Context", 18);
        mQueue->runUntilClose();
        gGL.shutdown();
        mWindow->destroySharedContext(mContext);
    }

    GLWorkQueue* mQueue;
    LLWindow* mWindow;
    void* mContext = nullptr;
};


static LLGLWorkerThread* sVBOThread[THREAD_COUNT];
static GLWorkQueue* sQueue = nullptr;

#endif

// <FS:Trish> FSPerfPooledAllocator (llcommon/fsblockpool.h): every CPU copy of a vertex or index buffer, the VBO pool's
// and the geometry store's, is allocated and freed in this file, below this point only. While an area loads they come
// and go by the thousand, and each large one waited on the process heap's lock, which the texture, mesh and HTTP
// threads were taking at the same time (stalls of a second on arrival). Here they come from the block pool's caches.
// The pairs stay matched: both names are redirected for the whole rest of the file. (Outside ENABLE_GL_WORK_QUEUE, which
// is off: inside it, the redirect was compiled out and the pool never ran.)
#include "fsblockpool.h"
#define ll_aligned_malloc_16(size) FSBlockPool::allocate(size)
#define ll_aligned_free_16(ptr) FSBlockPool::release(ptr)
// </FS:Trish>

//============================================================================
// Pool of reusable VertexBuffer state

// batch calls to glGenBuffers
static GLuint gen_buffer()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_VERTEX;

    GLuint ret = 0;
    constexpr U32 pool_size = 4096;

    // <FS:Trish> FSRenderThread: the stream serves names from its own pools, refilled ahead without waiting, in
    // batches of up to 256. A batch of 4096 here could never come from them: every refill of this pool waited
    // for the render thread to replay everything queued (and the AMD path below drained its pool about 8 times).
    if (FSGLStream::isRecording())
    {
        if (gGLManager.mHasDSA)
        {
            glCreateBuffers(1, &ret);
        }
        else
        {
            glGenBuffers(1, &ret);
        }
        return ret;
    }
    // </FS:Trish>

    thread_local static GLuint sNamePool[pool_size];
    thread_local static U32 sIndex = 0;

    if (sIndex == 0)
    {
        LL_PROFILE_ZONE_NAMED_CATEGORY_VERTEX("gen buffer");
        sIndex = pool_size;
#if !LL_DARWIN
        if (!gGLManager.mIsAMD)
        {
            // <FS:Trish> OpenGL DSA (fe85b9f7a70)
            //glGenBuffers(pool_size, sNamePool);
            if (gGLManager.mHasDSA)
            {
                glCreateBuffers(pool_size, sNamePool);
            }
            else
            {
                glGenBuffers(pool_size, sNamePool);
            }
            // </FS:Trish>
        }
        else
#endif
        { // work around for AMD driver bug
            for (U32 i = 0; i < pool_size; ++i)
            {
                // <FS:Trish> OpenGL DSA (fe85b9f7a70)
                //glGenBuffers(1, sNamePool + i);
                if (gGLManager.mHasDSA)
                {
                    glCreateBuffers(1, sNamePool + i);
                }
                else
                {
                    glGenBuffers(1, sNamePool + i);
                }
                // </FS:Trish>
            }
        }
    }

    ret = sNamePool[--sIndex];
    return ret;
}

static void delete_buffers(S32 count, GLuint* buffers)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_VERTEX;
    // wait a few frames before actually deleting the buffers to avoid
    // synchronization issues with the GPU
    constexpr U32 BUCKET_COUNT = 4;
    static std::vector<GLuint> sFreeList[BUCKET_COUNT];

    if (gGLManager.mInited)
    {
        // Move current frame to free list
        U32 idx = LLImageGL::sFrameCount % BUCKET_COUNT;

        for (S32 i = 0; i < count; ++i)
        {
            sFreeList[idx].push_back(buffers[i]);
        }

        // Clear frame -3 (equals +1), this idx will be written over on the next call
        idx = (LLImageGL::sFrameCount + 1) % BUCKET_COUNT;

        if (!sFreeList[idx].empty())
        {
            // <FS:Trish> the trackers must not take a deleted name for bound (see fsForgetDeletedBuffer)
            if (on_main_thread())
            {
                for (GLuint name : sFreeList[idx])
                {
                    LLVertexBuffer::fsForgetDeletedBuffer(name);
                }
            }
            // </FS:Trish>
            glDeleteBuffers((GLsizei)sFreeList[idx].size(), sFreeList[idx].data());
            sFreeList[idx].resize(0);
        }
    }
}


#define ANALYZE_VBO_POOL 0

// VBO Pool interface
class LLVBOPool
{
    public:
    virtual ~LLVBOPool() = default;
    virtual void allocate(GLenum type, U32 size, GLuint& name, U8*& data) = 0;
    virtual void free(GLenum type, U32 size, GLuint name, U8* data) = 0;
    virtual U64 getVramBytesUsed() = 0;
    // <FS:Trish> FSVertexMemory log: what the buffers asked for, what they hold (rounded up to the pool's
    // sizes), and what freed buffers kept for reuse hold. FSVBOPoolTightKeepSeconds: frees the kept buffers
    // older than keep_seconds; how many, and their bytes in freed_bytes.
    virtual void fsGetStats(U64& asked, U64& held, U64& cached) = 0;
    virtual U32 fsTrim(F32 keep_seconds, U64& freed_bytes) { freed_bytes = 0; return 0; }
    // </FS:Trish>
};

// VBO Pool for Apple GPUs (as in M1/M2 etc, not Intel macs)
// Effectively disables VBO pooling
class LLAppleVBOPool final: public LLVBOPool
{
public:
    U64 mAllocated = 0;

    U64 getVramBytesUsed() override
    {
        return mAllocated;
    }

    // <FS:Trish> FSVertexMemory: no pooling here
    void fsGetStats(U64& asked, U64& held, U64& cached) override
    {
        asked = mAllocated;
        held = mAllocated;
        cached = 0;
    }
    // </FS:Trish>

    void allocate(GLenum type, U32 size, GLuint& name, U8*& data) override
    {
        LL_PROFILE_ZONE_SCOPED_CATEGORY_VERTEX;
        STOP_GLERROR;
        llassert(type == GL_ARRAY_BUFFER || type == GL_ELEMENT_ARRAY_BUFFER);
        llassert(name == 0); // non zero name indicates a gl name that wasn't freed
        llassert(data == nullptr);  // non null data indicates a buffer that wasn't freed
        llassert(size >= 2);  // any buffer size smaller than a single index is nonsensical

        mAllocated += size;

        { //allocate a new buffer
            LL_PROFILE_GPU_ZONE("vbo alloc");
            // ON OS X, we don't allocate a VBO until the last possible moment
            // in unmapBuffer
            data = (U8*) ll_aligned_malloc_16(size);
            STOP_GLERROR;
        }
    }

    void free(GLenum type, U32 size, GLuint name, U8* data) override
    {
        LL_PROFILE_ZONE_SCOPED_CATEGORY_VERTEX;
        llassert(type == GL_ARRAY_BUFFER || type == GL_ELEMENT_ARRAY_BUFFER);
        llassert(size >= 2);

        if (data)
        {
            ll_aligned_free_16(data);
        }

        mAllocated -= size;
        STOP_GLERROR;
        if (name)
        {
            delete_buffers(1, &name);
        }
        STOP_GLERROR;
    }
};

// VBO Pool for GPUs that benefit from VBO pooling
// <FS:Trish> CPU copies the pool lets go of are freed on a worker thread. A pool entry's copy can be megabytes:
// its free goes back to the OS through the process heap, whose lock the decode and mesh threads share, and
// with the viewer's memory paged out the free touched cold pages (a 390 ms stall in LLDefaultVBOPool::clean).
// Collected while the pool walks its lists, posted at the end of the walk; freed here when no worker can.
namespace
{
    struct FSFreeLater
    {
        std::vector<U8*> mBlocks;
        ~FSFreeLater()
        {
            if (mBlocks.empty())
            {
                return;
            }
            LL::WorkQueue::ptr_t queue = LL::WorkQueue::getInstance("General");
            if (queue)
            {
                auto owned = std::make_shared<std::vector<U8*>>(std::move(mBlocks));
                if (queue->post([owned]() { for (U8* block : *owned) { ll_aligned_free_16(block); } }))
                {
                    return;
                }
                mBlocks = std::move(*owned);
            }
            for (U8* block : mBlocks)
            {
                ll_aligned_free_16(block);
            }
        }
    };
}
// </FS:Trish>

class LLDefaultVBOPool final : public LLVBOPool
{
public:
    typedef std::chrono::steady_clock::time_point Time;
    struct Entry
    {
        U8* mData;
        GLuint mGLName;
        Time mAge;
        U32 mFrame; // <FS:Trish/> LLImageGL::sFrameCount when it was freed
    };

    // <FS:Trish> A buffer freed this frame may still be read by draws queued earlier in the frame.
    // Handed out again at once, its new owner overwrites it (glBufferSubData) while those draws
    // are pending. GL requires the driver to keep them ordered, but some don't (UI corruption on
    // NVIDIA Linux drivers before 620): a freed buffer is reused only after as many frames as
    // deleted buffers wait (delete_buffers).
    static constexpr U32 REUSE_DELAY_FRAMES = 3;
    // </FS:Trish>

    ~LLDefaultVBOPool() override
    {
        clear();
    }

    typedef std::unordered_map<U32, std::list<Entry>> Pool;

    Pool mVBOPool;
    Pool mIBOPool;

    U32 mTouchCount = 0;

    U64 mDistributed = 0;
    U64 mAllocated = 0;
    U64 mReserved = 0;
    U32 mMisses = 0;
    U32 mHits = 0;

    U64 getVramBytesUsed() override
    {
        return mAllocated + mReserved;
    }

    // <FS:Trish> FSVertexMemory
    void fsGetStats(U64& asked, U64& held, U64& cached) override
    {
        asked = mDistributed;
        held = mAllocated;
        cached = mReserved;
    }

    // FSVBOPoolTightKeepSeconds: while textures are being cut for video memory, freed buffers are kept for
    // reuse this long instead of the 5 s clean() keeps them. The oldest of each size go first, at most 0.5 ms a
    // call, as in clean(). Only buffers nothing uses: the pool hands out another (or a new one) for them later.
    U32 fsTrim(F32 keep_seconds, U64& freed_bytes) override
    {
        LL_PROFILE_ZONE_SCOPED_CATEGORY_VERTEX;
        freed_bytes = 0;
        U32 freed = 0;
        if (!mReserved)
        {
            return 0;
        }
        const Time now = std::chrono::steady_clock::now();
        const Time cutoff = now - std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                      std::chrono::duration<F32>(llmax(keep_seconds, 0.f)));
        const Time budget_end = now + std::chrono::microseconds(500);
        FSFreeLater free_later; // freed on a worker thread once this returns
        Pool* pools[] = { &mVBOPool, &mIBOPool };
        for (Pool* pool : pools)
        {
            for (Pool::iterator iter = pool->begin(); iter != pool->end(); )
            {
                auto& entries = iter->second;
                while (!entries.empty() && entries.back().mAge < cutoff)
                {
                    if ((freed & 7) == 7 && std::chrono::steady_clock::now() > budget_end)
                    {
                        return freed;
                    }
                    Entry& entry = entries.back();
                    free_later.mBlocks.push_back(entry.mData);
                    delete_buffers(1, &entry.mGLName);
                    llassert(mReserved >= iter->first);
                    mReserved -= iter->first;
                    freed_bytes += iter->first;
                    ++freed;
                    entries.pop_back();
                }
                if (entries.empty())
                {
                    iter = pool->erase(iter);
                }
                else
                {
                    ++iter;
                }
            }
        }
        return freed;
    }
    // </FS:Trish>

    // increase the size to some common value (e.g. a power of two) to increase hit rate
    void adjustSize(U32& size)
    {
        // size = nhpo2(size);  // (193/303)/580 MB (distributed/allocated)/reserved in VBO Pool. Overhead: 66 percent. Hit rate: 77 percent

        //(245/276)/385 MB (distributed/allocated)/reserved in VBO Pool. Overhead: 57 percent. Hit rate: 69 percent
        //(187/209)/397 MB (distributed/allocated)/reserved in VBO Pool. Overhead: 112 percent. Hit rate: 76 percent
        U32 block_size = llmax(nhpo2(size) / 8, (U32) 16);
        size += block_size - (size % block_size);
    }

    void allocate(GLenum type, U32 size, GLuint& name, U8*& data) override
    {
        LL_PROFILE_ZONE_SCOPED_CATEGORY_VERTEX;
        llassert(type == GL_ARRAY_BUFFER || type == GL_ELEMENT_ARRAY_BUFFER);
        llassert(name == 0); // non zero name indicates a gl name that wasn't freed
        llassert(data == nullptr);  // non null data indicates a buffer that wasn't freed
        llassert(size >= 2);  // any buffer size smaller than a single index is nonsensical

        mDistributed += size;
        adjustSize(size);
        mAllocated += size;

        auto& pool = type == GL_ELEMENT_ARRAY_BUFFER ? mIBOPool : mVBOPool;

        Pool::iterator iter = pool.find(size);
        // <FS:Trish> the oldest entry is at the back: if it is too recent, so are the others
        //if (iter == pool.end())
        if (iter == pool.end() || LLImageGL::sFrameCount - iter->second.back().mFrame < REUSE_DELAY_FRAMES)
        // </FS:Trish>
        { // cache miss, allocate a new buffer
            LL_PROFILE_ZONE_NAMED_CATEGORY_VERTEX("vbo pool miss");
            LL_PROFILE_GPU_ZONE("vbo alloc");

            mMisses++;
            name = gen_buffer();
            // <FS:Trish> OpenGL DSA (fe85b9f7a70)
            //glBindBuffer(type, name);
            //glBufferData(type, size, nullptr, GL_DYNAMIC_DRAW);
            //if (type == GL_ELEMENT_ARRAY_BUFFER)
            //{
                //LLVertexBuffer::sGLRenderIndices = name;
            //}
            //else
            //{
                //LLVertexBuffer::sGLRenderBuffer = name;
            //}
            if (gGLManager.mHasDSA)
            {
                glNamedBufferData(name, size, nullptr, GL_DYNAMIC_DRAW);
            }
            else
            {
                LLVertexBuffer::fsUseDefaultVAO(); // <FS:Trish/>
                glBindBuffer(type, name);
                glBufferData(type, size, nullptr, GL_DYNAMIC_DRAW);
                if (type == GL_ELEMENT_ARRAY_BUFFER)
                {
                    LLVertexBuffer::sGLRenderIndices = name;
                }
                else
                {
                    LLVertexBuffer::sGLRenderBuffer = name;
                }
            }
            // </FS:Trish>

            data = (U8*)ll_aligned_malloc_16(size);
        }
        else
        {
            mHits++;
            llassert(mReserved >= size); // assert if accounting gets messed up
            mReserved -= size;

            std::list<Entry>& entries = iter->second;
            Entry& entry = entries.back();
            name = entry.mGLName;
            data = entry.mData;

            entries.pop_back();
            if (entries.empty())
            {
                pool.erase(iter);
            }
        }

        clean();
    }

    void free(GLenum type, U32 size, GLuint name, U8* data) override
    {
        LL_PROFILE_ZONE_SCOPED_CATEGORY_VERTEX;
        llassert(type == GL_ARRAY_BUFFER || type == GL_ELEMENT_ARRAY_BUFFER);
        llassert(size >= 2);
        llassert(name != 0);
        // <FS:Trish> Vulkanstorm e0caa7a737: a buffer without a CPU copy is released below
        //llassert(data != nullptr);
        // </FS:Trish>

        clean();

        llassert(mDistributed >= size);
        mDistributed -= size;
        adjustSize(size);
        llassert(mAllocated >= size);
        mAllocated -= size;

        // <FS:Trish> Vulkanstorm e0caa7a737: a buffer whose CPU copy could not be allocated (ll_aligned_malloc_16 failed in allocate())
        // has a GL name and no data. Pooled, it went to the next allocation of its size class, which then failed too
        // even once memory was back, and an owner retrying every frame pooled it again so it never aged out. Its name
        // is released instead.
        if (!data)
        {
            if (name)
            {
                delete_buffers(1, &name);
            }
            return;
        }
        // </FS:Trish>
        mReserved += size;

        auto& pool = type == GL_ELEMENT_ARRAY_BUFFER ? mIBOPool : mVBOPool;

        Pool::iterator iter = pool.find(size);

        // <FS:Trish> also the frame it was freed in
        if (iter == pool.end())
        {
            std::list<Entry> newlist;
            //newlist.push_front({ data, name, std::chrono::steady_clock::now() });
            newlist.push_front({ data, name, std::chrono::steady_clock::now(), LLImageGL::sFrameCount });
            pool[size] = newlist;
        }
        else
        {
            //iter->second.push_front({ data, name, std::chrono::steady_clock::now() });
            iter->second.push_front({ data, name, std::chrono::steady_clock::now(), LLImageGL::sFrameCount });
        }
        // </FS:Trish>

    }

    // clean periodically (clean gets called for every alloc/free)
    void clean()
    {
        mTouchCount++;
        if (mTouchCount < 1024) // clean every 1k touches
        {
            return;
        }
        mTouchCount = 0;

        LL_PROFILE_ZONE_SCOPED_CATEGORY_VERTEX;

        std::unordered_map<U32, std::list<Entry>>* pools[] = { &mVBOPool, &mIBOPool };

        using namespace std::chrono_literals;

        Time cutoff = std::chrono::steady_clock::now() - 5s;
        FSFreeLater free_later; // <FS:Trish/> freed on a worker thread once this returns

        // <FS:Trish> At most 0.5 ms per clean: objects leaving in a burst age out thousands of buffers
        // together, and freeing all of them (GL name and CPU copy each) in one frame took a few hundred
        // milliseconds. What is left is freed by the next cleans, which come sooner then.
        const Time budget_end = std::chrono::steady_clock::now() + 500us;
        U32 freed = 0;
        bool out_of_time = false;
        // </FS:Trish>

        for (auto* pool : pools)
        {
            // <FS:Trish>
            if (out_of_time)
            {
                break;
            }
            // </FS:Trish>
            for (Pool::iterator iter = pool->begin(); iter != pool->end(); )
            {
                auto& entries = iter->second;

                while (!entries.empty() && entries.back().mAge < cutoff)
                {
                    // <FS:Trish>
                    if ((++freed & 7) == 0 && std::chrono::steady_clock::now() > budget_end)
                    {
                        out_of_time = true;
                        break;
                    }
                    // </FS:Trish>
                    LL_PROFILE_ZONE_NAMED_CATEGORY_VERTEX("vbo cache timeout");
                    auto& entry = entries.back();
                    // <FS:Trish>
                    //ll_aligned_free_16(entry.mData);
                    free_later.mBlocks.push_back(entry.mData);
                    // </FS:Trish>
                    delete_buffers(1, &entry.mGLName);
                    llassert(mReserved >= iter->first);
                    mReserved -= iter->first;
                    entries.pop_back();

                }

                if (entries.empty())
                {
                    iter = pool->erase(iter);
                }
                else
                {
                    ++iter;
                }
                // <FS:Trish>
                if (out_of_time)
                {
                    break;
                }
                // </FS:Trish>
            }
        }

        // <FS:Trish> Continue after a few more touches instead of another 1024
        if (out_of_time)
        {
            mTouchCount = 1024 - 32;
        }
        // </FS:Trish>

#if 0
        LL_INFOS() << llformat("(%d/%d)/%d MB (distributed/allocated)/total in VBO Pool. Overhead: %d percent. Hit rate: %d percent",
            mDistributed / 1000000,
            mAllocated / 1000000,
            (mAllocated + mReserved) / 1000000, // total bytes
            ((mAllocated+mReserved-mDistributed)*100)/llmax(mDistributed, (U64) 1), // overhead percent
            (mHits*100)/llmax(mMisses+mHits, (U32)1)) // hit rate percent
            << LL_ENDL;
#endif
    }

    void clear()
    {
        for (auto& entries : mIBOPool)
        {
            for (auto& entry : entries.second)
            {
                ll_aligned_free_16(entry.mData);
                delete_buffers(1, &entry.mGLName);
            }
        }

        for (auto& entries : mVBOPool)
        {
            for (auto& entry : entries.second)
            {
                ll_aligned_free_16(entry.mData);
                delete_buffers(1, &entry.mGLName);
            }
        }

        mReserved = 0;

        mIBOPool.clear();
        mVBOPool.clear();
    }
};

static LLVBOPool* sVBOPool = nullptr;

void LLVertexBufferData::drawWithMatrix()
{
    if (!mVB)
    {
        llassert(false);
        // Not supposed to happen, check buffer generation
        return;
    }

    if (mTexName)
    {
        gGL.getTexUnit(0)->bindManual(LLTexUnit::TT_TEXTURE, mTexName);
    }
    else
    {
        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
    }

    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.pushMatrix();
    gGL.loadMatrix(glm::value_ptr(mModelView));
    gGL.matrixMode(LLRender::MM_PROJECTION);
    gGL.pushMatrix();
    gGL.loadMatrix(glm::value_ptr(mProjection));
    gGL.matrixMode(LLRender::MM_TEXTURE0);
    gGL.pushMatrix();
    gGL.loadMatrix(glm::value_ptr(mTexture0));

    mVB->setBuffer();
    mVB->drawArrays(mMode, 0, mCount);

    gGL.popMatrix();
    gGL.matrixMode(LLRender::MM_PROJECTION);
    gGL.popMatrix();
    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.popMatrix();
}

void LLVertexBufferData::draw()
{
    if (!mVB)
    {
        llassert(false);
        // Not supposed to happen, check buffer generation
        return;
    }

    if (mTexName)
    {
        gGL.getTexUnit(0)->bindManual(LLTexUnit::TT_TEXTURE, mTexName);
    }
    else
    {
        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
    }

    mVB->setBuffer();
    mVB->drawArrays(mMode, 0, mCount);
}

//============================================================================

//static
// <FS:Trish> fsAddExternalBytes
namespace
{
    std::atomic<S64> sFSExternalBytes{ 0 };
}

//static
void LLVertexBuffer::fsAddExternalBytes(S64 delta)
{
    sFSExternalBytes.fetch_add(delta, std::memory_order_relaxed);
}

//static
U64 LLVertexBuffer::fsGetExternalBytes()
{
    return (U64)llmax(sFSExternalBytes.load(std::memory_order_relaxed), (S64)0);
}

//static
void LLVertexBuffer::fsGetPoolStats(U64& asked, U64& held, U64& cached)
{
    asked = held = cached = 0;
    if (sVBOPool)
    {
        sVBOPool->fsGetStats(asked, held, cached);
    }
}

//static
U32 LLVertexBuffer::fsTrimPool(F32 keep_seconds, U64& freed_bytes)
{
    freed_bytes = 0;
    return sVBOPool ? sVBOPool->fsTrim(keep_seconds, freed_bytes) : 0;
}

// FSGDDArenaReleaseFreed: buffers that had an arena copy, as they are destroyed (on any thread), for the arenas to
// let their copies go at their next frame. A ring: an arena that reads too late (or never, its feature off) just
// misses the oldest, and its sweep drops those copies as it always did.
namespace
{
    constexpr U32 FS_DEAD_RING = 1u << 16;
    std::mutex sFSDeadArenaMutex;
    std::vector<LLVertexBuffer::FSDeadBuffer> sFSDeadArenaRing;
    U64 sFSDeadArenaWritten = 0;
    std::atomic<bool> sFSDeadArenaOn{ false };
}

//static
void LLVertexBuffer::fsSetArenaDeathNotices(bool on)
{
    sFSDeadArenaOn.store(on, std::memory_order_relaxed);
}

void LLVertexBuffer::fsNoteArenaDeath()
{
    if (!sFSDeadArenaOn.load(std::memory_order_relaxed))
    {
        return;
    }
    bool copied = false;
    for (U32 slot = 0; slot < FS_ARENA_SLOTS; ++slot)
    {
        copied = copied || mFSArenaEntry[slot] != nullptr;
    }
    if (!copied)
    {
        return;
    }
    std::lock_guard<std::mutex> lock(sFSDeadArenaMutex);
    if (sFSDeadArenaRing.size() != FS_DEAD_RING)
    {
        sFSDeadArenaRing.resize(FS_DEAD_RING);
    }
    sFSDeadArenaRing[(size_t)(sFSDeadArenaWritten % FS_DEAD_RING)] = { this, mFSContentSerial };
    ++sFSDeadArenaWritten;
}

//static
void LLVertexBuffer::fsTakeArenaDeaths(U64& read, std::vector<FSDeadBuffer>& out)
{
    out.clear();
    std::lock_guard<std::mutex> lock(sFSDeadArenaMutex);
    if (read > sFSDeadArenaWritten || sFSDeadArenaWritten - read > FS_DEAD_RING)
    {   // fell behind (or the first read): only what the ring still holds
        read = sFSDeadArenaWritten > FS_DEAD_RING ? sFSDeadArenaWritten - FS_DEAD_RING : 0;
    }
    out.reserve((size_t)(sFSDeadArenaWritten - read));
    for (; read < sFSDeadArenaWritten; ++read)
    {
        out.push_back(sFSDeadArenaRing[(size_t)(read % FS_DEAD_RING)]);
    }
}
// </FS:Trish>

//static
U64 LLVertexBuffer::getBytesAllocated()
{
    //return sVBOPool ? sVBOPool->getVramBytesUsed() : 0;
    // <FS:Trish> plus the arenas
    const S64 external = llmax(sFSExternalBytes.load(std::memory_order_relaxed), (S64)0);
    return (sVBOPool ? sVBOPool->getVramBytesUsed() : 0) + (U64)external;
    // </FS:Trish>
}

//============================================================================
//
//static
U32 LLVertexBuffer::sGLRenderBuffer = 0;
U32 LLVertexBuffer::sGLRenderIndices = 0;
U32 LLVertexBuffer::sLastMask = 0;
// <FS:Trish> FSPerfVertexArrayObjects
bool LLVertexBuffer::sFSVAOEnabled = false;
U32 LLVertexBuffer::sFSDefaultVAO = 0;
U32 LLVertexBuffer::sFSBoundVAO = 0;
U32 LLVertexBuffer::sFSDefaultIndices = 0;
U32 LLVertexBuffer::sFSVAOGenerationNow = 1;
U32 LLVertexBuffer::sFSFrame = 1;
U32 LLVertexBuffer::sFSVAOClock = 0;

namespace
{
    // Objects of buffers destroyed off the main thread, deleted on it at the next setBuffer()
    std::mutex sFSDeadVAOMutex;
    std::vector<U32> sFSDeadVAOs;
    std::atomic<bool> sFSHaveDeadVAOs{ false };
}

//static
void LLVertexBuffer::fsSetVAOEnabled(bool enabled)
{
    ++sFSFrame;
    // not on Apple, where unmapping a buffer replaces its GL names
    sFSVAOEnabled = enabled && sFSDefaultVAO != 0 && !gGLManager.mIsApple;
    if (!sFSVAOEnabled)
    {
        fsUseDefaultVAO();
    }
}

//static
void LLVertexBuffer::fsSetDefaultVAO(U32 vao)
{
    sFSDefaultVAO = vao;
    sFSBoundVAO = vao;
    sFSDefaultIndices = 0;
    ++sFSVAOGenerationNow; // objects made in an earlier context are gone with it
    std::lock_guard<std::mutex> lock(sFSDeadVAOMutex);
    sFSDeadVAOs.clear();
    sFSHaveDeadVAOs = false;
}

//static
void LLVertexBuffer::fsBindDefaultVAO()
{
    glBindVertexArray(sFSDefaultVAO);
    sFSBoundVAO = sFSDefaultVAO;
    sGLRenderIndices = sFSDefaultIndices; // the index binding is the object's own
    // The global object's attribute pointers may belong to another buffer than the one bound
    // last (building an object binds its buffer): force the next setBuffer to set them up
    sGLRenderBuffer = 0;
    invalidateAttributeSetup(); // setupVertexBuffer() also ran inside the buffer's own object
}

//static
void LLVertexBuffer::fsForgetDeletedBuffer(U32 name)
{
    if (!name)
    {
        return;
    }
    // GL unbinds a deleted buffer from GL_ARRAY_BUFFER and from the bound vertex array object
    if (sGLRenderBuffer == name)
    {
        sGLRenderBuffer = 0;
    }
    if (sGLRenderIndices == name)
    {
        sGLRenderIndices = 0;
    }
    // Other vertex array objects keep the orphan attached, under a name glGenBuffers may hand out
    // again: what the global one holds is unknown, so the next setBuffer() binds its indices
    // whatever they are. (Not done by binding the global object first: code between a
    // setBuffer() and its draw may free a buffer, and that draw needs the object it set up.)
    if (sFSBoundVAO != sFSDefaultVAO && sFSDefaultIndices == name)
    {
        sFSDefaultIndices = U32_MAX;
    }
}

void LLVertexBuffer::fsReleaseVAOs()
{
    const bool live = mFSVAOGeneration == sFSVAOGenerationNow;
    for (FSVAO& v : mFSVAO)
    {
        if (v.mVAO && live)
        {
            if (on_main_thread())
            {
                if (sFSBoundVAO == v.mVAO)
                {
                    fsBindDefaultVAO();
                }
                glDeleteVertexArrays(1, &v.mVAO);
            }
            else
            {
                std::lock_guard<std::mutex> lock(sFSDeadVAOMutex);
                sFSDeadVAOs.push_back(v.mVAO);
                sFSHaveDeadVAOs = true;
            }
        }
        v = FSVAO();
    }
    mFSUses = 0;
}
// </FS:Trish>
// <FS:Trish> see getFSContentSerial(). Atomic: buffers are made and filled on worker threads too
// (FSPerfThreadedGeometry, FSPerfParallelGeometry), and a plain ++ there could hand two buffers one serial.
static std::atomic<U32> sFSNextContentSerial{ 0 };
// </FS:Trish>
U32 LLVertexBuffer::sFSInstanceCount = 0; // <FS:Trish/> FSPerfShadowSinglePass
// <FS:Trish> FSRenderSkinOnce
LLVertexBuffer::fs_skin_once_hook_t LLVertexBuffer::sFSSkinOnceHook = nullptr;
LLVertexBuffer::fs_skin_once_serves_t LLVertexBuffer::sFSSkinOnceServes = nullptr;
U64 LLVertexBuffer::sFSPreskinLayout = 0;
U32 LLVertexBuffer::sFSPreskinBuffer = 0;
U32 LLVertexBuffer::sFSPreskinFirst = 0;
U32 LLVertexBuffer::sFSPreskinCapacity = 0;
// </FS:Trish>
U32 LLVertexBuffer::sVertexCount = 0;

// <FS:Beq> Track configured attributes separately from upload bindings.
namespace
{
    std::atomic<U64> sNextAttributeLayoutID{0};
    // Each rendering thread owns its VAO. New-VAO setup and unbind invalidate
    // this cache; binding a buffer for allocation/uploads must not update it.
    thread_local U64 sConfiguredAttributeLayoutID = 0;
    thread_local U32 sConfiguredAttributeBuffer = 0;
    thread_local U32 sConfiguredAttributeMask = 0;

    U64 nextAttributeLayoutID()
    {
        const U64 id = sNextAttributeLayoutID.fetch_add(1, std::memory_order_relaxed) + 1;
        llassert_always(id != 0);
        return id;
    }
}
// </FS:Beq>


//NOTE: each component must be AT LEAST 4 bytes in size to avoid a performance penalty on AMD hardware
const U32 LLVertexBuffer::sTypeSize[LLVertexBuffer::TYPE_MAX] =
{
    sizeof(LLVector4), // TYPE_VERTEX,
    sizeof(LLVector4), // TYPE_NORMAL,
    sizeof(LLVector2), // TYPE_TEXCOORD0,
    sizeof(LLVector2), // TYPE_TEXCOORD1,
    sizeof(LLVector2), // TYPE_TEXCOORD2,
    sizeof(LLVector2), // TYPE_TEXCOORD3,
    sizeof(LLColor4U), // TYPE_COLOR,
    sizeof(LLColor4U), // TYPE_EMISSIVE, only alpha is used currently
    sizeof(LLVector4), // TYPE_TANGENT,
    sizeof(F32),       // TYPE_WEIGHT,
    sizeof(LLVector4), // TYPE_WEIGHT4,
    sizeof(LLVector4), // TYPE_CLOTHWEIGHT,
    sizeof(U64),       // TYPE_JOINT,
    sizeof(LLVector4), // TYPE_TEXTURE_INDEX (actually exists as position.w), no extra data, but stride is 16 bytes
};

static const std::string vb_type_name[] =
{
    "TYPE_VERTEX",
    "TYPE_NORMAL",
    "TYPE_TEXCOORD0",
    "TYPE_TEXCOORD1",
    "TYPE_TEXCOORD2",
    "TYPE_TEXCOORD3",
    "TYPE_COLOR",
    "TYPE_EMISSIVE",
    "TYPE_TANGENT",
    "TYPE_WEIGHT",
    "TYPE_WEIGHT4",
    "TYPE_CLOTHWEIGHT",
    "TYPE_JOINT"
    "TYPE_TEXTURE_INDEX",
    "TYPE_MAX",
    "TYPE_INDEX",
};

const U32 LLVertexBuffer::sGLMode[LLRender::NUM_MODES] =
{
    GL_TRIANGLES,
    GL_TRIANGLE_STRIP,
    GL_TRIANGLE_FAN,
    GL_POINTS,
    GL_LINES,
    GL_LINE_STRIP,
    GL_LINE_LOOP,
};

//static
void LLVertexBuffer::setupClientArrays(U32 data_mask)
{
    fsUseDefaultVAO(); // <FS:Trish/> the enabled arrays are the object's own
    if (sLastMask != data_mask)
    {
        for (U32 i = 0; i < TYPE_MAX; ++i)
        {
            S32 loc = i;

            U32 mask = 1 << i;

            if (sLastMask & (1 << i))
            { //was enabled
                if (!(data_mask & mask))
                { //needs to be disabled
                    glDisableVertexAttribArray(loc);
                }
            }
            else
            {   //was disabled
                if (data_mask & mask)
                { //needs to be enabled
                    glEnableVertexAttribArray(loc);
                }
            }
        }
    }

    sLastMask = data_mask;
}

//static
void LLVertexBuffer::drawArrays(U32 mode, const std::vector<LLVector3>& pos)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_VERTEX;
    gGL.begin(mode);
    for (auto& v : pos)
    {
        gGL.vertex3fv(v.mV);
    }
    gGL.end();
    gGL.flush();
}

//static
void LLVertexBuffer::drawElements(U32 mode, const LLVector4a* pos, const LLVector2* tc, U32 num_indices, const U16* indicesp)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_VERTEX;
    llassert(LLGLSLShader::sCurBoundShaderPtr != NULL);

    // <FS:Beq> FIRE-29679 trap empty calls that cause crashes when rezzing in OpenSim.
    if(pos == nullptr || indicesp == nullptr )
    {
        LL_WARNS() << "Called drawElements with null pos or null indices" << LL_ENDL;
        return;
    }
    // </FS:Beq>

    // <FS:Ansariel> Crash fix due to invalid calls to drawElements by Drake Arconis
    if (num_indices == 0)
    {
        LL_WARNS() << "Called drawElements with 0 indices" << LL_ENDL;
        return;
    }
    // </FS:Ansariel>

    STOP_GLERROR;

    gGL.syncMatrices();

    unbind();

    gGL.begin(mode);

    if (tc != nullptr)
    {
        for (U32 i = 0; i < num_indices; ++i)
        {
            U16 idx = indicesp[i];
            gGL.texCoord2fv(tc[idx].mV);
            gGL.vertex3fv(pos[idx].getF32ptr());
        }
    }
    else
    {
        for (U32 i = 0; i < num_indices; ++i)
        {
            U16 idx = indicesp[i];
            gGL.vertex3fv(pos[idx].getF32ptr());
        }
    }
    gGL.end();
    gGL.flush();
}

bool LLVertexBuffer::validateRange(U32 start, U32 end, U32 count, U32 indices_offset) const
{
    if (!gDebugGL)
    {
        return true;
    }

    llassert(start < mNumVerts);
    llassert(end < mNumVerts);

    if (start >= mNumVerts ||
        end >= mNumVerts)
    {
        LL_ERRS() << "Bad vertex buffer draw range: [" << start << ", " << end << "] vs " << mNumVerts << LL_ENDL;
    }

    if (indices_offset >= mNumIndices ||
        indices_offset + count > mNumIndices)
    {
        LL_ERRS() << "Bad index buffer draw range: [" << indices_offset << ", " << indices_offset+count << "]" << LL_ENDL;
    }

    {
#if 0  // not a reliable test for VBOs that are not backed by a CPU buffer
        U16* idx = (U16*) mMappedIndexData+indices_offset;
        for (U32 i = 0; i < count; ++i)
        {
            llassert(idx[i] >= start);
            llassert(idx[i] <= end);

            if (idx[i] < start || idx[i] > end)
            {
                LL_ERRS() << "Index out of range: " << idx[i] << " not in [" << start << ", " << end << "]" << LL_ENDL;
            }
        }

        LLVector4a* v = (LLVector4a*)mMappedData;

        for (U32 i = start; i <= end; ++i)
        {
            if (!v[i].isFinite3())
            {
                LL_ERRS() << "Non-finite vertex position data detected." << LL_ENDL;
            }
        }

        LLGLSLShader* shader = LLGLSLShader::sCurBoundShaderPtr;

        if (shader && shader->mFeatures.mIndexedTextureChannels > 1)
        {
            LLVector4a* v = (LLVector4a*) mMappedData;

            for (U32 i = start; i < end; i++)
            {
                U32 idx = (U32) (v[i][3]+0.25f);
                if (idx >= (U32)shader->mFeatures.mIndexedTextureChannels)
                {
                    LL_ERRS() << "Bad texture index found in vertex data stream." << LL_ENDL;
                }
            }
        }
#endif
    }

    return true;
}

#if LL_PROFILER_ENABLE_RENDER_DOC
void LLVertexBuffer::setLabel(const char* label) {
    LL_LABEL_OBJECT_GL(GL_BUFFER, mGLBuffer, strlen(label), label);
}
#endif

void LLVertexBuffer::clone(LLVertexBuffer& target) const
{
    // <FS:Beq> A same-sized clone can still change attribute offsets.
    const bool layout_changed = target.mTypeMask != mTypeMask;
    // </FS:Beq>
    target.mTypeMask = mTypeMask;
    target.mIndicesType = mIndicesType;
    target.mIndicesStride = mIndicesStride;
    // <FS:Beq> Recalculate offsets even when the allocation size stays the same.
    // if (target.getNumVerts() != getNumVerts() ||
    //     target.getNumIndices() != getNumIndices())
    if (layout_changed)
    {
        target.mAttributeLayoutID = nextAttributeLayoutID();
    }
    if (layout_changed || target.getNumVerts() != getNumVerts() ||
        target.getNumIndices() != getNumIndices())
    // </FS:Beq>
    {
        target.allocateBuffer(getNumVerts(), getNumIndices());
    }
}

void LLVertexBuffer::drawRange(U32 mode, U32 start, U32 end, U32 count, U32 indices_offset) const
{
    llassert(validateRange(start, end, count, indices_offset));
    llassert(mGLBuffer == sGLRenderBuffer);
    llassert(mGLIndices == sGLRenderIndices);
    // <FS:Trish> FSPerfGeometryStoreVerify
    if (mFSStore.mChunk && FSGeometryStore::verify())
    {
        fsStoreCheckDraw(start, end, count, indices_offset, true);
    }
    // </FS:Trish>
    gGL.syncMatrices();
    STOP_GLERROR;
    // <FS:Trish> FSRenderSkinOnce: vertices skinned once this frame, or the shader skins them as before
    if (sFSSkinOnceHook && LLGLSLShader::sCurBoundShaderPtr && LLGLSLShader::sCurBoundShaderPtr->mFeatures.hasObjectSkinning)
    {
        sFSSkinOnceHook(this, start, end);
        STOP_GLERROR;
    }
    // </FS:Trish>
    // <FS:Trish> FSPerfShadowSinglePass: one instance per sun cascade
    if (sFSInstanceCount)
    {
        glDrawElementsInstanced(sGLMode[mode], count, mIndicesType,
            (GLvoid*) (indices_offset * (size_t) mIndicesStride + mFSIndexByteBase), sFSInstanceCount); // <FS:Trish/> FSPerfGeometryStore: the slice's first index
        STOP_GLERROR;
        return;
    }
    // </FS:Trish>
    // <FS:Trish> FSPerfGeometryStore: the slice's first index (0 for a stock buffer)
    //glDrawRangeElements(sGLMode[mode], start, end, count, mIndicesType,
    //    (GLvoid*) (indices_offset * (size_t) mIndicesStride));
    glDrawRangeElements(sGLMode[mode], start, end, count, mIndicesType,
        (GLvoid*) (indices_offset * (size_t) mIndicesStride + mFSIndexByteBase));
    // </FS:Trish>
    STOP_GLERROR;
}

void LLVertexBuffer::drawRangeFast(U32 mode, U32 start, U32 end, U32 count, U32 indices_offset) const
{
    // <FS:Trish> FSPerfGeometryStore: the slice's first index (0 for a stock buffer)
    //glDrawRangeElements(sGLMode[mode], start, end, count, mIndicesType,
    //    (GLvoid*)(indices_offset * (size_t)mIndicesStride));
    if (mFSStore.mChunk && FSGeometryStore::verify())
    {
        fsStoreCheckDraw(start, end, count, indices_offset, true);
    }
    glDrawRangeElements(sGLMode[mode], start, end, count, mIndicesType,
        (GLvoid*)(indices_offset * (size_t)mIndicesStride + mFSIndexByteBase));
    // </FS:Trish>
}


void LLVertexBuffer::draw(U32 mode, U32 count, U32 indices_offset) const
{
    drawRange(mode, 0, mNumVerts-1, count, indices_offset);
}


void LLVertexBuffer::drawArrays(U32 mode, U32 first, U32 count) const
{
    llassert(first + count <= mNumVerts);
    llassert(mGLBuffer == sGLRenderBuffer);
    llassert(mGLIndices == sGLRenderIndices);
    // <FS:Trish> FSPerfGeometryStoreVerify (the attribute pointers start at the slice's first vertex already)
    if (mFSStore.mChunk && FSGeometryStore::verify())
    {
        fsStoreCheckDraw(first, 0, count, 0, false);
    }
    // </FS:Trish>

    gGL.syncMatrices();
    STOP_GLERROR;
    glDrawArrays(sGLMode[mode], first, count);
    STOP_GLERROR;
}

//static
void LLVertexBuffer::initClass(LLWindow* window)
{
    llassert(sVBOPool == nullptr);

#if LL_DARWIN || LL_ARM64
    if (gGLManager.mIsApple)
    {
        LL_INFOS() << "VBO Pooling Disabled" << LL_ENDL;
        sVBOPool = new LLAppleVBOPool();
    }
    else
#endif
    {
        LL_INFOS() << "VBO Pooling Enabled" << LL_ENDL;
        sVBOPool = new LLDefaultVBOPool();
    }

#if ENABLE_GL_WORK_QUEUE
    sQueue = new GLWorkQueue();

    for (int i = 0; i < THREAD_COUNT; ++i)
    {
        sVBOThread[i] = new LLGLWorkerThread("VBO Worker", sQueue, window);
        sVBOThread[i]->start();
    }
#endif
}

//static
void LLVertexBuffer::unbind()
{
    STOP_GLERROR;
    fsUseDefaultVAO(); // <FS:Trish/>
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    STOP_GLERROR;
    sGLRenderBuffer = 0;
    sGLRenderIndices = 0;
    invalidateAttributeSetup(); // </FS:Beq> Unbind invalidates the configured layout.
    sFSDefaultIndices = 0; // <FS:Trish/>
}

// <FS:Beq> Invalidate cached attribute pointers without changing GL state.
//static
void LLVertexBuffer::invalidateAttributeSetup()
{
    sConfiguredAttributeLayoutID = 0;
    sConfiguredAttributeBuffer = 0;
    sConfiguredAttributeMask = 0;
    sFSPreskinLayout = 0; // <FS:Trish/> FSRenderSkinOnce: the next setBuffer() sets every pointer up again
}
// </FS:Beq>

//static
void LLVertexBuffer::cleanupClass()
{
    unbind();
    FSGeometryStore::finish(); // <FS:Trish/> FSPerfGeometryStore: its chunks go with the GL

    delete sVBOPool;
    sVBOPool = nullptr;

#if ENABLE_GL_WORK_QUEUE
    sQueue->close();
    for (int i = 0; i < THREAD_COUNT; ++i)
    {
        sVBOThread[i]->shutdown();
        delete sVBOThread[i];
        sVBOThread[i] = nullptr;
    }

    delete sQueue;
    sQueue = nullptr;
#endif
}

//----------------------------------------------------------------------------

LLVertexBuffer::LLVertexBuffer(U32 typemask)
:   LLRefCount(),
    // <FS:Beq> A recycled GL name is not a unique layout identity.
    // mTypeMask(typemask)
    mTypeMask(typemask),
    mFSContentSerial(++sFSNextContentSerial), // <FS:Trish/>
    mAttributeLayoutID(nextAttributeLayoutID())
    // </FS:Beq>
{
    //zero out offsets
    for (U32 i = 0; i < TYPE_MAX; i++)
    {
        mOffsets[i] = 0;
    }
}

// list of mapped buffers
// NOTE: must not be LLPointer<LLVertexBuffer> to avoid breaking non-ref-counted LLVertexBuffer instances
static std::vector<LLVertexBuffer*> sMappedBuffers;

//static
void LLVertexBuffer::flushBuffers()
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_VERTEX;
    // must only be called from main thread
    for (auto& buffer : sMappedBuffers)
    {
        buffer->_unmapBuffer();
        buffer->mMapped = false;
    }

    sMappedBuffers.resize(0);
}

//static
U32 LLVertexBuffer::calcOffsets(const U32& typemask, U32* offsets, U32 num_vertices)
{
    U32 offset = 0;
    for (U32 i=0; i<TYPE_TEXTURE_INDEX; i++)
    {
        U32 mask = 1<<i;
        if (typemask & mask)
        {
            if (offsets && LLVertexBuffer::sTypeSize[i])
            {
                offsets[i] = offset;
                offset += LLVertexBuffer::sTypeSize[i]*num_vertices;
                offset = (offset + 0xF) & ~0xF;
            }
        }
    }

    offsets[TYPE_TEXTURE_INDEX] = offsets[TYPE_VERTEX] + 12;

    return offset;
}

//static
U32 LLVertexBuffer::calcVertexSize(const U32& typemask)
{
    U32 size = 0;
    for (U32 i = 0; i < TYPE_TEXTURE_INDEX; i++)
    {
        U32 mask = 1<<i;
        if (typemask & mask)
        {
            size += LLVertexBuffer::sTypeSize[i];
        }
    }

    return size;
}

// protected, use unref()
//virtual
LLVertexBuffer::~LLVertexBuffer()
{
    if (mMapped)
    { // is on the mapped buffer list but doesn't need to be flushed
        mMapped = false;
        unmapBuffer();
    }

    fsStoreFree(); // <FS:Trish/> FSPerfGeometryStore: a store buffer has no pool storage to destroy below
    destroyGLBuffer();
    destroyGLIndices();
    fsReleaseVAOs(); // <FS:Trish/>
    fsNoteArenaDeath(); // <FS:Trish/> FSGDDArenaReleaseFreed

    if (mMappedData)
    {
        LL_ERRS() << "Failed to clear vertex buffer's vertices" << LL_ENDL;
    }
    if (mMappedIndexData)
    {
        LL_ERRS() << "Failed to clear vertex buffer's indices" << LL_ENDL;
    }
};

//----------------------------------------------------------------------------

void LLVertexBuffer::genBuffer(U32 size)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_VERTEX;
    fsReleaseVAOs(); // <FS:Trish/> new buffer, new layout
    llassert(sVBOPool);

    if (sVBOPool)
    {
        llassert(mSize == 0);
        llassert(mGLBuffer == 0);
        llassert(mMappedData == nullptr);

        mSize = size;
        sVBOPool->allocate(GL_ARRAY_BUFFER, mSize, mGLBuffer, mMappedData);
        mAttributeLayoutID = nextAttributeLayoutID(); // </FS:Beq> New/replaced vertex storage.
    }
}

void LLVertexBuffer::genIndices(U32 size)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_VERTEX;
    fsReleaseVAOs(); // <FS:Trish/> new index buffer
    llassert(sVBOPool);

    if (sVBOPool)
    {
        llassert(mIndicesSize == 0);
        llassert(mGLIndices == 0);
        llassert(mMappedIndexData == nullptr);
        mIndicesSize = size;
        sVBOPool->allocate(GL_ELEMENT_ARRAY_BUFFER, mIndicesSize, mGLIndices, mMappedIndexData);
    }
}

bool LLVertexBuffer::createGLBuffer(U32 size)
{
    if (mGLBuffer || mMappedData)
    {
        destroyGLBuffer();
    }

    if (size == 0)
    {
        return true;
    }

    bool success = true;

    genBuffer(size);

    if (!mMappedData)
    {
        success = false;
    }
    return success;
}

bool LLVertexBuffer::createGLIndices(U32 size)
{
    if (mGLIndices)
    {
        destroyGLIndices();
    }

    if (size == 0)
    {
        return true;
    }

    bool success = true;

    genIndices(size);

    if (!mMappedIndexData)
    {
        success = false;
    }
    return success;
}

void LLVertexBuffer::destroyGLBuffer()
{
    if (mGLBuffer || mMappedData)
    {
        LL_PROFILE_ZONE_SCOPED_CATEGORY_VERTEX;
        // <FS:Beq> Port secondlife/viewer#6576 (i-doll); keep separate from layout tracking.
        // The pool hands this name straight to the next buffer of the same size, which
        // would then skip binding and setupVertexBuffer() and draw with our attribute offsets.
        if (mGLBuffer && mGLBuffer == sGLRenderBuffer)
        {
            sGLRenderBuffer = 0;
        }
        // </FS:Beq>
        // <FS:Beq> Retire the configured layout independently of the upload binding.
        if (sConfiguredAttributeLayoutID == mAttributeLayoutID)
        {
            invalidateAttributeSetup();
        }
        // </FS:Beq>
        //llassert(sVBOPool);
        if (sVBOPool)
        {
            sVBOPool->free(GL_ARRAY_BUFFER, mSize, mGLBuffer, mMappedData);
        }

        mSize = 0;
        mGLBuffer = 0;
        mMappedData = nullptr;
    }
}

void LLVertexBuffer::destroyGLIndices()
{
    if (mGLIndices || mMappedIndexData)
    {
        LL_PROFILE_ZONE_SCOPED_CATEGORY_VERTEX;
        // <FS:Beq> Port secondlife/viewer#6576 (i-doll); keep separate from layout tracking.
        // Same for indices: the next owner of this name must bind it.
        if (mGLIndices && mGLIndices == sGLRenderIndices)
        {
            sGLRenderIndices = 0;
        }
        // </FS:Beq>
        //llassert(sVBOPool);
        if (sVBOPool)
        {
            sVBOPool->free(GL_ELEMENT_ARRAY_BUFFER, mIndicesSize, mGLIndices, mMappedIndexData);
        }

        mIndicesSize = 0;
        mGLIndices = 0;
        mMappedIndexData = nullptr;
    }
}

bool LLVertexBuffer::updateNumVerts(U32 nverts)
{
    llassert(nverts >= 0);

    bool success = true;

    U32 needed_size = calcOffsets(mTypeMask, mOffsets, nverts);

    if (needed_size != mSize)
    {
        success &= createGLBuffer(needed_size);
    }
    // <FS:Beq> Vertex-count changes can move offsets without replacing storage.
    else if (nverts != mNumVerts)
    {
        mAttributeLayoutID = nextAttributeLayoutID();
    }
    // </FS:Beq>

    llassert(mSize == needed_size);
    mNumVerts = nverts;
    return success;
}

bool LLVertexBuffer::updateNumIndices(U32 nindices)
{
    llassert(nindices >= 0);

    bool success = true;

    U32 needed_size = sizeof(U16) * nindices;

    if (needed_size != mIndicesSize)
    {
        success &= createGLIndices(needed_size);
    }

    llassert(mIndicesSize == needed_size);
    mNumIndices = nindices;
    return success;
}

bool LLVertexBuffer::allocateBuffer(U32 nverts, U32 nindices)
{
    if (nverts < 0 || nindices < 0)
    {
        LL_ERRS() << "Bad vertex buffer allocation: " << nverts << " : " << nindices << LL_ENDL;
    }

    // <FS:Trish> FSPerfGeometryStore: static buffers live in the store (fsStoreAllocate says which)
    if (mFSStore.mChunk || FSGeometryStore::accepting())
    {
        const S32 stored = fsStoreAllocate(nverts, nindices);
        if (stored >= 0)
        {
            return stored > 0;
        }
    }
    // </FS:Trish>

    bool success = true;

    success &= updateNumVerts(nverts);
    success &= updateNumIndices(nindices);

    return success;
}

// <FS:Trish> FSPerfGeometryStore (fsgeometrystore.h)
//
// Which buffers go in the store. LLVertexBuffer has no usage hint any more (LL dropped it), so this goes by
// what the buffer is:
//  - only while the store takes new buffers, and only on the main thread (the store's allocator and its
//    chunks are the main thread's; buffers are made there, worker threads only fill them);
//  - with indices: a buffer without them is drawn with glDrawArrays and is an immediate mode or stream
//    buffer (LLRender's), rebuilt all the time;
//  - with positions, at most 65536 vertices and 16 bit indices: what a 16 bit index can reach. A buffer that
//    switches to 32 bit indices later (setIndexData with U32, the GLTF and terrain paint map code) leaves the
//    store for the pool then, its contents copied along (fsStoreEvict);
//  - a buffer that has pool storage already stays in the pool (nothing moves between them live);
//  - a buffer in the store reallocated as one the store wouldn't take goes back to the pool with its contents,
//    which the stock path then resizes.
// Buffers rebuilt often (flexible objects, particles) do go in: a reallocation retires the old slice (given back
// once its fence has signalled) and takes a new one, which costs about what the pool's reuse delay did.
//
// What a store buffer keeps: its CPU copy (mMappedData, mMappedIndexData) laid out exactly as the stock one, so
// mapping, the strider accessors and the parallel geometry fill work unchanged. Uploads write each attribute's
// part of a flushed range into that attribute's chunk buffer (fsStoreFlush). As the stock path keeps the GL
// buffer whose size doesn't change, a reallocation keeps the vertices or indices whose size doesn't change (uploaded
// again into the new slice from the CPU copy, which fsStoreFlush keeps whole for that).
S32 LLVertexBuffer::fsStoreAllocate(U32 nverts, U32 nindices)
{
    U32 reason = FSGeometryStore::STOCK_COUNT;
    if (!FSGeometryStore::accepting())
    {
        reason = FSGeometryStore::STOCK_OFF;
    }
    else if (!on_main_thread())
    {
        reason = FSGeometryStore::STOCK_THREAD;
    }
    else if (!nindices || !nverts)
    {
        reason = FSGeometryStore::STOCK_DYNAMIC;
    }
    else if (nverts > 65536)
    {
        reason = FSGeometryStore::STOCK_VERTS;
    }
    else if (!(mTypeMask & MAP_VERTEX) || mIndicesType != GL_UNSIGNED_SHORT)
    {
        reason = FSGeometryStore::STOCK_FORMAT;
    }
    else if (!mFSStore.mChunk && (mGLBuffer || mGLIndices || mMappedData || mMappedIndexData))
    {
        reason = FSGeometryStore::STOCK_HELD;
    }
    if (reason != FSGeometryStore::STOCK_COUNT)
    {
        if (mFSStore.mChunk)
        {
            fsStoreEvict(reason);
        }
        else
        {
            FSGeometryStore::noteStock(reason);
        }
        return -1;
    }

    const bool in_store = mFSStore.mChunk != nullptr;
    U32 offsets[TYPE_MAX] = {};
    const U32 size = calcOffsets(mTypeMask, offsets, nverts);
    const U32 index_size = nindices * (U32)sizeof(U16);
    if (in_store && nverts == mFSStore.mVerts && nindices == mFSStore.mIndices && !mFSStore.mChunk->mSealed)
    {   // the same shape: the slice and the contents stay (not in a chunk FSVRAMPagingRecovery sealed: it moves out)
        mNumVerts = nverts;
        mNumIndices = nindices;
        return 1;
    }

    FSGeomSlice slice;
    if (!FSGeometryStore::allocate(mTypeMask, nverts, nindices, slice))
    {
        if (in_store)
        {
            fsStoreEvict(FSGeometryStore::STOCK_FAILED);
        }
        else
        {
            FSGeometryStore::noteStock(FSGeometryStore::STOCK_FAILED);
        }
        return -1;
    }
    // as the stock path keeps the GL buffer whose size doesn't change, with its contents
    const bool keep_verts = in_store && size == mSize;
    const bool keep_indices = in_store && index_size == mIndicesSize;
    if (in_store)
    {
        FSGeometryStore::release(mFSStore);
    }
    else
    {
        FSGeometryStore::noteStoreAllocation();
    }
    if (!keep_verts)
    {
        if (mMappedData)
        {
            ll_aligned_free_16(mMappedData);
        }
        mMappedData = (U8*)ll_aligned_malloc_16(size);
    }
    if (!keep_indices)
    {
        if (mMappedIndexData)
        {
            ll_aligned_free_16(mMappedIndexData);
        }
        mMappedIndexData = (U8*)ll_aligned_malloc_16(index_size);
    }
    fsReleaseVAOs(); // new storage, new layout
    if (sConfiguredAttributeLayoutID == mAttributeLayoutID)
    {
        invalidateAttributeSetup();
    }
    mFSStore = slice;
    mSize = size;
    mIndicesSize = index_size;
    memcpy(mOffsets, offsets, sizeof(mOffsets));
    mNumVerts = nverts;
    mNumIndices = nindices;
    mGLBuffer = slice.mChunk->mVB[TYPE_VERTEX];
    mGLIndices = slice.mChunk->mIB;
    mFSIndexByteBase = slice.mIndex * (U32)sizeof(U16);
    mAttributeLayoutID = nextAttributeLayoutID(); // unique per slice: the attribute setup cache keys on it
    mFSContentSerial = ++sFSNextContentSerial;    // a new slice: the arenas' entries of this buffer are stale
    if (keep_verts)
    {
        fsStoreFlush(GL_ARRAY_BUFFER, 0, mSize - 1, mMappedData, mMappedData);
    }
    if (keep_indices)
    {
        fsStoreFlush(GL_ELEMENT_ARRAY_BUFFER, 0, mIndicesSize - 1, mMappedIndexData, mMappedIndexData);
    }
    if (!mMappedData || !mMappedIndexData)
    {
        return 0;
    }
    return 1;
}

// The slice retired, the CPU copy freed: the buffer has no storage (destructor)
void LLVertexBuffer::fsStoreFree()
{
    if (!mFSStore.mChunk)
    {
        return;
    }
    FSGeometryStore::release(mFSStore); // queued for the main thread when this isn't it
    mFSStore = FSGeomSlice();
    mFSIndexByteBase = 0;
    if (sConfiguredAttributeLayoutID == mAttributeLayoutID)
    {
        invalidateAttributeSetup();
    }
    if (mMappedData)
    {
        ll_aligned_free_16(mMappedData);
    }
    if (mMappedIndexData)
    {
        ll_aligned_free_16(mMappedIndexData);
    }
    mMappedData = nullptr;
    mMappedIndexData = nullptr;
    mGLBuffer = 0;
    mGLIndices = 0;
    mSize = 0;
    mIndicesSize = 0;
}

// Leaves the store for the pool with what it holds: pool storage of the same sizes, filled from the CPU copy
// (fsStoreFlush keeps it whole). Then the stock path can resize it or switch it to 32 bit indices.
void LLVertexBuffer::fsStoreEvict(U32 reason)
{
    if (!mFSStore.mChunk)
    {
        return;
    }
    FSGeometryStore::noteStock(reason);
    U8* vertex_data = mMappedData;
    U8* index_data = mMappedIndexData;
    const U32 vertex_size = mSize;
    const U32 index_size = mIndicesSize;
    FSGeometryStore::release(mFSStore);
    mFSStore = FSGeomSlice();
    mFSIndexByteBase = 0;
    if (sConfiguredAttributeLayoutID == mAttributeLayoutID)
    {
        invalidateAttributeSetup();
    }
    mMappedData = nullptr;
    mMappedIndexData = nullptr;
    mGLBuffer = 0;
    mGLIndices = 0;
    mSize = 0;
    mIndicesSize = 0;
    if (vertex_size)
    {
        genBuffer(vertex_size);
        if (mMappedData && vertex_data)
        {
            memcpy(mMappedData, vertex_data, vertex_size);
            flush_vbo(GL_ARRAY_BUFFER, 0, vertex_size - 1, mMappedData, mMappedData);
        }
    }
    if (index_size)
    {
        genIndices(index_size);
        if (mMappedIndexData && index_data)
        {
            memcpy(mMappedIndexData, index_data, index_size);
            flush_vbo(GL_ELEMENT_ARRAY_BUFFER, 0, index_size - 1, mMappedIndexData, mMappedIndexData);
        }
    }
    if (vertex_data)
    {
        ll_aligned_free_16(vertex_data);
    }
    if (index_data)
    {
        ll_aligned_free_16(index_data);
    }
}

// Uploads bytes [start, end] of the CPU layout (dst: mMappedData or mMappedIndexData; data: what to send, which
// may be the caller's own array) into the slice. A vertex range can span several attributes' regions and the
// padding between them: each attribute's part goes to its own chunk buffer, at the slice's first vertex.
void LLVertexBuffer::fsStoreFlush(U32 target, U32 start, U32 end, const void* data, U8* dst)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_VERTEX;
    mFSContentSerial = ++sFSNextContentSerial; // as flush_vbo: the arenas compare it
    if (end == 0 || end < start || !data)
    {   // as flush_vbo: the (0, 0) range is the merge loop's empty start
        return;
    }
    const U8* src = (const U8*)data;
    const U32 bytes = end - start + 1;
    // The CPU copy stays whole: set*Data pass their own arrays, which the stock path doesn't copy (its CPU
    // copy then goes stale). The store's evictions and kept contents are uploaded from it.
    const U32 dst_size = target == GL_ELEMENT_ARRAY_BUFFER ? mIndicesSize : mSize;
    if (dst && src != dst + start && end < dst_size)
    {
        memcpy(dst + start, src, bytes);
    }
    const FSGeomChunk* chunk = mFSStore.mChunk;
    auto upload = [](U32 buffer, U32 offset, U32 size, const U8* from)
    {
        constexpr U32 block_size = 65536; // as flush_vbo
        for (U32 i = 0; i < size; i += block_size)
        {
            const U32 part = llmin(block_size, size - i);
            if (gGLManager.mHasDSA)
            {
                glNamedBufferSubData(buffer, offset + i, part, from + i);
            }
            else
            {
                glBufferSubData(GL_COPY_WRITE_BUFFER, offset + i, part, from + i);
            }
        }
    };
    if (target == GL_ELEMENT_ARRAY_BUFFER)
    {
        // <FS:Trish> Clamped to the slice: past it is the next buffer's indices in the shared chunk (a stock
        // buffer's overrun stayed in its own GL buffer)
        if (start >= mIndicesSize)
        {
            return;
        }
        const U32 index_bytes = llmin(bytes, mIndicesSize - start);
        if (!gGLManager.mHasDSA)
        {
            glBindBuffer(GL_COPY_WRITE_BUFFER, chunk->mIB);
        }
        //upload(chunk->mIB, mFSIndexByteBase + start, bytes, src);
        upload(chunk->mIB, mFSIndexByteBase + start, index_bytes, src);
        // </FS:Trish>
    }
    else
    {
        for (U32 type = 0; type < TYPE_TEXTURE_INDEX; ++type)
        {
            if (!(mTypeMask & (1 << type)))
            {
                continue;
            }
            const U32 region = mOffsets[type];
            const U32 region_end = region + sTypeSize[type] * mNumVerts; // one past
            const U32 lo = llmax(start, region);
            const U32 hi = llmin(end + 1, region_end);
            if (lo >= hi)
            {
                continue;
            }
            if (!gGLManager.mHasDSA)
            {
                glBindBuffer(GL_COPY_WRITE_BUFFER, chunk->mVB[type]);
            }
            upload(chunk->mVB[type], mFSStore.mVertex * sTypeSize[type] + (lo - region), hi - lo, src + (lo - start));
        }
    }
    if (!gGLManager.mHasDSA)
    {
        glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    }
}

void LLVertexBuffer::fsAttributeLocation(AttributeType type, U32& gl_buffer, U32& offset) const
{
    if (mFSStore.mChunk)
    {
        const AttributeType held = type == TYPE_TEXTURE_INDEX ? TYPE_VERTEX : type; // the w of the position
        gl_buffer = mFSStore.mChunk->mVB[held];
        offset = mFSStore.mVertex * sTypeSize[held] + (type == TYPE_TEXTURE_INDEX ? 12 : 0);
        return;
    }
    gl_buffer = mGLBuffer;
    offset = mOffsets[type];
}

// FSPerfGeometryStoreVerify: a stock draw of a store buffer must stay in its slice. Reads the CPU copy, which the
// store keeps whole.
void LLVertexBuffer::fsStoreCheckDraw(U32 start, U32 end, U32 count, U32 indices_offset, bool elements) const
{
    const FSGeomSlice& slice = mFSStore;
    std::string bad;
    if (slice.mVerts != mNumVerts || slice.mIndices != mNumIndices)
    {
        bad = llformat("slice of %u vertices and %u indices for a buffer of %u and %u", slice.mVerts, slice.mIndices, mNumVerts,
                       mNumIndices);
    }
    else if (!elements)
    {
        if (start + count > mNumVerts)
        {
            bad = llformat("glDrawArrays of vertices %u to %u past its %u", start, start + count, mNumVerts);
        }
    }
    else if (indices_offset + count > mNumIndices || end >= mNumVerts || start > end)
    {
        bad = llformat("indices %u to %u (of %u), vertex range %u to %u (of %u)", indices_offset, indices_offset + count, mNumIndices,
                       start, end, mNumVerts);
    }
    else if (mMappedIndexData)
    {
        const U16* indices = (const U16*)mMappedIndexData + indices_offset;
        for (U32 i = 0; i < count; ++i)
        {
            if (indices[i] >= mNumVerts)
            {
                bad = llformat("index %u at %u is past its %u vertices", indices[i], indices_offset + i, mNumVerts);
                break;
            }
        }
    }
    if (!bad.empty())
    {
        FSGeometryStore::noteViolation(llformat("stock draw of buffer %p (format 0x%x, chunk %u, first vertex %u, first index %u): ",
                                                this, mTypeMask, slice.mChunk ? slice.mChunk->mId : 0, slice.mVertex, slice.mIndex) +
                                       bad);
    }
}

// static
void LLVertexBuffer::fsStoreFrame(bool enabled, U32 chunk_mb, bool verify)
{
    FSGeometryStore::configure(enabled, chunk_mb, verify);
    FSGeometryStore::frame();
}
// </FS:Trish>

//----------------------------------------------------------------------------

// if no gap between region and given range exists, expand region to cover given range and return true
// otherwise return false
bool expand_region(LLVertexBuffer::MappedRegion& region, U32 start, U32 end)
{

    if (end < region.mStart ||
        start > region.mEnd)
    { //gap exists, do not merge
        return false;
    }

    region.mStart = llmin(region.mStart, start);
    region.mEnd = llmax(region.mEnd, end);

    return true;
}


// <FS:Trish> Parallel geometry: see FSMapRecorder in llvertexbuffer.h
static std::atomic<bool> sFSMapRecordingActive{ false };
static thread_local LLVertexBuffer::FSMapRecorder* tFSMapRecorder = nullptr;

//static
void LLVertexBuffer::fsSetMapRecordingActive(bool active)
{
    sFSMapRecordingActive.store(active);
}

//static
void LLVertexBuffer::fsSetThreadMapRecorder(FSMapRecorder* recorder)
{
    tFSMapRecorder = recorder;
}

//static
void LLVertexBuffer::fsReplayMap(const FSMapRecord& record)
{
    if (record.mType < 0)
    {
        record.mBuffer->mapIndexBuffer(record.mIndex, record.mCount);
    }
    else
    {
        record.mBuffer->mapVertexBuffer((AttributeType)record.mType, record.mIndex, record.mCount);
    }
}

// Returns nullptr when the calling thread is not recording (normal path).
U8* LLVertexBuffer::fsRecordMap(S32 type, U32 index, S32 count)
{
    FSMapRecorder* rec = tFSMapRecorder;
    if (!rec)
    {
        return nullptr;
    }
    if (rec->mCount < FSMapRecorder::MAX_RECORDS)
    {
        rec->mRecords[rec->mCount++] = { this, type, index, count };
    }
    else
    {
        rec->mOverflow = true;
    }
    if (type < 0)
    {
        return mMappedIndexData + sizeof(U16) * index;
    }
    return mMappedData + mOffsets[type] + sTypeSize[type] * index;
}
// </FS:Trish>

// Map for data access
U8* LLVertexBuffer::mapVertexBuffer(LLVertexBuffer::AttributeType type, U32 index, S32 count)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_VERTEX;
    // <FS:Trish> Parallel geometry: a recording worker must not touch the shared map state
    if (sFSMapRecordingActive.load(std::memory_order_relaxed))
    {
        if (U8* ptr = fsRecordMap(type, index, count))
        {
            return ptr;
        }
    }
    // </FS:Trish>
    _mapBuffer();

    if (count == -1)
    {
        count = mNumVerts - index;
    }

#if LL_DARWIN || LL_ARM64
    // Region tracking not needed on apple silicon - it recreates entire buffer
    // While mIsApple can be encountered under windows, this is a
    // macOS OpenGL behavior workaround. LL_ARM64 check might be not needed
    if (!gGLManager.mIsApple)
#endif
    if (count > 0) // <FS:Trish/> Vulkanstorm 9cceecd222: an empty range would wrap the end to 0xFFFFFFFF
    {
        U32 start = mOffsets[type] + sTypeSize[type] * index;
        U32 end = start + sTypeSize[type] * count-1;

        bool flagged = false;
        // flag region as mapped
        for (U32 i = 0; i < mMappedVertexRegions.size(); ++i)
        {
            MappedRegion& region = mMappedVertexRegions[i];
            if (expand_region(region, start, end))
            {
                flagged = true;
                break;
            }
        }

        if (!flagged)
        {
            //didn't expand an existing region, make a new one
            mMappedVertexRegions.push_back({ start, end });
        }
    }
    return mMappedData+mOffsets[type]+sTypeSize[type]*index;
}


U8* LLVertexBuffer::mapIndexBuffer(U32 index, S32 count)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_VERTEX;
    // <FS:Trish> Parallel geometry: a recording worker must not touch the shared map state
    if (sFSMapRecordingActive.load(std::memory_order_relaxed))
    {
        if (U8* ptr = fsRecordMap(-1, index, count))
        {
            return ptr;
        }
    }
    // </FS:Trish>
    _mapBuffer();

    if (count == -1)
    {
        count = mNumIndices-index;
    }

#if LL_DARWIN || LL_ARM64
    if (!gGLManager.mIsApple)
#endif
    if (count > 0) // <FS:Trish/> Vulkanstorm 9cceecd222: an empty range would wrap the end to 0xFFFFFFFF
    {
        U32 start = sizeof(U16) * index;
        U32 end = start + sizeof(U16) * count-1;

        bool flagged = false;
        // flag region as mapped
        for (U32 i = 0; i < mMappedIndexRegions.size(); ++i)
        {
            MappedRegion& region = mMappedIndexRegions[i];
            if (expand_region(region, start, end))
            {
                flagged = true;
                break;
            }
        }

        if (!flagged)
        {
            //didn't expand an existing region, make a new one
            mMappedIndexRegions.push_back({ start, end });
        }
    }

    return mMappedIndexData + sizeof(U16)*index;
}

// flush the given byte range
//  target -- "target" parameter for glBufferSubData
//  start -- first byte to copy
//  end -- last byte to copy (NOT last byte + 1)
//  data -- data to be flushed
//  dst -- mMappedData or mMappedIndexData
void LLVertexBuffer::flush_vbo(GLenum target, U32 start, U32 end, void* data, U8* dst)
{
    // <FS:Trish> Vulkanstorm 9cceecd222: an empty range (end == start - 1, which wraps to 0xFFFFFFFF for start 0) made the block loop
    // below never end; the geometry store path is guarded too
    if (end == start - 1)
    {
        return;
    }
    // </FS:Trish>
    // <FS:Trish> FSPerfGeometryStore: into the slice, attribute by attribute; nothing below applies to it
    if (mFSStore.mChunk)
    {
        fsStoreFlush(target, start, end, data, dst);
        return;
    }
    // </FS:Trish>
    // <FS:Trish> Never upload into a buffer's own object. Without DSA the upload targets the
    // bound buffer, which setBuffer() no longer binds for a buffer drawn through its own object:
    // bind it here, and leave the array tracker unset so setBuffer sets the pointers up again.
    // With DSA nothing is bound, so whichever object is bound stays.
    if (!gGLManager.mHasDSA)
    {
        fsUseDefaultVAO();
        if (target == GL_ARRAY_BUFFER && sGLRenderBuffer != mGLBuffer)
        {
            glBindBuffer(GL_ARRAY_BUFFER, mGLBuffer);
            sGLRenderBuffer = 0;
        }
        else if (target == GL_ELEMENT_ARRAY_BUFFER && sGLRenderIndices != mGLIndices)
        {
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mGLIndices);
            sGLRenderIndices = mGLIndices;
            sFSDefaultIndices = mGLIndices;
        }
    }
    // </FS:Trish>

#if LL_DARWIN || LL_ARM64
    if (gGLManager.mIsApple)
    {
        // on OS X, flush_vbo doesn't actually write to the GL buffer, so be sure to call
        // _mapBuffer to tag the buffer for flushing to GL
        _mapBuffer();
        LL_PROFILE_ZONE_NAMED_CATEGORY_VERTEX("vb memcpy");
        STOP_GLERROR;
        // copy into mapped buffer
        memcpy(dst+start, data, end-start+1);
    }
    else
#endif
    {
        // <FS:Trish> bound above when it matters (without DSA)
        //llassert(target == GL_ARRAY_BUFFER ? sGLRenderBuffer == mGLBuffer : sGLRenderIndices == mGLIndices);
        // </FS:Trish>

        // <FS:Trish> Vertex data changed, or indices: the GPU-driven arenas keep copies of both and
        // compare this serial.
        mFSContentSerial = ++sFSNextContentSerial;
        // </FS:Trish>

        // skip mapped data and stream to GPU via glBufferSubData
        if (end != 0)
        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_VERTEX("glBufferSubData");
            LL_PROFILE_ZONE_NUM(start);
            LL_PROFILE_ZONE_NUM(end);
            LL_PROFILE_ZONE_NUM(end-start);

            constexpr U32 block_size = 65536;

            for (U32 i = start; i <= end; i += block_size)
            {
                //LL_PROFILE_ZONE_NAMED_CATEGORY_VERTEX("glBufferSubData block");
                //LL_PROFILE_GPU_ZONE("glBufferSubData");
                U32 tend = llmin(i + block_size, end);
                U32 size = tend - i + 1;
                // <FS:Trish> OpenGL DSA (fe85b9f7a70)
                //glBufferSubData(target, i, size, (U8*) data + (i-start));
                if (gGLManager.mHasDSA)
                {
                    GLuint buffer_name = (target == GL_ARRAY_BUFFER) ? mGLBuffer : mGLIndices;
                    glNamedBufferSubData(buffer_name, i, size, (U8*) data + (i-start));
                }
                else
                {
                    glBufferSubData(target, i, size, (U8*) data + (i-start));
                }
                // </FS:Trish>
            }
        }
    }
}

void LLVertexBuffer::unmapBuffer()
{
    flushBuffers();
}

void LLVertexBuffer::_mapBuffer()
{
    if (!mMapped)
    {
        mMapped = true;
        sMappedBuffers.push_back(this);
    }
}

void LLVertexBuffer::_unmapBuffer()
{
    STOP_GLERROR;
    if (!mMapped)
    {
        return;
    }
    fsUseDefaultVAO(); // <FS:Trish/> the upload binds the index buffer

    mFSContentSerial = ++sFSNextContentSerial; // <FS:Trish/> vertex data may have changed

    struct SortMappedRegion
    {
        bool operator()(const MappedRegion& lhs, const MappedRegion& rhs)
        {
            return lhs.mStart < rhs.mStart;
        }
    };

#if LL_DARWIN || LL_ARM64
    if (gGLManager.mIsApple)
    {
        STOP_GLERROR;
        if (mMappedData)
        {
            if (mGLBuffer)
            {
                delete_buffers(1, &mGLBuffer);
            }
            mGLBuffer = gen_buffer();
            // <FS:Trish> OpenGL DSA (fe85b9f7a70)
            //mAttributeLayoutID = nextAttributeLayoutID(); // </FS:Beq> Apple uploads replace the GL object.
            //glBindBuffer(GL_ARRAY_BUFFER, mGLBuffer);
            //sGLRenderBuffer = mGLBuffer;
            //glBufferData(GL_ARRAY_BUFFER, mSize, mMappedData, GL_STATIC_DRAW);
            if (gGLManager.mHasDSA)
            {
                glNamedBufferData(mGLBuffer, mSize, mMappedData, GL_STATIC_DRAW);
            }
            else
            {
                mAttributeLayoutID = nextAttributeLayoutID(); // </FS:Beq> Apple uploads replace the GL object.
                glBindBuffer(GL_ARRAY_BUFFER, mGLBuffer);
                sGLRenderBuffer = mGLBuffer;
                glBufferData(GL_ARRAY_BUFFER, mSize, mMappedData, GL_STATIC_DRAW);
            }
            // </FS:Trish>
        }
        else if (mGLBuffer != sGLRenderBuffer)
        {
            glBindBuffer(GL_ARRAY_BUFFER, mGLBuffer);
            sGLRenderBuffer = mGLBuffer;
        }
        STOP_GLERROR;

        if (mMappedIndexData)
        {
            if (mGLIndices)
            {
                delete_buffers(1, &mGLIndices);
            }

            mGLIndices = gen_buffer();
            // <FS:Trish> OpenGL DSA (fe85b9f7a70)
            //glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mGLIndices);
            //sGLRenderIndices = mGLIndices;
//
            //glBufferData(GL_ELEMENT_ARRAY_BUFFER, mIndicesSize, mMappedIndexData, GL_STATIC_DRAW);
            if (gGLManager.mHasDSA)
            {
                glNamedBufferData(mGLIndices, mIndicesSize, mMappedIndexData, GL_STATIC_DRAW);
            }
            else
            {
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mGLIndices);
                sGLRenderIndices = mGLIndices;

                glBufferData(GL_ELEMENT_ARRAY_BUFFER, mIndicesSize, mMappedIndexData, GL_STATIC_DRAW);
            }
            // </FS:Trish>
        }
        else if (mGLIndices != sGLRenderIndices)
        {
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mGLIndices);
            sGLRenderIndices = mGLIndices;
        }
        STOP_GLERROR;
    }
    else
#endif // LL_DARWIN || LL_ARM64
    {
        if (!mMappedVertexRegions.empty())
        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_VERTEX("unmapBuffer - vertex");

            if (sGLRenderBuffer != mGLBuffer)
            {
                glBindBuffer(GL_ARRAY_BUFFER, mGLBuffer);
                sGLRenderBuffer = mGLBuffer;
            }

            U32 start = 0;
            U32 end = 0;

            std::sort(mMappedVertexRegions.begin(), mMappedVertexRegions.end(), SortMappedRegion());

            for (U32 i = 0; i < mMappedVertexRegions.size(); ++i)
            {
                const MappedRegion& region = mMappedVertexRegions[i];
                if (region.mStart == end + 1)
                {
                    end = region.mEnd;
                }
                else
                {
                    flush_vbo(GL_ARRAY_BUFFER, start, end, (U8*)mMappedData + start, mMappedData);
                    start = region.mStart;
                    end = region.mEnd;
                }
            }

            flush_vbo(GL_ARRAY_BUFFER, start, end, (U8*)mMappedData + start, mMappedData);
            mMappedVertexRegions.clear();
        }

        if (!mMappedIndexRegions.empty())
        {
            LL_PROFILE_ZONE_NAMED_CATEGORY_VERTEX("unmapBuffer - index");

            if (mGLIndices != sGLRenderIndices)
            {
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mGLIndices);
                sGLRenderIndices = mGLIndices;
            }
            U32 start = 0;
            U32 end = 0;

            std::sort(mMappedIndexRegions.begin(), mMappedIndexRegions.end(), SortMappedRegion());

            for (U32 i = 0; i < mMappedIndexRegions.size(); ++i)
            {
                const MappedRegion& region = mMappedIndexRegions[i];
                if (region.mStart == end + 1)
                {
                    end = region.mEnd;
                }
                else
                {
                    flush_vbo(GL_ELEMENT_ARRAY_BUFFER, start, end, (U8*)mMappedIndexData + start, mMappedIndexData);
                    start = region.mStart;
                    end = region.mEnd;
                }
            }

            flush_vbo(GL_ELEMENT_ARRAY_BUFFER, start, end, (U8*)mMappedIndexData + start, mMappedIndexData);
            mMappedIndexRegions.clear();
        }
    }
}

//----------------------------------------------------------------------------

template <class T,LLVertexBuffer::AttributeType type> struct VertexBufferStrider
{
    typedef LLStrider<T> strider_t;
    static bool get(LLVertexBuffer& vbo,
                    strider_t& strider,
                    S32 index, S32 count)
    {
        if (type == LLVertexBuffer::TYPE_INDEX)
        {
            U8* ptr = vbo.mapIndexBuffer(index, count);

            if (ptr == NULL)
            {
                LL_WARNS() << "mapIndexBuffer failed!" << LL_ENDL;
                return false;
            }

            strider = (T*)ptr;
            strider.setStride(0);
            return true;
        }
        else if (vbo.hasDataType(type))
        {
            U32 stride = LLVertexBuffer::sTypeSize[type];

            U8* ptr = vbo.mapVertexBuffer(type, index, count);

            if (ptr == NULL)
            {
                LL_WARNS() << "mapVertexBuffer failed!" << LL_ENDL;
                return false;
            }

            strider = (T*)ptr;
            strider.setStride(stride);
            return true;
        }
        else
        {
            LL_ERRS() << "VertexBufferStrider could not find valid vertex data." << LL_ENDL;
        }
        return false;
    }
};

bool LLVertexBuffer::getVertexStrider(LLStrider<LLVector3>& strider, U32 index, S32 count)
{
    return VertexBufferStrider<LLVector3,TYPE_VERTEX>::get(*this, strider, index, count);
}
bool LLVertexBuffer::getVertexStrider(LLStrider<LLVector4a>& strider, U32 index, S32 count)
{
    return VertexBufferStrider<LLVector4a,TYPE_VERTEX>::get(*this, strider, index, count);
}
bool LLVertexBuffer::getIndexStrider(LLStrider<U16>& strider, U32 index, S32 count)
{
    llassert(mIndicesStride == 2); // cannot access 32-bit indices with U16 strider
    llassert(mIndicesType == GL_UNSIGNED_SHORT);
    return VertexBufferStrider<U16,TYPE_INDEX>::get(*this, strider, index, count);
}
bool LLVertexBuffer::getTexCoord0Strider(LLStrider<LLVector2>& strider, U32 index, S32 count)
{
    return VertexBufferStrider<LLVector2,TYPE_TEXCOORD0>::get(*this, strider, index, count);
}
bool LLVertexBuffer::getTexCoord1Strider(LLStrider<LLVector2>& strider, U32 index, S32 count)
{
    return VertexBufferStrider<LLVector2,TYPE_TEXCOORD1>::get(*this, strider, index, count);
}
bool LLVertexBuffer::getTexCoord2Strider(LLStrider<LLVector2>& strider, U32 index, S32 count)
{
    return VertexBufferStrider<LLVector2,TYPE_TEXCOORD2>::get(*this, strider, index, count);
}
bool LLVertexBuffer::getNormalStrider(LLStrider<LLVector3>& strider, U32 index, S32 count)
{
    return VertexBufferStrider<LLVector3,TYPE_NORMAL>::get(*this, strider, index, count);
}
bool LLVertexBuffer::getNormalStrider(LLStrider<LLVector4a>& strider, U32 index, S32 count)
{
    return VertexBufferStrider<LLVector4a, TYPE_NORMAL>::get(*this, strider, index, count);
}
bool LLVertexBuffer::getTangentStrider(LLStrider<LLVector3>& strider, U32 index, S32 count)
{
    return VertexBufferStrider<LLVector3,TYPE_TANGENT>::get(*this, strider, index, count);
}
bool LLVertexBuffer::getTangentStrider(LLStrider<LLVector4a>& strider, U32 index, S32 count)
{
    return VertexBufferStrider<LLVector4a,TYPE_TANGENT>::get(*this, strider, index, count);
}
bool LLVertexBuffer::getColorStrider(LLStrider<LLColor4U>& strider, U32 index, S32 count)
{
    return VertexBufferStrider<LLColor4U,TYPE_COLOR>::get(*this, strider, index, count);
}
bool LLVertexBuffer::getEmissiveStrider(LLStrider<LLColor4U>& strider, U32 index, S32 count)
{
    return VertexBufferStrider<LLColor4U,TYPE_EMISSIVE>::get(*this, strider, index, count);
}
bool LLVertexBuffer::getWeightStrider(LLStrider<F32>& strider, U32 index, S32 count)
{
    return VertexBufferStrider<F32,TYPE_WEIGHT>::get(*this, strider, index, count);
}

// <FS:Ansariel> Vectorized Weight4Strider and ClothWeightStrider by Drake Arconis
//bool LLVertexBuffer::getWeight4Strider(LLStrider<LLVector4>& strider, U32 index, S32 count)
//{
//  return VertexBufferStrider<LLVector4,TYPE_WEIGHT4>::get(*this, strider, index, count);
//}
//
//bool LLVertexBuffer::getClothWeightStrider(LLStrider<LLVector4>& strider, U32 index, S32 count)
//{
//  return VertexBufferStrider<LLVector4,TYPE_CLOTHWEIGHT>::get(*this, strider, index, count);
//}
bool LLVertexBuffer::getWeight4Strider(LLStrider<LLVector4a>& strider, U32 index, S32 count)
{
    return VertexBufferStrider<LLVector4a,TYPE_WEIGHT4>::get(*this, strider, index, count);
}

bool LLVertexBuffer::getClothWeightStrider(LLStrider<LLVector4a>& strider, U32 index, S32 count)
{
    return VertexBufferStrider<LLVector4a,TYPE_CLOTHWEIGHT>::get(*this, strider, index, count);
}
// </FS:Ansariel>

//----------------------------------------------------------------------------


// Set for rendering
void LLVertexBuffer::setBuffer()
{
    STOP_GLERROR;

    if (mMapped)
    {
        LL_WARNS_ONCE() << "Missing call to unmapBuffer or flushBuffers" << LL_ENDL;
        _unmapBuffer();
    }

    // no data may be pending
    llassert(mMappedVertexRegions.empty());
    llassert(mMappedIndexRegions.empty());

    // a shader must be bound
    llassert(LLGLSLShader::sCurBoundShaderPtr);

    U32 data_mask = LLGLSLShader::sCurBoundShaderPtr->mAttributeMask;

    // this Vertex Buffer must provide all necessary attributes for currently bound shader
    llassert_msg((data_mask & mTypeMask) == data_mask,
        "Attribute mask mismatch! mTypeMask should be a superset of data_mask.  data_mask: 0x"
                << std::hex << data_mask << " mTypeMask: 0x" << mTypeMask << " Missing: 0x" << (data_mask & ~mTypeMask) <<  std::dec);

    // <FS:Beq> Do not mistake allocation/upload bindings for configured draw pointers.
    // if (sGLRenderBuffer != mGLBuffer)
    // {
    //     glBindBuffer(GL_ARRAY_BUFFER, mGLBuffer);
    //     sGLRenderBuffer = mGLBuffer;
    //
    //     setupVertexBuffer();
    // }
    // else if (sLastMask != data_mask)
    // {
    //     setupVertexBuffer();
    //     sLastMask = data_mask;
    // }
    // <FS:Trish> FSPerfVertexArrayObjects: the buffer's own object for this attribute mask
    if (sFSHaveDeadVAOs)
    {
        std::vector<U32> dead;
        {
            std::lock_guard<std::mutex> lock(sFSDeadVAOMutex);
            dead.swap(sFSDeadVAOs);
            sFSHaveDeadVAOs = false;
        }
        for (U32 vao : dead)
        {
            if (sFSBoundVAO == vao)
            {
                fsBindDefaultVAO();
            }
            glDeleteVertexArrays(1, &vao);
        }
    }
    // FSRenderSkinOnce: while the global object's pointers read this buffer's pre-skinned vertices, stay in it
    // (the checks below find its layout set up), so the draws of a run don't each rebuild it; the skinning hook
    // puts the buffer's own pointers back where a draw doesn't want them
    // ...and a buffer whose draws are about to read its skinned copy is set up there in the first place: its own
    // object would be left at the draw, after building or binding it for nothing
    const bool fs_preskinned = sFSPreskinLayout != 0 && sFSPreskinLayout == mAttributeLayoutID && sFSBoundVAO == sFSDefaultVAO;
    if (sFSVAOEnabled && mGLBuffer && !fs_preskinned && !(sFSSkinOnceServes && sFSSkinOnceServes(this)))
    {
        if (mFSVAOGeneration != sFSVAOGenerationNow)
        {   // made in an earlier context: the names are gone with it
            for (FSVAO& v : mFSVAO)
            {
                v = FSVAO();
            }
            mFSVAOGeneration = sFSVAOGenerationNow;
            mFSUses = 0;
        }
        if (mFSUses < 2 && mFSLastUseFrame != sFSFrame)
        {   // drawn in another frame than before
            ++mFSUses;
            mFSLastUseFrame = sFSFrame;
        }
        if (mFSUses >= 2)
        {
            FSVAO* slot = nullptr;
            FSVAO* oldest = &mFSVAO[0];   // an empty slot, or the least recently used one
            for (FSVAO& v : mFSVAO)
            {
                if (v.mVAO && v.mMask == data_mask)
                {
                    slot = &v;
                    break;
                }
                if (oldest->mVAO && (!v.mVAO || v.mLastUse < oldest->mLastUse))
                {
                    oldest = &v;
                }
            }
            if (!slot)
            {   // build it: the same calls as below, captured once
                slot = oldest;
                if (slot->mVAO)
                {
                    if (sFSBoundVAO == slot->mVAO)
                    {
                        fsBindDefaultVAO();
                    }
                    glDeleteVertexArrays(1, &slot->mVAO);
                    slot->mVAO = 0;
                }
                if (sFSBoundVAO == sFSDefaultVAO)
                {
                    sFSDefaultIndices = sGLRenderIndices;
                }
                U32 vao = 0;
                glGenVertexArrays(1, &vao);
                glBindVertexArray(vao);
                sFSBoundVAO = vao;
                glBindBuffer(GL_ARRAY_BUFFER, mGLBuffer);
                sGLRenderBuffer = mGLBuffer;
                setupVertexBuffer();
                for (U32 i = 0; i < TYPE_MAX; ++i)
                {
                    if (data_mask & (1 << i))
                    {
                        glEnableVertexAttribArray(i);
                    }
                }
                if (mGLIndices)
                {
                    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mGLIndices);
                }
                slot->mVAO = vao;
                slot->mMask = data_mask;
            }
            else if (sFSBoundVAO != slot->mVAO)
            {
                if (sFSBoundVAO == sFSDefaultVAO)
                {
                    sFSDefaultIndices = sGLRenderIndices;
                }
                glBindVertexArray(slot->mVAO);
                sFSBoundVAO = slot->mVAO;
            }
            slot->mLastUse = ++sFSVAOClock;
            sGLRenderIndices = mGLIndices;  // this object's index buffer
            sGLRenderBuffer = mGLBuffer;    // as the draw checks expect; the layout is captured
            STOP_GLERROR;
            return;
        }
    }
    fsUseDefaultVAO();
    // </FS:Trish>

    if (sGLRenderBuffer != mGLBuffer)
    {
        glBindBuffer(GL_ARRAY_BUFFER, mGLBuffer);
        sGLRenderBuffer = mGLBuffer;
    }

    // Upload binding, attribute enables and attribute pointers are independent
    // state. Only setupVertexBuffer() can mark this layout/mask as configured.
    if (sConfiguredAttributeLayoutID != mAttributeLayoutID
        || sConfiguredAttributeBuffer != mGLBuffer
        || sConfiguredAttributeMask != data_mask)
    {
        setupVertexBuffer();
    }
    // </FS:Beq>

    if (mGLIndices != sGLRenderIndices)
    {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mGLIndices);
        sGLRenderIndices = mGLIndices;
    }

    STOP_GLERROR;
}


// virtual (default)
void LLVertexBuffer::setupVertexBuffer()
{
    STOP_GLERROR;
    U8* base = nullptr;

    U32 data_mask = LLGLSLShader::sCurBoundShaderPtr->mAttributeMask;

    // <FS:Trish> FSPerfGeometryStore: each attribute from its chunk buffer, at the slice's first vertex
    if (mFSStore.mChunk)
    {
        fsSetupStoreAttributes(data_mask);
        return;
    }
    // </FS:Trish>

    if (data_mask & MAP_NORMAL)
    {
        AttributeType loc = TYPE_NORMAL;
        void* ptr = (void*)(base + mOffsets[TYPE_NORMAL]);
        glVertexAttribPointer(loc, 3, GL_FLOAT, GL_FALSE, LLVertexBuffer::sTypeSize[TYPE_NORMAL], ptr);
    }
    if (data_mask & MAP_TEXCOORD3)
    {
        AttributeType loc = TYPE_TEXCOORD3;
        void* ptr = (void*)(base + mOffsets[TYPE_TEXCOORD3]);
        glVertexAttribPointer(loc, 2, GL_FLOAT, GL_FALSE, LLVertexBuffer::sTypeSize[TYPE_TEXCOORD3], ptr);
    }
    if (data_mask & MAP_TEXCOORD2)
    {
        AttributeType loc = TYPE_TEXCOORD2;
        void* ptr = (void*)(base + mOffsets[TYPE_TEXCOORD2]);
        glVertexAttribPointer(loc, 2, GL_FLOAT, GL_FALSE, LLVertexBuffer::sTypeSize[TYPE_TEXCOORD2], ptr);
    }
    if (data_mask & MAP_TEXCOORD1)
    {
        AttributeType loc = TYPE_TEXCOORD1;
        void* ptr = (void*)(base + mOffsets[TYPE_TEXCOORD1]);
        glVertexAttribPointer(loc, 2, GL_FLOAT, GL_FALSE, LLVertexBuffer::sTypeSize[TYPE_TEXCOORD1], ptr);
    }
    if (data_mask & MAP_TANGENT)
    {
        AttributeType loc = TYPE_TANGENT;
        void* ptr = (void*)(base + mOffsets[TYPE_TANGENT]);
        glVertexAttribPointer(loc, 4, GL_FLOAT, GL_FALSE, LLVertexBuffer::sTypeSize[TYPE_TANGENT], ptr);
    }
    if (data_mask & MAP_TEXCOORD0)
    {
        AttributeType loc = TYPE_TEXCOORD0;
        void* ptr = (void*)(base + mOffsets[TYPE_TEXCOORD0]);
        glVertexAttribPointer(loc, 2, GL_FLOAT, GL_FALSE, LLVertexBuffer::sTypeSize[TYPE_TEXCOORD0], ptr);
    }
    if (data_mask & MAP_COLOR)
    {
        AttributeType loc = TYPE_COLOR;
        //bind emissive instead of color pointer if emissive is present
        void* ptr = (data_mask & MAP_EMISSIVE) ? (void*)(base + mOffsets[TYPE_EMISSIVE]) : (void*)(base + mOffsets[TYPE_COLOR]);
        glVertexAttribPointer(loc, 4, GL_UNSIGNED_BYTE, GL_TRUE, LLVertexBuffer::sTypeSize[TYPE_COLOR], ptr);
    }
    if (data_mask & MAP_EMISSIVE)
    {
        AttributeType loc = TYPE_EMISSIVE;
        void* ptr = (void*)(base + mOffsets[TYPE_EMISSIVE]);
        glVertexAttribPointer(loc, 4, GL_UNSIGNED_BYTE, GL_TRUE, LLVertexBuffer::sTypeSize[TYPE_EMISSIVE], ptr);

        if (!(data_mask & MAP_COLOR))
        { //map emissive to color channel when color is not also being bound to avoid unnecessary shader swaps
            loc = TYPE_COLOR;
            glVertexAttribPointer(loc, 4, GL_UNSIGNED_BYTE, GL_TRUE, LLVertexBuffer::sTypeSize[TYPE_EMISSIVE], ptr);
        }
    }
    if (data_mask & MAP_WEIGHT)
    {
        AttributeType loc = TYPE_WEIGHT;
        void* ptr = (void*)(base + mOffsets[TYPE_WEIGHT]);
        glVertexAttribPointer(loc, 1, GL_FLOAT, GL_FALSE, LLVertexBuffer::sTypeSize[TYPE_WEIGHT], ptr);
    }
    if (data_mask & MAP_WEIGHT4)
    {
        AttributeType loc = TYPE_WEIGHT4;
        void* ptr = (void*)(base + mOffsets[TYPE_WEIGHT4]);
        glVertexAttribPointer(loc, 4, GL_FLOAT, GL_FALSE, LLVertexBuffer::sTypeSize[TYPE_WEIGHT4], ptr);
    }
    if (data_mask & MAP_JOINT)
    {
        AttributeType loc = TYPE_JOINT;
        void* ptr = (void*)(base + mOffsets[TYPE_JOINT]);
        glVertexAttribIPointer(loc, 4, GL_UNSIGNED_SHORT, LLVertexBuffer::sTypeSize[TYPE_JOINT], ptr);
    }
    if (data_mask & MAP_CLOTHWEIGHT)
    {
        AttributeType loc = TYPE_CLOTHWEIGHT;
        void* ptr = (void*)(base + mOffsets[TYPE_CLOTHWEIGHT]);
        glVertexAttribPointer(loc, 4, GL_FLOAT, GL_TRUE, LLVertexBuffer::sTypeSize[TYPE_CLOTHWEIGHT], ptr);
    }
    if (data_mask & MAP_TEXTURE_INDEX)
    {
        AttributeType loc = TYPE_TEXTURE_INDEX;
        void* ptr = (void*)(base + mOffsets[TYPE_VERTEX] + 12);
        glVertexAttribIPointer(loc, 1, GL_UNSIGNED_INT, LLVertexBuffer::sTypeSize[TYPE_VERTEX], ptr);
    }
    if (data_mask & MAP_VERTEX)
    {
        AttributeType loc = TYPE_VERTEX;
        void* ptr = (void*)(base + mOffsets[TYPE_VERTEX]);
        glVertexAttribPointer(loc, 3, GL_FLOAT, GL_FALSE, LLVertexBuffer::sTypeSize[TYPE_VERTEX], ptr);
    }
    // <FS:Beq> Record only the layout whose pointers were actually submitted.
    sConfiguredAttributeLayoutID = mAttributeLayoutID;
    sConfiguredAttributeBuffer = mGLBuffer;
    sConfiguredAttributeMask = data_mask;
    // </FS:Beq>
    sFSPreskinLayout = 0; // <FS:Trish/> FSRenderSkinOnce: every pointer is this buffer's own again
    STOP_GLERROR;
}

// <FS:Trish> FSPerfGeometryStore: setupVertexBuffer for a buffer in the store. The same formats, but each attribute
// reads its chunk buffer from the slice's first vertex on, so the draws' vertex numbers stay the buffer's own. Done
// with glVertexAttribPointer and a bind per buffer, not ARB_vertex_attrib_binding: everything else that points
// attributes (setupVertexBuffer, the skin-once hook, the arenas, the buffers' own vertex array objects capturing
// this) uses glVertexAttribPointer, which resets an attribute's binding, so a format set once per mask would need
// putting back after each of them; a redundant bind costs nothing (the render thread's recorder drops it).
// Leaves the chunk's position buffer bound, which is mGLBuffer, as the draws' checks expect.
void LLVertexBuffer::fsSetupStoreAttributes(U32 data_mask)
{
    const FSGeomChunk* chunk = mFSStore.mChunk;
    const size_t first = mFSStore.mVertex;
    U32 bound = sGLRenderBuffer;
    auto at = [&](AttributeType type) -> void*
    {
        // An attribute the chunk lacks (a shader wanting more than the buffer's mask; only asserted in setBuffer) reads
        // the positions instead: buffer 0 made the offset a client pointer to a small address in a compatibility context
        //const U32 buffer = chunk->mVB[type];
        const U32 buffer = FSGeometryStore::attributeBuffer(chunk, type);
        if (buffer != bound)
        {
            glBindBuffer(GL_ARRAY_BUFFER, buffer);
            bound = buffer;
        }
        return (void*)(first * sTypeSize[type]);
    };

    if (data_mask & MAP_NORMAL)
    {
        glVertexAttribPointer(TYPE_NORMAL, 3, GL_FLOAT, GL_FALSE, sTypeSize[TYPE_NORMAL], at(TYPE_NORMAL));
    }
    if (data_mask & MAP_TEXCOORD3)
    {
        glVertexAttribPointer(TYPE_TEXCOORD3, 2, GL_FLOAT, GL_FALSE, sTypeSize[TYPE_TEXCOORD3], at(TYPE_TEXCOORD3));
    }
    if (data_mask & MAP_TEXCOORD2)
    {
        glVertexAttribPointer(TYPE_TEXCOORD2, 2, GL_FLOAT, GL_FALSE, sTypeSize[TYPE_TEXCOORD2], at(TYPE_TEXCOORD2));
    }
    if (data_mask & MAP_TEXCOORD1)
    {
        glVertexAttribPointer(TYPE_TEXCOORD1, 2, GL_FLOAT, GL_FALSE, sTypeSize[TYPE_TEXCOORD1], at(TYPE_TEXCOORD1));
    }
    if (data_mask & MAP_TANGENT)
    {
        glVertexAttribPointer(TYPE_TANGENT, 4, GL_FLOAT, GL_FALSE, sTypeSize[TYPE_TANGENT], at(TYPE_TANGENT));
    }
    if (data_mask & MAP_TEXCOORD0)
    {
        glVertexAttribPointer(TYPE_TEXCOORD0, 2, GL_FLOAT, GL_FALSE, sTypeSize[TYPE_TEXCOORD0], at(TYPE_TEXCOORD0));
    }
    if (data_mask & MAP_COLOR)
    {   // emissive instead of color when both are wanted, as setupVertexBuffer
        void* ptr = (data_mask & MAP_EMISSIVE) ? at(TYPE_EMISSIVE) : at(TYPE_COLOR);
        glVertexAttribPointer(TYPE_COLOR, 4, GL_UNSIGNED_BYTE, GL_TRUE, sTypeSize[TYPE_COLOR], ptr);
    }
    if (data_mask & MAP_EMISSIVE)
    {
        void* ptr = at(TYPE_EMISSIVE);
        glVertexAttribPointer(TYPE_EMISSIVE, 4, GL_UNSIGNED_BYTE, GL_TRUE, sTypeSize[TYPE_EMISSIVE], ptr);
        if (!(data_mask & MAP_COLOR))
        {
            glVertexAttribPointer(TYPE_COLOR, 4, GL_UNSIGNED_BYTE, GL_TRUE, sTypeSize[TYPE_EMISSIVE], ptr);
        }
    }
    if (data_mask & MAP_WEIGHT)
    {
        glVertexAttribPointer(TYPE_WEIGHT, 1, GL_FLOAT, GL_FALSE, sTypeSize[TYPE_WEIGHT], at(TYPE_WEIGHT));
    }
    if (data_mask & MAP_WEIGHT4)
    {
        glVertexAttribPointer(TYPE_WEIGHT4, 4, GL_FLOAT, GL_FALSE, sTypeSize[TYPE_WEIGHT4], at(TYPE_WEIGHT4));
    }
    if (data_mask & MAP_JOINT)
    {
        glVertexAttribIPointer(TYPE_JOINT, 4, GL_UNSIGNED_SHORT, sTypeSize[TYPE_JOINT], at(TYPE_JOINT));
    }
    if (data_mask & MAP_CLOTHWEIGHT)
    {
        glVertexAttribPointer(TYPE_CLOTHWEIGHT, 4, GL_FLOAT, GL_TRUE, sTypeSize[TYPE_CLOTHWEIGHT], at(TYPE_CLOTHWEIGHT));
    }
    if (data_mask & MAP_TEXTURE_INDEX)
    {   // the w of the position
        void* ptr = (void*)((size_t)at(TYPE_VERTEX) + 12);
        glVertexAttribIPointer(TYPE_TEXTURE_INDEX, 1, GL_UNSIGNED_INT, sTypeSize[TYPE_VERTEX], ptr);
    }
    if (data_mask & MAP_VERTEX)
    {
        glVertexAttribPointer(TYPE_VERTEX, 3, GL_FLOAT, GL_FALSE, sTypeSize[TYPE_VERTEX], at(TYPE_VERTEX));
    }
    if (bound != mGLBuffer)
    {
        glBindBuffer(GL_ARRAY_BUFFER, mGLBuffer);
    }
    sGLRenderBuffer = mGLBuffer;
    sConfiguredAttributeLayoutID = mAttributeLayoutID;
    sConfiguredAttributeBuffer = mGLBuffer;
    sConfiguredAttributeMask = data_mask;
    sFSPreskinLayout = 0; // FSRenderSkinOnce: every pointer is this buffer's own again
    STOP_GLERROR;
}
// </FS:Trish>

// <FS:Trish> FSRenderSkinOnce (see the header). Main thread, with a skinning program bound and this buffer set.
bool LLVertexBuffer::fsBindPreskinned(U32 gl_buffer, U32 first, U32 capacity) const
{
    LLGLSLShader* shader = LLGLSLShader::sCurBoundShaderPtr;
    if (!shader || !gl_buffer || !mGLBuffer)
    {
        return false;
    }
    const U32 data_mask = shader->mAttributeMask;
    if (sFSPreskinLayout == mAttributeLayoutID && sFSPreskinBuffer == gl_buffer && sFSPreskinFirst == first &&
        sFSPreskinCapacity == capacity && sFSBoundVAO == sFSDefaultVAO && sConfiguredAttributeMask == data_mask &&
        sGLRenderBuffer == mGLBuffer && sGLRenderIndices == mGLIndices)
    {   // already so
        return false;
    }
    // The global object with this program's arrays enabled: a buffer's own object must keep its own pointers.
    // Every attribute from this buffer first, as setBuffer() would, then the three skinned ones moved over. When
    // the global object is bound and its pointers are this buffer's for this program already (setBuffer() just
    // set them up, or they read an earlier copy of it), only the three are moved.
    const bool own_pointers = sFSBoundVAO == sFSDefaultVAO && sConfiguredAttributeLayoutID == mAttributeLayoutID &&
                              sConfiguredAttributeBuffer == mGLBuffer && sConfiguredAttributeMask == data_mask;
    setupClientArrays(data_mask);
    if (sGLRenderBuffer != mGLBuffer)
    {
        glBindBuffer(GL_ARRAY_BUFFER, mGLBuffer);
        sGLRenderBuffer = mGLBuffer;
    }
    if (!own_pointers)
    {
        const_cast<LLVertexBuffer*>(this)->setupVertexBuffer();
    }
    if (mGLIndices != sGLRenderIndices)
    {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mGLIndices);
        sGLRenderIndices = mGLIndices;
    }

    const size_t stride = sizeof(LLVector4);
    const size_t base = (size_t)first * stride;
    const size_t region = (size_t)capacity * stride;
    glBindBuffer(GL_ARRAY_BUFFER, gl_buffer);
    if (data_mask & MAP_VERTEX)
    {
        glVertexAttribPointer(TYPE_VERTEX, 3, GL_FLOAT, GL_FALSE, (GLsizei)stride, (void*)base);
    }
    if (data_mask & MAP_NORMAL)
    {
        glVertexAttribPointer(TYPE_NORMAL, 3, GL_FLOAT, GL_FALSE, (GLsizei)stride, (void*)(region + base));
    }
    if (data_mask & MAP_TANGENT)
    {
        glVertexAttribPointer(TYPE_TANGENT, 4, GL_FLOAT, GL_FALSE, (GLsizei)stride, (void*)(2 * region + base));
    }
    glBindBuffer(GL_ARRAY_BUFFER, mGLBuffer);   // the texture index and the rest stay this buffer's

    sFSPreskinLayout = mAttributeLayoutID;
    sFSPreskinBuffer = gl_buffer;
    sFSPreskinFirst = first;
    sFSPreskinCapacity = capacity;
    STOP_GLERROR;
    return true;
}

void LLVertexBuffer::fsEndPreskinned() const
{
    if (sFSPreskinLayout == 0 || sFSPreskinLayout != mAttributeLayoutID || !mGLBuffer)
    {
        return;
    }
    if (sFSBoundVAO != sFSDefaultVAO)
    {   // the pointers that read pre-skinned vertices are in the global object, not the one bound
        return;
    }
    if (sGLRenderBuffer != mGLBuffer)
    {
        glBindBuffer(GL_ARRAY_BUFFER, mGLBuffer);
        sGLRenderBuffer = mGLBuffer;
    }
    const_cast<LLVertexBuffer*>(this)->setupVertexBuffer();
    STOP_GLERROR;
}
// </FS:Trish>

void LLVertexBuffer::setPositionData(const LLVector4a* data)
{
    flush_vbo(GL_ARRAY_BUFFER, 0, sizeof(LLVector4a) * getNumVerts()-1, (U8*) data, mMappedData);
}

void LLVertexBuffer::setTexCoord0Data(const LLVector2* data)
{
    flush_vbo(GL_ARRAY_BUFFER, mOffsets[TYPE_TEXCOORD0], mOffsets[TYPE_TEXCOORD0] + sTypeSize[TYPE_TEXCOORD0] * getNumVerts() - 1, (U8*)data, mMappedData);
}

void LLVertexBuffer::setTexCoord1Data(const LLVector2* data)
{
    flush_vbo(GL_ARRAY_BUFFER, mOffsets[TYPE_TEXCOORD1], mOffsets[TYPE_TEXCOORD1] + sTypeSize[TYPE_TEXCOORD1] * getNumVerts() - 1, (U8*)data, mMappedData);
}

void LLVertexBuffer::setColorData(const LLColor4U* data)
{
    flush_vbo(GL_ARRAY_BUFFER, mOffsets[TYPE_COLOR], mOffsets[TYPE_COLOR] + sTypeSize[TYPE_COLOR] * getNumVerts() - 1, (U8*) data, mMappedData);
}

void LLVertexBuffer::setNormalData(const LLVector4a* data)
{
    flush_vbo(GL_ARRAY_BUFFER, mOffsets[TYPE_NORMAL], mOffsets[TYPE_NORMAL] + sTypeSize[TYPE_NORMAL] * getNumVerts() - 1, (U8*) data, mMappedData);
}

void LLVertexBuffer::setTangentData(const LLVector4a* data)
{
    flush_vbo(GL_ARRAY_BUFFER, mOffsets[TYPE_TANGENT], mOffsets[TYPE_TANGENT] + sTypeSize[TYPE_TANGENT] * getNumVerts() - 1, (U8*) data, mMappedData);
}

void LLVertexBuffer::setWeight4Data(const LLVector4a* data)
{
    flush_vbo(GL_ARRAY_BUFFER, mOffsets[TYPE_WEIGHT4], mOffsets[TYPE_WEIGHT4] + sTypeSize[TYPE_WEIGHT4] * getNumVerts() - 1, (U8*) data, mMappedData);
}

void LLVertexBuffer::setJointData(const U64* data)
{
    flush_vbo(GL_ARRAY_BUFFER, mOffsets[TYPE_JOINT], mOffsets[TYPE_JOINT] + sTypeSize[TYPE_JOINT] * getNumVerts() - 1, (U8*) data, mMappedData);
}

void LLVertexBuffer::setIndexData(const U16* data)
{
    flush_vbo(GL_ELEMENT_ARRAY_BUFFER, 0, sizeof(U16) * getNumIndices() - 1, (U8*) data, mMappedIndexData);
}

void LLVertexBuffer::setIndexData(const U32* data)
{
    fsStoreEvict(FSGeometryStore::STOCK_INDEX32); // <FS:Trish/> FSPerfGeometryStore: 16 bit indices only
    if (mIndicesType != GL_UNSIGNED_INT)
    { // HACK -- vertex buffers are initialized as 16-bit indices, but can be switched to 32-bit indices
        mIndicesType = GL_UNSIGNED_INT;
        mIndicesStride = 4;
        mNumIndices /= 2;
    }
    flush_vbo(GL_ELEMENT_ARRAY_BUFFER, 0, sizeof(U32) * getNumIndices() - 1, (U8*)data, mMappedIndexData);
}

void LLVertexBuffer::setPositionData(const LLVector4a* data, U32 offset, U32 count)
{
    flush_vbo(GL_ARRAY_BUFFER, offset * sizeof(LLVector4a), (offset + count) * sizeof(LLVector4a) - 1, (U8*)data, mMappedData);
}

void LLVertexBuffer::setNormalData(const LLVector4a* data, U32 offset, U32 count)
{
    flush_vbo(GL_ARRAY_BUFFER, mOffsets[TYPE_NORMAL] + offset * sTypeSize[TYPE_NORMAL], mOffsets[TYPE_NORMAL] + (offset + count) * sTypeSize[TYPE_NORMAL] - 1, (U8*)data, mMappedData);
}

void LLVertexBuffer::setTexCoord0Data(const LLVector2* data, U32 offset, U32 count)
{
    flush_vbo(GL_ARRAY_BUFFER, mOffsets[TYPE_TEXCOORD0] + offset * sTypeSize[TYPE_TEXCOORD0], mOffsets[TYPE_TEXCOORD0] + (offset + count) * sTypeSize[TYPE_TEXCOORD0] - 1, (U8*)data, mMappedData);
}

void LLVertexBuffer::setTexCoord1Data(const LLVector2* data, U32 offset, U32 count)
{
    flush_vbo(GL_ARRAY_BUFFER, mOffsets[TYPE_TEXCOORD1] + offset * sTypeSize[TYPE_TEXCOORD1], mOffsets[TYPE_TEXCOORD1] + (offset + count) * sTypeSize[TYPE_TEXCOORD1] - 1, (U8*)data, mMappedData);
}

void LLVertexBuffer::setColorData(const LLColor4U* data, U32 offset, U32 count)
{
    flush_vbo(GL_ARRAY_BUFFER, mOffsets[TYPE_COLOR] + offset * sTypeSize[TYPE_COLOR], mOffsets[TYPE_COLOR] + (offset + count) * sTypeSize[TYPE_COLOR] - 1, (U8*)data, mMappedData);
}

void LLVertexBuffer::setTangentData(const LLVector4a* data, U32 offset, U32 count)
{
    flush_vbo(GL_ARRAY_BUFFER, mOffsets[TYPE_TANGENT] + offset * sTypeSize[TYPE_TANGENT], mOffsets[TYPE_TANGENT] + (offset + count) * sTypeSize[TYPE_TANGENT] - 1, (U8*)data, mMappedData);
}

void LLVertexBuffer::setWeight4Data(const LLVector4a* data, U32 offset, U32 count)
{
    flush_vbo(GL_ARRAY_BUFFER, mOffsets[TYPE_WEIGHT4] + offset * sTypeSize[TYPE_WEIGHT4], mOffsets[TYPE_WEIGHT4] + (offset + count) * sTypeSize[TYPE_WEIGHT4] - 1, (U8*)data, mMappedData);
}

void LLVertexBuffer::setJointData(const U64* data, U32 offset, U32 count)
{
    flush_vbo(GL_ARRAY_BUFFER, mOffsets[TYPE_JOINT] + offset * sTypeSize[TYPE_JOINT], mOffsets[TYPE_JOINT] + (offset + count) * sTypeSize[TYPE_JOINT] - 1, (U8*)data, mMappedData);
}

void LLVertexBuffer::setIndexData(const U16* data, U32 offset, U32 count)
{
    flush_vbo(GL_ELEMENT_ARRAY_BUFFER, offset * sizeof(U16), (offset + count) * sizeof(U16) - 1, (U8*)data, mMappedIndexData);
}

void LLVertexBuffer::setIndexData(const U32* data, U32 offset, U32 count)
{
    fsStoreEvict(FSGeometryStore::STOCK_INDEX32); // <FS:Trish/> FSPerfGeometryStore: 16 bit indices only
    if (mIndicesType != GL_UNSIGNED_INT)
    { // HACK -- vertex buffers are initialized as 16-bit indices, but can be switched to 32-bit indices
        mIndicesType = GL_UNSIGNED_INT;
        mIndicesStride = 4;
        mNumIndices /= 2;
    }
    flush_vbo(GL_ELEMENT_ARRAY_BUFFER, offset * sizeof(U32), (offset + count) * sizeof(U32) - 1, (U8*)data, mMappedIndexData);
}




