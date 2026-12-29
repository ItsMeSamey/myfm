#pragma once
#include <QtCore>
#include <mysync.h>
#include <memory>
#include <functional>

// Shared versioned DT_NEEDED dependency. The provider service may be
// unavailable without disabling any local file operation; no fallback.
namespace NativeFolder {
inline mysync_slice slice(QByteArrayView b){return {b.empty()?nullptr:reinterpret_cast<const uint8_t*>(b.data()),size_t(b.size())};}
inline QByteArray view(mysync_slice s){return s.len?QByteArray::fromRawData(reinterpret_cast<const char*>(s.data),qsizetype(s.len)):QByteArray();}
struct Api {
#define NATIVE_MEMBER(name) static constexpr auto name=&mysync_v1_##name
    NATIVE_MEMBER(abi_version);NATIVE_MEMBER(client_open);NATIVE_MEMBER(client_free);
    NATIVE_MEMBER(cancel_new);NATIVE_MEMBER(cancel_request);NATIVE_MEMBER(cancel_free);
    NATIVE_MEMBER(folder_request);NATIVE_MEMBER(folder_frame_header);NATIVE_MEMBER(folder_frame_raw);NATIVE_MEMBER(folder_frame_free);
    NATIVE_MEMBER(folder_browse_open_v2);NATIVE_MEMBER(folder_browse_wake);NATIVE_MEMBER(folder_browse_catalog_next);NATIVE_MEMBER(folder_browse_refresh);
    NATIVE_MEMBER(folder_browse_select);NATIVE_MEMBER(folder_browse_request);NATIVE_MEMBER(folder_browse_ack);
    NATIVE_MEMBER(folder_browse_close);NATIVE_MEMBER(folder_browse_free);
#undef NATIVE_MEMBER
    Api(){if(abi_version()!=1)throw QStringLiteral("Unsupported MySync linked-folder ABI.");}
};
inline Api& api(){static Api a;return a;}
struct Frame {
    std::shared_ptr<mysync_folder_frame> owner;
    Frame(mysync_folder_frame *f=nullptr){if(f)owner={f,[](auto*p){api().folder_frame_free(p);}};}
    QByteArray header()const{return owner?view(api().folder_frame_header(owner.get())):QByteArray();}
    QByteArray raw()const{return owner?view(api().folder_frame_raw(owner.get())):QByteArray();}
};
inline QString failure(mysync_status status,const Frame &f={}){
    const auto object=QJsonDocument::fromJson(f.header()).object();
    const auto exact=object.value("error").toString().left(512);
    if(status==MYSYNC_UNKNOWN)return QStringLiteral("Operation result unknown. Check the destination before retrying.")+(exact.isEmpty()?QString():QStringLiteral(" ")+exact);
    if(!exact.isEmpty())return exact;
    switch(status){
    case MYSYNC_CANCELLED:return QStringLiteral("Linked operation cancelled");
    case MYSYNC_ACCOUNT_CHANGED:return QStringLiteral("MySync account or service changed");
    case MYSYNC_BUSY:return QStringLiteral("Linked device is busy");
    case MYSYNC_INVALID:return QStringLiteral("Invalid linked operation");
    case MYSYNC_REJECTED:return QStringLiteral("Original linked operation rejected");
    case MYSYNC_ABSENT:return QStringLiteral("Linked item not found");
    case MYSYNC_UNAVAILABLE:return QStringLiteral("MySync or linked device unavailable");
    default:return QStringLiteral("Native linked operation failed (%1)").arg(status);
    }
}
inline void check(mysync_status s,const Frame &f={}){if(s!=MYSYNC_OK)throw failure(s,f);}
struct Cancel {
    mysync_cancel *token=api().cancel_new();
    Cancel(){if(!token)throw QStringLiteral("Cannot allocate linked cancellation");}
    ~Cancel(){api().cancel_free(token);}
    Cancel(const Cancel&)=delete;
};
struct Client {
    mysync_client *client=nullptr;
    mysync_identity identity{};
    explicit Client(mysync_cancel* cancel=nullptr){check(api().client_open(cancel,&client,&identity));}
    ~Client(){if(client)api().client_free(client);}
    Client(const Client&)=delete;
};
}
