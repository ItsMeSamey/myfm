// Included in UsagePanel. Live batches accumulate separately from the
// read-only last result. Never target a write using a cached selection.
UsageRows *previous=nullptr;
bool snapshotValid=false;
void hidePrevious(){
 if(!previous)return;
 proxy->setSourceModel(model);
 delete previous;previous=nullptr;
 table->setSelectionMode(QAbstractItemView::ExtendedSelection);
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
 // The previous projection is strictly read-only (safe=false in
 // cached rows, selection/context/activation guards); keep actual wheel
 // and pointer input visible so it can cancel deferred refresh history.
 table->setSelectionMode(QAbstractItemView::NoSelection);
 proxy->setSourceModel(previous);
 table->selectionModel()->clear();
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
