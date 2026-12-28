// Included in UsagePanel. Live batches accumulate separately from the
// read-only last result. Never target a write using a cached selection.
UsageRows *previous=nullptr;
bool snapshotValid=false;
void hidePrevious(){
 if(!previous)return;
 proxy->setSourceModel(model);
 delete previous;previous=nullptr;
 table->setEnabled(true);
}
void requestPrevious(){
 hidePrevious();
 snapshotValid=true;
 auto rows=session->snapshots.load(id,path,!partitionOnly(),[this]{
  snapshotValid=false;
  hidePrevious();
  updateSummary();
 });
 if(rows.isEmpty())return;
 previous=new UsageRows(table);
 previous->apply(rows);
 previous->setApparent(findChild<QCheckBox*>("usageApparent")->isChecked());
 table->setEnabled(false);
 proxy->setSourceModel(previous);
 updateSummary();
}
void snapshotState(){
 if(status=="scanning")return;
 hidePrevious();
 if(status=="complete" && snapshotValid){
  session->snapshots.save(path,!partitionOnly(),*model);
  snapshotValid=false;
 }
}
