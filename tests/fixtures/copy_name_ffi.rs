// Qualification wrapper only. Actual product uses this exact module as
// self_copy's child, then passes the function pointer to its own GUI.
#[path="../../src/copy_name.rs"]
mod copy_name;
#[unsafe(no_mangle)]
pub unsafe extern "C" fn owned_copy_name_candidate(name:*const u8,len:usize,folder:u8,ordinal:u32,out:*mut u8,cap:usize)->usize{
    unsafe{copy_name::copy_name_candidate(name,len,folder,ordinal,out,cap)}
}
