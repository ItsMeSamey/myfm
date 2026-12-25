//! Opt-in virtual Properties progress. Legacy scalar commands stay unchanged.
use serde_json::Value;
use std::{io::{self,Write},time::{Duration,Instant}};

pub(super) struct SummaryProgress { enabled:bool,last:Instant }
impl SummaryProgress {
    pub(super) fn new(enabled:bool)->Self { Self{enabled,last:Instant::now()} }
    fn due(&mut self,now:Instant)->bool {
        if !self.enabled||now.saturating_duration_since(self.last)<Duration::from_millis(100){return false;}
        self.last=now;true
    }
    // Lazy JSON construction: no allocation/pipe writes on ordinary items.
    pub(super) fn update(&mut self,make:impl FnOnce()->Value)->Result<(),String>{
        if !self.enabled||!self.due(Instant::now()){return Ok(());}
        Self::line(make(),"progress")
    }
    fn line(mut value:Value,kind:&str)->Result<(),String>{
        value["type"]=Value::from(kind);
        let mut out=io::stdout().lock();
        serde_json::to_writer(&mut out,&value).map_err(|e|e.to_string())?;
        out.write_all(b"\n").and_then(|_|out.flush()).map_err(|e|e.to_string())
    }
    pub(super) fn finish(self,value:Value)->Result<(),String>{
        if self.enabled { Self::line(value,"result") }
        else { serde_json::to_writer(io::stdout().lock(),&value).map_err(|e|e.to_string()) }
    }
}

#[cfg(test)]
mod tests{
    use super::*;
    #[test] fn progress_cadence_is_opt_in_and_bounded(){
        let t=Instant::now();let mut p=SummaryProgress{enabled:true,last:t};
        assert!(!p.due(t+Duration::from_millis(99)));
        assert!(p.due(t+Duration::from_millis(100)));
        assert!(!p.due(t+Duration::from_millis(199)));
        assert!(p.due(t+Duration::from_millis(200)));
        let mut scalar=SummaryProgress{enabled:false,last:t};
        assert!(!scalar.due(t+Duration::from_secs(10)));
    }
}
