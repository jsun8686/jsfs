#include "superblock.h"

#include <cstring>

#include "meta_access.h"

namespace jsfs::meta {

namespace {

Gva TargetRecord(const SuperblockLocation& loc, uint64_t sequence)
{
    return sequence % 2 == 1 ? loc.record_a : loc.record_b;
}

Status WriteRecord(MetaStore& store, const SuperblockLocation& loc, const SuperblockData& data,
                   Gva* written)
{
    MetaBuf buf;
    std::memset(buf.data, 0, sizeof(buf.data));
    SuperblockView view(buf.data);
    view.Store(data);
    const Gva target = TargetRecord(loc, data.sequence);
    Status s = store.WriteBlock(target, buf.data);
    if (s.IsError()) {
        return s;
    }
    *written = target;
    return Status::Ok();
}

bool TryLoadRecord(MetaStore& store, Gva record, SuperblockData* out)
{
    MetaBuf buf;
    if (store.ReadBlock(record, buf.data).IsError()) {
        return false;
    }
    const SuperblockView view(buf.data);
    if (!view.CrcOk()) {
        return false;
    }
    view.Load(out);
    return true;
}

}  // namespace

Status SuperblockFormat(MetaStore& store, const SuperblockData& data, const SuperblockLocation& loc,
                        SuperblockData* out)
{
    SuperblockData record = data;
    record.sequence = 1;
    Gva written;
    Status s = WriteRecord(store, loc, record, &written);
    if (s.IsError()) {
        return s;
    }
    *out = record;
    return Status::Ok();
}

Status SuperblockCommit(MetaStore& store, const SuperblockLocation& loc, SuperblockData* io)
{
    io->sequence += 1;
    Gva written;
    return WriteRecord(store, loc, *io, &written);
}

Status SuperblockLoad(MetaStore& store, const SuperblockLocation& loc, SuperblockData* out)
{
    SuperblockData a;
    SuperblockData b;
    const bool a_ok = TryLoadRecord(store, loc.record_a, &a);
    const bool b_ok = TryLoadRecord(store, loc.record_b, &b);
    if (a_ok && b_ok) {
        *out = a.sequence >= b.sequence ? a : b;
        return Status::Ok();
    }
    if (a_ok) {
        *out = a;
        return Status::Ok();
    }
    if (b_ok) {
        *out = b;
        return Status::Ok();
    }
    return Status::Error(Code::Eio, "no valid superblock record");
}

}  // namespace jsfs::meta
