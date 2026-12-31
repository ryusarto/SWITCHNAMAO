#include "forwarder/ns_ex.hpp"

namespace fwd::ns_ex {
namespace {

    Service g_nsAppSrv;
    int g_nsExRefCount = 0;

    Result _nsExInitialize()
    {
        if (g_nsExRefCount++ > 0) return 0;

        Result rc = nsInitialize();
        if (R_FAILED(rc)) {
            g_nsExRefCount--;
            return rc;
        }

        if (hosversionAtLeast(3, 0, 0)) {
            rc = nsGetApplicationManagerInterface(&g_nsAppSrv);
            if (R_FAILED(rc)) {
                nsExit();
                g_nsExRefCount--;
                return rc;
            }
        }
        else {
            g_nsAppSrv = *nsGetServiceSession_ApplicationManagerInterface();
        }

        return 0;
    }

    void _nsExCleanup()
    {
        if (g_nsExRefCount <= 0) return;
        if (--g_nsExRefCount > 0) return;
        serviceClose(&g_nsAppSrv);
        nsExit();
    }

}  // namespace

Result Initialize()
{
    return _nsExInitialize();
}

void Exit()
{
    _nsExCleanup();
}

Result PushApplicationRecord(u64 tid, const ContentStorageRecord* records, u32 count)
{
    const struct
    {
        u8 last_modified_event;
        u8 padding[0x7];
        u64 tid;
    } in = {ApplicationRecordType_Installed, {0}, tid};

    return serviceDispatchIn(&g_nsAppSrv, 16, in,
                             .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_In},
                             .buffers = {{records, sizeof(*records) * count}});
}

Result InvalidateApplicationControlCache(u64 tid)
{
    return serviceDispatchIn(&g_nsAppSrv, 404, tid);
}

}  // namespace fwd::ns_ex
