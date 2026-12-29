//! Exact installed shared library capability. MyFM local functions do not
//! depend on provider availability, and linked commands have no CLI fallback.
use super::{Result, denied, hex64};
use serde_json::Value;
use std::{
    ffi::c_void,
    io,
    ptr::{self, NonNull},
};
type Status = i32;
type ClientOpen = unsafe extern "C" fn(*mut c_void, *mut *mut c_void, *mut Identity) -> Status;
type Free = unsafe extern "C" fn(*mut c_void);
type HostOpen =
    unsafe extern "C" fn(*const c_void, *mut c_void, *mut *mut c_void, *mut *mut c_void) -> Status;
type HostNext = unsafe extern "C" fn(*const c_void, *mut c_void, *mut *mut c_void) -> Status;
type HostReply =
    unsafe extern "C" fn(*const c_void, *mut c_void, u64, Slice, Slice, *mut *mut c_void) -> Status;
type View = unsafe extern "C" fn(*const c_void) -> Slice;
#[repr(C)]
struct Identity {
    account: [u8; 64],
    device: [u8; 64],
}
#[repr(C)]
#[derive(Clone, Copy)]
struct Slice {
    data: *const u8,
    len: usize,
}
impl Slice {
    fn borrow(bytes: &[u8]) -> Self {
        Self {
            data: if bytes.is_empty() {
                ptr::null()
            } else {
                bytes.as_ptr()
            },
            len: bytes.len(),
        }
    }
}
fn failure(message: impl Into<String>) -> Box<dyn std::error::Error> {
    io::Error::other(message.into()).into()
}
// Exact installed mysync.h ABI. The linker records the provider's
// versioned SONAME; no process, fallback library, or duplicated implementation.
#[link(name = "mysync", kind = "dylib")]
unsafe extern "C" {
    fn mysync_v1_abi_version() -> u32;
    fn mysync_v1_client_open(cancel: *mut c_void, out: *mut *mut c_void, identity: *mut Identity) -> Status;
    fn mysync_v1_client_free(client: *mut c_void);
    fn mysync_v1_folder_host_open(client: *const c_void, cancel: *mut c_void, host: *mut *mut c_void, error: *mut *mut c_void) -> Status;
    fn mysync_v1_folder_host_next(host: *const c_void, cancel: *mut c_void, frame: *mut *mut c_void) -> Status;
    fn mysync_v1_folder_host_reply(host: *const c_void, cancel: *mut c_void, id: u64, metadata: Slice, raw: Slice, frame: *mut *mut c_void) -> Status;
    fn mysync_v1_folder_host_free(host: *mut c_void);
    fn mysync_v1_folder_frame_header(frame: *const c_void) -> Slice;
    fn mysync_v1_folder_frame_raw(frame: *const c_void) -> Slice;
    fn mysync_v1_folder_frame_free(frame: *mut c_void);
}
pub(super) struct Api {
    client_open: ClientOpen,
    client_free: Free,
    host_open: HostOpen,
    host_next: HostNext,
    host_reply: HostReply,
    host_free: Free,
    frame_header: View,
    frame_raw: View,
    frame_free: Free,
}
impl Api {
    pub(super) fn load() -> Result<Self> {
        if unsafe { mysync_v1_abi_version() } != 1 {
            return Err(failure("Installed MySync library ABI is unsupported"));
        }
        let api = Self {
            client_open: mysync_v1_client_open,
            client_free: mysync_v1_client_free,
            host_open: mysync_v1_folder_host_open,
            host_next: mysync_v1_folder_host_next,
            host_reply: mysync_v1_folder_host_reply,
            host_free: mysync_v1_folder_host_free,
            frame_header: mysync_v1_folder_frame_header,
            frame_raw: mysync_v1_folder_frame_raw,
            frame_free: mysync_v1_folder_frame_free,
        };
        Ok(api)
    }
    pub(super) fn client(&self) -> Result<Client<'_>> {
        let mut ptr = ptr::null_mut();
        let mut id = Identity {
            account: [0; 64],
            device: [0; 64],
        };
        let status = unsafe { (self.client_open)(ptr::null_mut(), &mut ptr, &mut id) };
        if status != 0 {
            return Err(status_error(status, None));
        }
        let ptr = NonNull::new(ptr).ok_or_else(denied)?;
        let client = Client {
            api: self,
            ptr,
            identity: id,
        };
        if !hex64(client.account()?) || !hex64(std::str::from_utf8(&client.identity.device)?) {
            return Err(failure("MySync original account identity invalid"));
        }
        Ok(client)
    }
}
pub(super) struct Client<'a> {
    api: &'a Api,
    ptr: NonNull<c_void>,
    identity: Identity,
}
impl Client<'_> {
    pub(super) fn account(&self) -> Result<&str> {
        Ok(std::str::from_utf8(&self.identity.account)?)
    }
    pub(super) fn host(&self) -> Result<Host<'_>> {
        let mut host = ptr::null_mut();
        let mut error = ptr::null_mut();
        let status = unsafe {
            (self.api.host_open)(self.ptr.as_ptr(), ptr::null_mut(), &mut host, &mut error)
        };
        let frame = Frame::from(self.api, error);
        if status != 0 {
            return Err(status_error(status, frame.as_ref()));
        }
        Ok(Host {
            client: self,
            ptr: NonNull::new(host).ok_or_else(denied)?,
        })
    }
}
impl Drop for Client<'_> {
    fn drop(&mut self) {
        unsafe { (self.api.client_free)(self.ptr.as_ptr()) }
    }
}
pub(super) struct Host<'a> {
    client: &'a Client<'a>,
    ptr: NonNull<c_void>,
}
impl Host<'_> {
    pub(super) fn next(&self) -> Result<Frame<'_>> {
        let mut frame = ptr::null_mut();
        let status =
            unsafe { (self.client.api.host_next)(self.ptr.as_ptr(), ptr::null_mut(), &mut frame) };
        let frame = Frame::from(self.client.api, frame);
        if status != 0 {
            return Err(status_error(status, frame.as_ref()));
        }
        frame.ok_or_else(denied)
    }
    pub(super) fn reply(&self, id: u64, metadata: &[u8], raw: &[u8]) -> Result<bool> {
        let mut frame = ptr::null_mut();
        let status = unsafe {
            (self.client.api.host_reply)(
                self.ptr.as_ptr(),
                ptr::null_mut(),
                id,
                Slice::borrow(metadata),
                Slice::borrow(raw),
                &mut frame,
            )
        };
        let frame = Frame::from(self.client.api, frame);
        if status == 0 {
            return Ok(true);
        }
        // Native original host filesystem work may have happened. A valid
        // terminal settlement-unknown permits an independent next request
        // on the same retained live host, never retry this operation.
        if status == 3
            && frame
                .as_ref()
                .and_then(|f| f.metadata().ok())
                .is_some_and(|v| {
                    v["kind"] == "settled" && v["request_id"] == id && v["state"] == "unknown"
                })
        {
            eprintln!(
                "MyFM linked request settlement: {}",
                status_error(status, frame.as_ref())
            );
            return Ok(false);
        }
        Err(status_error(status, frame.as_ref()))
    }
}
impl Drop for Host<'_> {
    fn drop(&mut self) {
        unsafe { (self.client.api.host_free)(self.ptr.as_ptr()) }
    }
}
pub(super) struct Frame<'a> {
    api: &'a Api,
    ptr: NonNull<c_void>,
}
impl<'a> Frame<'a> {
    fn from(api: &'a Api, ptr: *mut c_void) -> Option<Self> {
        NonNull::new(ptr).map(|ptr| Self { api, ptr })
    }
    fn view(&self, method: View, max: usize) -> Result<&[u8]> {
        let value = unsafe { method(self.ptr.as_ptr()) };
        if value.len == 0 {
            return Ok(&[]);
        }
        if value.data.is_null() || value.len > max {
            return Err(failure("Invalid native MySync frame bound"));
        }
        // The library owns this one allocation for exactly this Frame.
        Ok(unsafe { std::slice::from_raw_parts(value.data, value.len) })
    }
    pub(super) fn metadata(&self) -> Result<Value> {
        Ok(serde_json::from_slice(
            self.view(self.api.frame_header, 600000)?,
        )?)
    }
    pub(super) fn raw(&self) -> Result<&[u8]> {
        self.view(self.api.frame_raw, 262144)
    }
}
impl Drop for Frame<'_> {
    fn drop(&mut self) {
        unsafe { (self.api.frame_free)(self.ptr.as_ptr()) }
    }
}
fn status_error(status: Status, frame: Option<&Frame<'_>>) -> Box<dyn std::error::Error> {
    let precise = frame.and_then(|f| f.metadata().ok()).and_then(|v| {
        v["error"]
            .as_str()
            .filter(|s| !s.is_empty() && s.len() <= 512 && !s.chars().any(char::is_control))
            .map(str::to_owned)
    });
    let reason = precise.unwrap_or_else(|| {
        match status {
            2 => "Original linked-device request refused",
            3 => "Original linked-device operation outcome unobserved",
            4 => "MySync provider unavailable",
            5 => "Invalid linked-device request",
            6 => "Original linked-device request cancelled",
            7 => "Original MySync account changed",
            8 => "Original linked-device host already owned",
            _ => "MySync native linked-device failure",
        }
        .into()
    });
    failure(reason)
}
