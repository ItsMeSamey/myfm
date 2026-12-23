#pragma once
#include <cstddef>
#include <cstdint>
// Opaque owning handles; row name/icon views borrow snapshot arenas.
struct MyfmSnapshot;
struct MyfmTransition;
struct MyfmRow {
 std::uint64_t size;
 std::int64_t time;
 const std::uint8_t*name;
 const std::uint8_t*icon;
 std::uint32_t name_len,icon_len,flags,id,source;
};
struct MyfmOp {std::uint32_t kind,first,last;};
static_assert(sizeof(MyfmOp)==12);
#if INTPTR_MAX == INT64_MAX
static_assert(sizeof(MyfmRow)==56 && offsetof(MyfmRow,name)==16 && offsetof(MyfmRow,icon)==24);
#endif
extern "C" {
MyfmSnapshot*myfm_snapshot_empty();
MyfmSnapshot*myfm_snapshot_parse(const std::uint8_t*,std::size_t,bool,std::uint32_t,bool);
MyfmSnapshot*myfm_snapshot_resort(const MyfmSnapshot*,bool,std::uint32_t,bool);
void myfm_snapshot_drop(MyfmSnapshot*);
std::uint32_t myfm_snapshot_count(const MyfmSnapshot*,bool);
bool myfm_snapshot_row(const MyfmSnapshot*,std::uint32_t,bool,MyfmRow*);
std::int32_t myfm_snapshot_find_name(const MyfmSnapshot*,const std::uint8_t*,std::size_t);
MyfmTransition*myfm_transition_new(const MyfmSnapshot*,const MyfmSnapshot*);
void myfm_transition_drop(MyfmTransition*);
std::uint32_t myfm_transition_mode(const MyfmTransition*);
std::uint32_t myfm_transition_count(const MyfmTransition*);
bool myfm_transition_row(const MyfmTransition*,std::uint32_t,MyfmRow*);
std::int32_t myfm_transition_find_name(const MyfmTransition*,const std::uint8_t*,std::size_t);
bool myfm_transition_next(const MyfmTransition*,MyfmOp*);
bool myfm_transition_step(MyfmTransition*);
std::size_t myfm_read_prefix(const std::uint8_t*,std::size_t,std::uint8_t*,std::size_t);
}
