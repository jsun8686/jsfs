#include "kernel_operator.h"

#include "simt_api/asc_simt.h"
#include "simt_api/cooperative_groups.h"

#include "asccomm/asccomm_simt.h"

using namespace AscendC;

namespace {

constexpr uint32_t MF_SIMT_LANES = 1024;
constexpr uint64_t MF_STATUS_DONE = 1ULL << 32;
constexpr uint64_t MF_STAGE_ENTRY = 0xE1;
constexpr uint64_t MF_STAGE_INIT_OK = 0xE2;
constexpr uint64_t MF_STAGE_QUEUE_OK = 0xE3;
constexpr uint64_t MF_STAGE_COMMIT_OK = 0xE4;

struct MfTableEntry {
    uint64_t dst;
    uint64_t src;
    uint64_t len;
    uint32_t dir;
    uint32_t channel_idx;
};

__simt_vf__ __launch_bounds__(MF_SIMT_LANES) inline void MfBatchCopyVf(
    __gm__ uint64_t* statusSlot, const __gm__ MfTableEntry* segs, uint64_t segBegin,
    uint64_t segEnd, const __gm__ uint64_t* channels, uint32_t channelCount,
    __ubuf__ uint8_t* batchBuf, __ubuf__ uint64_t* errState, __ubuf__ uint64_t* firstInv)
{
    auto group = cooperative_groups::this_thread_block();
    const uint32_t rank = static_cast<uint32_t>(group.thread_rank());

    if (rank == 0) {
        errState[0] = 0;
        errState[1] = 0;
        statusSlot[0] = MF_STAGE_ENTRY;
        statusSlot[1] = 0;
        statusSlot[2] = 0xFFFFFFFFull;
    }
    group.sync();

    const uint64_t coreSegs = segEnd - segBegin;
    const uint64_t laneSegs = (coreSegs + MF_SIMT_LANES - 1) / MF_SIMT_LANES;
    const uint64_t lo = segBegin + static_cast<uint64_t>(rank) * laneSegs;
    const uint64_t hi = (lo + laneSegs < segEnd) ? lo + laneSegs : segEnd;
    uint64_t inv = ~0ULL;
    for (uint64_t i = lo; i < hi; ++i) {
        if (segs[i].len == 0 || segs[i].channel_idx >= channelCount) {
            inv = i;
            break;
        }
    }
    firstInv[rank] = inv;
    group.sync();
    if (rank == 0) {
        uint64_t best = ~0ULL;
        for (uint32_t i = 0; i < MF_SIMT_LANES; ++i) {
            if (firstInv[i] < best) {
                best = firstInv[i];
            }
        }
        if (best != ~0ULL) {
            errState[0] = 0x110;
            errState[1] = best;
        }
    }
    group.sync();
    const uint64_t preErr = errState[0];
    const uint64_t preFailed = errState[1];

    uint64_t errCode = preErr;
    uint64_t doneSegs = 0;
    if (errCode == 0) {
        asc::simt::asccomm<> ac;
        const int32_t initStatus = ac.init(nullptr, 0);
        if (initStatus != 0) {
            errCode = 0x2FF + (static_cast<uint64_t>(static_cast<uint32_t>(initStatus)) << 16);
        } else {
            if (rank == 0) {
                statusSlot[0] = MF_STAGE_INIT_OK;
            }
            uint64_t i = segBegin;
            while (i < segEnd && errCode == 0) {
                const uint32_t ch = segs[i].channel_idx;
                uint64_t runEnd = i;
                while (runEnd < segEnd && segs[runEnd].channel_idx == ch) {
                    ++runEnd;
                }
                const uint64_t runLen = runEnd - i;
                asc::simt::ubc_ctp_batch_handle batch =
                    ac.make_batch_handle(channels[ch], batchBuf, 256, group);

                const uint64_t total = (runLen + MF_SIMT_LANES - 1) / MF_SIMT_LANES * MF_SIMT_LANES;
                bool pending = false;
                bool failed = false;
                for (uint64_t base = 0; base < total && !failed; base += MF_SIMT_LANES) {
                    const uint64_t idx = base + rank;
                    const uint64_t k = (idx < runLen) ? i + idx : runEnd - 1;
                    const __gm__ MfTableEntry* entry = segs + k;
                    __gm__ void* dst = reinterpret_cast<__gm__ void*>(entry->dst);
                    __gm__ void* src = reinterpret_cast<__gm__ void*>(entry->src);
                    int32_t st = 0;
                    if (entry->dir == 0) {
                        st = ac.write_nbi(batch, dst, src, entry->len, group);
                    } else {
                        st = ac.read_nbi(batch, dst, src, entry->len, group);
                    }
                    if (st != 0 && pending) {
                        const int32_t cs = ac.batch_commit(batch, group);
                        if (cs != 0) {
                            if (rank == 0) {
                                errState[0] = 0x400 +
                                               (static_cast<uint64_t>(static_cast<uint32_t>(cs)) &
                                                0xFFFFFF);
                            }
                            failed = true;
                            break;
                        }
                        if (rank == 0) {
                            errState[1] = static_cast<uint64_t>(
                                static_cast<int64_t>(ac.drain(batch)));
                        }
                        group.sync();
                        const int32_t ds = static_cast<int32_t>(static_cast<int64_t>(errState[1]));
                        if (ds != 0) {
                            if (rank == 0) {
                                errState[0] = 0x500 +
                                               (static_cast<uint64_t>(static_cast<uint32_t>(ds)) &
                                                0xFFFFFF);
                            }
                            failed = true;
                            break;
                        }
                        if (entry->dir == 0) {
                            st = ac.write_nbi(batch, dst, src, entry->len, group);
                        } else {
                            st = ac.read_nbi(batch, dst, src, entry->len, group);
                        }
                    }
                    if (st != 0) {
                        if (rank == 0) {
                            errState[0] = 0x200 + ((k - segBegin) & 0xFF) +
                                          (static_cast<uint64_t>(static_cast<uint32_t>(st)) << 16);
                            errState[1] = k - segBegin;
                        }
                        failed = true;
                        break;
                    }
                    pending = true;
                }
                if (!failed && pending) {
                    const int32_t cs = ac.batch_commit(batch, group);
                    if (cs != 0) {
                        if (rank == 0) {
                            errState[0] = 0x400 +
                                           (static_cast<uint64_t>(static_cast<uint32_t>(cs)) &
                                            0xFFFFFF);
                        }
                        failed = true;
                    }
                }
                group.sync();
                if (rank == 0 && !failed && pending) {
                    const int32_t ds = ac.drain(batch);
                    if (ds != 0) {
                        errState[0] = 0x500 + (static_cast<uint64_t>(static_cast<uint32_t>(ds)) &
                                                0xFFFFFF);
                    }
                }
                group.sync();
                errCode = errState[0];
                if (errCode == 0 && !failed) {
                    doneSegs += runLen;
                }
                i = runEnd;
            }
            if (rank == 0 && errCode == 0) {
                statusSlot[0] = MF_STAGE_QUEUE_OK;
            }
        }
    }

    if (rank == 0) {
        if (errCode == 0) {
            statusSlot[0] = MF_STAGE_COMMIT_OK;
            statusSlot[1] = doneSegs;
            statusSlot[2] = 0xFFFFFFFFull;
        } else {
            statusSlot[1] = doneSegs;
            statusSlot[2] = preErr != 0 ? preFailed : errState[1];
        }
        statusSlot[0] = MF_STATUS_DONE | (errCode & 0xFFFFFFFFull);
        asc_threadfence();
    }
}

}  // namespace

extern "C" __global__ __aicore__ void mf_batch_copy(uint64_t segs, uint64_t segCount,
                                                    uint64_t channels, uint64_t channelCount,
                                                    uint64_t status)
{
    const uint32_t coreId = GetBlockIdx();
    const uint32_t coreCount = GetBlockNum();
    const uint64_t segsPerCore = segCount / coreCount;
    const uint64_t tailCores = segCount % coreCount;
    const uint64_t segBegin =
        static_cast<uint64_t>(coreId) * segsPerCore + (coreId < tailCores ? coreId : tailCores);
    const uint64_t segEnd = segBegin + segsPerCore + (coreId < tailCores ? 1 : 0);

    __gm__ uint64_t* statusSlot =
        reinterpret_cast<__gm__ uint64_t*>(status + static_cast<uint64_t>(coreId) * 64);
    const __gm__ MfTableEntry* table = reinterpret_cast<const __gm__ MfTableEntry*>(segs);
    const __gm__ uint64_t* channel_table = reinterpret_cast<const __gm__ uint64_t*>(channels);

    if (segBegin >= segEnd) {
        if (coreId == 0) {
            statusSlot[1] = 0;
            statusSlot[2] = 0xFFFFFFFFull;
            statusSlot[0] = MF_STATUS_DONE;
            dsb(mem_dsb_t::DSB_DDR);
        }
        return;
    }

    alignas(128) __ubuf__ uint8_t batchBuffer[32];
    alignas(16) __ubuf__ uint64_t errState[4];
    alignas(16) __ubuf__ uint64_t firstInv[MF_SIMT_LANES];

    cce::async_invoke<MfBatchCopyVf>(dim3(MF_SIMT_LANES), statusSlot, table, segBegin, segEnd,
                                     channel_table, static_cast<uint32_t>(channelCount),
                                     reinterpret_cast<__ubuf__ uint8_t*>(batchBuffer), errState,
                                     firstInv);
}
