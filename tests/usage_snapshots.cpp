// SPDX-License-Identifier: MIT
#include "../ui/usage_snapshots.hpp"
#include <cassert>

struct Sample {
    UsageSnapshotRow entry{1,4096,15,1,0,"file",false,true,true,false};
    int count=1;
    int rowCount() const {return count;}
    const UsageSnapshotRow *at(int) const {return &entry;}
};

int main(){
    UsageSnapshots session;
    Sample sample;
    session.save("/a",true,sample);
    session.save("/ab",false,sample);
    auto rows=session.load(1,"/a",true,[]{});
    assert(rows.size()==1 && rows.first().allocated==4096 && !rows.first().safe);
    rows.clear();
    assert(session.load(2,"/a",false,[]{}).isEmpty());
    session.detach(1);
    session.detach(2);
    // Closing all tabs retires the scanner but not the app session.
    bool invalidated=false;
    assert(session.load(3,"/a",true,[&]{invalidated=true;}).size()==1);
    session.invalidate("/a/child",false);
    assert(invalidated && session.load(3,"/a",true,[]{}).isEmpty());
    assert(session.load(4,"/ab",false,[]{}).size()==1);
    assert(UsageSnapshots{}.load(5,"/ab",false,[]{}).isEmpty());
    session.invalidate("/",true);
    assert(session.load(4,"/ab",false,[]{}).isEmpty());
    sample.count=16384;
    for(int i=0;i<16;++i) session.save("/"+QString::number(i),false,sample);
    assert(session.load(1,"/0",false,[]{}).isEmpty());
    assert(session.load(2,"/15",false,[]{}).size()==sample.count);
    sample.count++;
    session.save("/15",false,sample);
    assert(session.load(2,"/15",false,[]{}).isEmpty());
    puts("RAM-only usage previews: scope, tab reuse, write invalidation, session isolation and eviction passed");
}
